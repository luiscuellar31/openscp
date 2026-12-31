// FTP/FTPS backend implementation based on libcurl.
#include "curl/CurlFtpClient.hpp"

#include "CurlBackendCommon.hpp"
#include "CurlListingParser.hpp"
#include "openscp/RemotePath.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cstdio>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openscp {
namespace {

bool isFtpFamilyProtocol(Protocol protocol) {
    return protocol == Protocol::Ftp || protocol == Protocol::Ftps;
}

SessionOptions defaultFtpOptions(Protocol protocol) {
    SessionOptions options;
    options.protocol = protocol;
    options.port = defaultPortForProtocol(protocol);
    return options;
}

const char *protocolLabel(Protocol protocol) {
    return protocol == Protocol::Ftps ? "FTPS" : "FTP";
}

bool unsupportedFtpOperation(const char *what, std::string &err) {
    err = std::string("FTP/FTPS backend does not support ") + what + ".";
    return false;
}

using curlcommon::ensureCurlInitialized;
using curlcommon::parseUnsignedDec;
using curlcommon::toLowerAscii;

bool normalizeFtpCommandRoot(const char *entryPath, std::string &root,
                             std::string &err) {
    root = "/";
    if (!entryPath || !*entryPath)
        return true;
    std::string path(entryPath);
    if (!curlcommon::validateRemotePath(path, "FTP login root", err))
        return false;
    root = normalizeRemotePath(path);
    return true;
}

bool useImplicitFtps(const SessionOptions &opt) {
    if (opt.protocol != Protocol::Ftps)
        return false;
    switch (normalizeFtpsMode(opt.ftps_mode)) {
    case FtpsMode::ImplicitTls:
        return true;
    case FtpsMode::ExplicitTls:
        return false;
    case FtpsMode::Auto:
        return opt.port == defaultPortForProtocol(Protocol::Ftps);
    }
    return false;
}

const char *ftpUrlScheme(const SessionOptions &opt) {
    if (opt.protocol != Protocol::Ftps)
        return "ftp";
    return useImplicitFtps(opt) ? "ftps" : "ftp";
}

std::string buildFtpUrl(const SessionOptions &opt,
                        const std::string &remotePath, bool directory = false) {
    const std::string host = curlcommon::normalizeHostAuthorityForUrl(opt.host);
    const std::string path =
        curlcommon::encodeFtpUrlPath(remotePath, directory);
    return std::string(ftpUrlScheme(opt)) + "://" + host + ":" +
           std::to_string(opt.port) + path;
}

std::string ftpDestinationKey(const SessionOptions &opt,
                              const std::string &remotePath) {
    return std::string("remote:") + protocolStorageName(opt.protocol) + ":" +
           toLowerAscii(opt.host) + ":" + std::to_string(opt.port) + ":" +
           opt.username + ":" + normalizeRemotePath(remotePath);
}

std::string formatCurlProbeFailure(Protocol protocol, CURLcode code,
                                   const std::string &detail,
                                   long responseCode) {
    std::string msg =
        std::string(protocolLabel(protocol)) +
        " connect probe failed: " + curlcommon::curlFailureText(code, detail);
    if (responseCode > 0) {
        msg += " (server response ";
        msg += std::to_string(responseCode);
        msg += ")";
    }
    return msg;
}

RemoteError ftpErrorFromResult(CURLcode code, long responseCode,
                               const std::string &message,
                               bool commitUncertain = false) {
    RemoteError error =
        curlcommon::errorFromCurl(code, message, responseCode, commitUncertain);
    if (responseCode == 530) {
        error.kind = RemoteErrorKind::Authentication;
        error.transient = false;
    } else if ((responseCode == 550 || responseCode == 553) &&
               code != CURLE_REMOTE_FILE_NOT_FOUND) {
        // libcurl already reads a RETR 550 as a missing file.
        error.kind = RemoteErrorKind::PermissionDenied;
        error.transient = false;
    } else if (responseCode == 452 || responseCode == 552) {
        error.kind = RemoteErrorKind::InsufficientSpace;
        error.transient = false;
        error.commit_uncertain = false;
    } else if (responseCode == 450 || responseCode == 451) {
        error.kind = RemoteErrorKind::RemoteIo;
        error.transient = true;
    } else if (responseCode == 421 || responseCode == 425 ||
               responseCode == 426) {
        error.kind = RemoteErrorKind::Connection;
        error.transient = true;
    }
    return error;
}

long ftpReplyCode(std::string_view reply) {
    std::uint64_t code = 0;
    if (reply.size() < 3 || !parseUnsignedDec(reply.substr(0, 3), code))
        return 0;
    return static_cast<long>(code);
}

// The path in a reply such as: 257 "/home" is the current directory. A quote
// inside it comes doubled, as the standard asks, or alone, as in Pure-FTPd.
std::string pathInPwdReply(std::string_view reply) {
    const std::size_t begin = reply.find('"');
    const std::size_t end = reply.rfind('"');
    if (ftpReplyCode(reply) != 257 || begin == end)
        return {};
    std::string path(reply.substr(begin + 1, end - begin - 1));
    for (std::size_t at = path.find("\"\""); at != std::string::npos;
         at = path.find("\"\"", at + 1))
        path.erase(at, 1);
    return path.empty() ? path : normalizeRemotePath(path);
}

// Keeps the code of the last reply to a request. Up to 7.87, libcurl gives
// instead the 221 of an older connection when it closes one as the request
// ends. No command sent here is answered with a 221.
std::size_t keepReplyCode(char *line, std::size_t size, std::size_t count,
                          void *replyCode) {
    const std::size_t bytes = size * count;
    const long code = ftpReplyCode({line, bytes});
    if (code != 0 && code != 221)
        *static_cast<long *>(replyCode) = code;
    return bytes;
}

bool followReplyCode(CURL *curl, long &replyCode) {
    replyCode = 0;
    return curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, keepReplyCode) ==
               CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_HEADERDATA, &replyCode) == CURLE_OK;
}

// Whether a request that libcurl completed was refused all the same. It fails
// one that gets a 421, so here a 421 is of an older connection too, one that
// the server closed for being idle.
bool isRefusal(long replyCode) {
    return replyCode >= 400 && replyCode != 421;
}

bool configureCommonCurlHandle(CURL *curl, const SessionOptions &opt,
                               std::string &err) {
    if (!curlcommon::configureBaseCurlHandle(curl, "FTP", false, 30L, err))
        return false;
    const curlcommon::CurlUrlScheme urlScheme =
        useImplicitFtps(opt) ? curlcommon::CurlUrlScheme::Ftps
                             : curlcommon::CurlUrlScheme::Ftp;
    if (!curlcommon::configureAllowedProtocol(curl, urlScheme, "FTP", err))
        return false;
    // One CWD with the whole directory instead of one per path level.
    if (curl_easy_setopt(curl, CURLOPT_FTP_FILEMETHOD,
                         static_cast<long>(CURLFTPMETHOD_SINGLECWD)) !=
        CURLE_OK) {
        err = "Could not configure FTP directory changes.";
        return false;
    }
    // A session needs one connection. libcurl keeps up to five, and the ones
    // patched for CVE-2026-4873, as in Ubuntu, never reuse an explicit FTPS
    // one, so a few sessions would reach the server's limit per address.
    if (curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 1L) != CURLE_OK) {
        err = "Could not limit FTP connections.";
        return false;
    }

    const std::string username =
        opt.username.empty() ? std::string("anonymous") : opt.username;
    const char *password =
        (opt.username.empty() && (!opt.password || opt.password->empty()))
            ? "anonymous@openscp.local"
            : (opt.password ? opt.password->c_str() : "");

    if (curl_easy_setopt(curl, CURLOPT_USERNAME, username.c_str()) !=
            CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_PASSWORD, password) != CURLE_OK) {
        err = "Could not set FTP credentials.";
        return false;
    }

    if (opt.protocol == Protocol::Ftps) {
        if (curl_easy_setopt(curl, CURLOPT_USE_SSL, CURLUSESSL_ALL) !=
                CURLE_OK ||
            curl_easy_setopt(curl, CURLOPT_FTPSSLAUTH, CURLFTPAUTH_TLS) !=
                CURLE_OK) {
            err = "Could not configure FTPS TLS mode.";
            return false;
        }
        if (!curlcommon::configureTlsPolicy(
                curl, opt.ftps_verify_peer, opt.ftps_ca_cert_path,
                opt.tls_pinned_public_key,
                "Could not enforce the FTPS TLS 1.2 minimum.",
                "Could not configure FTPS certificate verification.",
                "Could not configure FTPS CA certificate path.", err)) {
            return false;
        }
    } else {
        if (curl_easy_setopt(curl, CURLOPT_USE_SSL, CURLUSESSL_NONE) !=
            CURLE_OK) {
            err = "Could not configure FTP TLS mode.";
            return false;
        }
    }

    return curlcommon::configureProxy(curl, opt, "FTP", "FTP/FTPS", err);
}

bool runDirectoryListingCommand(CURL *curl, const SessionOptions &opt,
                                const std::string &remotePath,
                                const char *command, std::string &payload,
                                const std::atomic<bool> *interrupted,
                                curlcommon::CurlTransferResult &result,
                                std::string &err) {
    // Shared wire call for MLSD/LIST; parser choice is made by callers.
    payload.clear();
    result = curlcommon::CurlTransferResult{};
    curl_easy_reset(curl);
    if (!configureCommonCurlHandle(curl, opt, err)) {
        return false;
    }

    curlcommon::TransferProgressContext cancelContext{
        {}, {}, interrupted, false};
    curlcommon::BoundedStringSink payloadSink{&payload};
    const std::string url = buildFtpUrl(opt, remotePath, true);
    const bool configured =
        (curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_DIRLISTONLY, 0L) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, command) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                          curlcommon::appendStringCallback) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_WRITEDATA, &payloadSink) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                          curlcommon::transferProgressCallback) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelContext) ==
         CURLE_OK) &&
        followReplyCode(curl, result.responseCode);
    if (!configured) {
        err = std::string("Could not configure ") +
              protocolLabel(opt.protocol) + " listing command " + command + ".";
        return false;
    }
    if (curlcommon::rejectInterrupted(interrupted, err, &result.curlCode))
        return false;

    std::string detail;
    result.curlCode = curlcommon::performWithErrorDetail(curl, detail);
    if (interrupted && interrupted->load()) {
        result.curlCode = CURLE_ABORTED_BY_CALLBACK;
        err = "Interrupted";
        return false;
    }
    if (curlcommon::refusedResponse(payloadSink,
                                    std::string(protocolLabel(opt.protocol)) +
                                        " directory listing",
                                    result.curlCode, err)) {
        return false;
    }
    if (result.curlCode != CURLE_OK) {
        err = std::string(protocolLabel(opt.protocol)) + " listing command " +
              command + " failed: " +
              curlcommon::curlFailureText(result.curlCode, detail);
        return false;
    }
    if (isRefusal(result.responseCode)) {
        err = std::string(protocolLabel(opt.protocol)) + " listing command " +
              command + " was rejected (server response " +
              std::to_string(result.responseCode) + ").";
        return false;
    }
    return true;
}

std::string remoteParentPath(const std::string &rawPath) {
    std::string path = normalizeRemotePath(rawPath);
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    const std::size_t slash = path.find_last_of('/');
    if (slash == 0 || slash == std::string::npos)
        return "/";
    return path.substr(0, slash);
}

std::string remoteBaseName(const std::string &rawPath) {
    std::string path = normalizeRemotePath(rawPath);
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    if (path == "/")
        return "/";
    return path.substr(path.find_last_of('/') + 1);
}

// Keeps the server reply to the last command with a prefix. Header callbacks
// would also receive login and CWD replies, so the debug stream matches the
// reply to the command that was sent.
struct FtpCommandReplyCapture {
    std::string_view commandPrefix;
    bool capturing = false;
    bool overflow = false;
    std::string reply;
};

int captureFtpCommandReply(CURL *, curl_infotype type, char *data, size_t size,
                           void *userdata) {
    constexpr std::size_t kMaxReplyBytes = 64 * 1024;
    auto *capture = static_cast<FtpCommandReplyCapture *>(userdata);
    if (!capture || !data)
        return 0;
    const std::string_view chunk(data, size);
    if (type == CURLINFO_HEADER_OUT) {
        capture->capturing = chunk.substr(0, capture->commandPrefix.size()) ==
                             capture->commandPrefix;
        // A new connection sends a PWD of its own.
        if (capture->capturing)
            capture->reply.clear();
    } else if (type == CURLINFO_HEADER_IN && capture->capturing) {
        if (capture->reply.size() + size > kMaxReplyBytes) {
            capture->overflow = true;
        } else {
            // An exception must not cross libcurl's C frames.
            try {
                capture->reply.append(chunk);
            } catch (...) {
                capture->overflow = true;
            }
        }
    }
    return 0;
}

// With replyCapture set, a command prefixed by '*' may fail without failing
// the request, and the caller classifies the captured reply itself.
bool runFtpCommands(CURL *curl, const SessionOptions &opt,
                    const std::vector<std::string> &commands,
                    const std::atomic<bool> *interrupted, std::string &err,
                    CURLcode &curlCodeOut, long &responseCodeOut,
                    FtpCommandReplyCapture *replyCapture = nullptr) {
    curlCodeOut = CURLE_OK;
    responseCodeOut = 0;
    curl_easy_reset(curl);
    if (!configureCommonCurlHandle(curl, opt, err))
        return false;
    // The commands carry absolute paths, so they run where the connection
    // already is: with an absolute URL path, libcurl sends no CWD and keeps
    // its record of the current folder, which the next transfer then reuses.
    if (curl_easy_setopt(curl, CURLOPT_FTP_FILEMETHOD,
                         static_cast<long>(CURLFTPMETHOD_NOCWD)) != CURLE_OK) {
        err = "Could not configure FTP directory changes.";
        return false;
    }

    curlcommon::CurlSlist quote(nullptr, &curl_slist_free_all);
    const bool listed = std::all_of(
        commands.begin(), commands.end(), [&quote](const std::string &command) {
            return curlcommon::appendToCurlSlist(quote, command);
        });
    if (!listed || !quote) {
        err = "Could not allocate FTP command list.";
        return false;
    }

    std::string sink;
    curlcommon::BoundedStringSink responseSink{&sink};
    curlcommon::TransferProgressContext cancelContext{
        {}, {}, interrupted, false};
    // "%2F/" is absolute and ends in a slash, so it never names a file.
    const std::string url = buildFtpUrl(opt, "/") + "%2F/";
    const bool configured =
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_QUOTE, quote.get()) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                         curlcommon::appendStringCallback) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseSink) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                         curlcommon::transferProgressCallback) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelContext) ==
            CURLE_OK &&
        followReplyCode(curl, responseCodeOut) &&
        (!replyCapture ||
         (curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION,
                           captureFtpCommandReply) == CURLE_OK &&
          curl_easy_setopt(curl, CURLOPT_DEBUGDATA, replyCapture) == CURLE_OK &&
          curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L) == CURLE_OK));
    if (!configured) {
        err = "Could not configure FTP command request.";
        return false;
    }
    if (curlcommon::rejectInterrupted(interrupted, err, &curlCodeOut)) {
        return false;
    }

    std::string detail;
    curlCodeOut = curlcommon::performWithErrorDetail(curl, detail);
    if (curlcommon::refusedResponse(responseSink, "FTP command response",
                                    curlCodeOut, err)) {
        return false;
    }
    if (curlCodeOut != CURLE_OK) {
        err = std::string(protocolLabel(opt.protocol)) + " command failed: " +
              curlcommon::curlFailureText(curlCodeOut, detail);
        if (responseCodeOut > 0)
            err += " (server response " + std::to_string(responseCodeOut) + ")";
        return false;
    }
    if (!replyCapture && isRefusal(responseCodeOut)) {
        err = std::string(protocolLabel(opt.protocol)) +
              " command was rejected (server response " +
              std::to_string(responseCodeOut) + ").";
        return false;
    }
    return true;
}

// FTP replies meaning the server does not implement a command.
bool isUnsupportedCommandReply(long responseCode) {
    return responseCode == 500 || responseCode == 501 || responseCode == 502 ||
           responseCode == 504;
}

// mlsdRejected is remembered per connection: once the server refuses MLSD,
// listings go straight to LIST instead of paying for a failed data command.
bool fetchFtpListing(CURL *curl, const SessionOptions &opt,
                     const std::string &remotePath,
                     const std::atomic<bool> *interrupted, bool &mlsdRejected,
                     std::vector<FileInfo> &out, std::string &err,
                     CURLcode *lastCurlCode = nullptr,
                     long *lastResponseCode = nullptr) {
    std::string mlsdPayload;
    std::string mlsdErr = "not supported by the server";
    curlcommon::CurlTransferResult mlsdResult;
    const bool mlsdOk =
        !mlsdRejected &&
        runDirectoryListingCommand(curl, opt, remotePath, "MLSD", mlsdPayload,
                                   interrupted, mlsdResult, mlsdErr);
    if (!mlsdRejected && !mlsdOk &&
        mlsdResult.curlCode != CURLE_ABORTED_BY_CALLBACK &&
        isUnsupportedCommandReply(mlsdResult.responseCode)) {
        mlsdRejected = true;
    }
    if (mlsdOk) {
        const curlparser::ListingParseStatus parseStatus =
            curlparser::parseFtpMlsdListing(mlsdPayload, out);
        if (parseStatus == curlparser::ListingParseStatus::Success)
            return true;
        if (parseStatus ==
            curlparser::ListingParseStatus::ResourceLimitExceeded) {
            if (lastCurlCode)
                *lastCurlCode = CURLE_WEIRD_SERVER_REPLY;
            if (lastResponseCode)
                *lastResponseCode = mlsdResult.responseCode;
            err = std::string(protocolLabel(opt.protocol)) +
                  " directory listing exceeded the entry or filename-byte "
                  "safety limit.";
            return false;
        }
    }
    if (interrupted && interrupted->load()) {
        if (lastCurlCode)
            *lastCurlCode = CURLE_ABORTED_BY_CALLBACK;
        if (lastResponseCode)
            *lastResponseCode = mlsdResult.responseCode;
        err = "Interrupted";
        return false;
    }
    // LIST can only help when the server refused MLSD with a reply or sent
    // output that does not parse. A timeout, a blocked data connection (425
    // and 426 included), a TLS failure or the size limit would fail LIST the
    // same way, only later.
    const long mlsdReply = mlsdResult.responseCode;
    const bool mlsdRefusedByReply =
        mlsdReply >= 400 && mlsdReply != 425 && mlsdReply != 426;
    if (!mlsdRejected && !mlsdOk && !mlsdRefusedByReply) {
        if (lastCurlCode)
            *lastCurlCode = mlsdResult.curlCode;
        if (lastResponseCode)
            *lastResponseCode = mlsdReply;
        err = std::string(protocolLabel(opt.protocol)) +
              " directory listing failed: " + mlsdErr;
        return false;
    }

    std::string listPayload;
    std::string listErr;
    curlcommon::CurlTransferResult listResult;
    const bool listOk =
        runDirectoryListingCommand(curl, opt, remotePath, "LIST", listPayload,
                                   interrupted, listResult, listErr);
    if (lastCurlCode)
        *lastCurlCode = listOk ? CURLE_OK : listResult.curlCode;
    if (lastResponseCode)
        *lastResponseCode = listResult.responseCode;
    if (listOk) {
        const curlparser::ListingParseStatus parseStatus =
            curlparser::parseFtpListListing(listPayload, out);
        if (parseStatus == curlparser::ListingParseStatus::Success)
            return true;
        if (parseStatus ==
            curlparser::ListingParseStatus::ResourceLimitExceeded) {
            if (lastCurlCode)
                *lastCurlCode = CURLE_WEIRD_SERVER_REPLY;
            err = std::string(protocolLabel(opt.protocol)) +
                  " directory listing exceeded the entry or filename-byte "
                  "safety limit.";
            return false;
        }
    }

    if (!mlsdOk && !listOk) {
        err = std::string(protocolLabel(opt.protocol)) +
              " directory listing failed. MLSD: " + mlsdErr +
              " | LIST: " + listErr;
        return false;
    }
    if (mlsdOk && !listOk) {
        err = std::string(protocolLabel(opt.protocol)) +
              " directory listing parse failed for MLSD output, and LIST "
              "fallback failed: " +
              listErr;
        return false;
    }
    if (lastCurlCode)
        *lastCurlCode = CURLE_WEIRD_SERVER_REPLY;
    err = std::string(protocolLabel(opt.protocol)) +
          " directory listing parse failed for MLSD and LIST output.";
    return false;
}

enum class FtpLookupResult { Found, NotFound, Failed };

// A NOBODY request with FILETIME, which libcurl answers from the control
// connection: MDTM, TYPE and SIZE for a file URL, only CWD for a folder URL.
// Neither opens a data connection.
//
// With folderReply set, it also gets the reply to a PWD sent from that folder.
CURLcode probeFtpUrl(CURL *curl, const SessionOptions &opt,
                     const std::string &url,
                     const std::atomic<bool> *interrupted, curl_off_t &fileTime,
                     curl_off_t &length,
                     FtpCommandReplyCapture *folderReply = nullptr) {
    fileTime = -1;
    length = -1;
    curl_easy_reset(curl);
    std::string err;
    if (!configureCommonCurlHandle(curl, opt, err))
        return CURLE_FAILED_INIT;
    std::string sink;
    curlcommon::BoundedStringSink responseSink{&sink};
    curlcommon::TransferProgressContext cancelContext{
        {}, {}, interrupted, false};
    if (curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_FILETIME, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                         curlcommon::appendStringCallback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseSink) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                         curlcommon::transferProgressCallback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelContext) !=
            CURLE_OK) {
        return CURLE_FAILED_INIT;
    }
    curlcommon::CurlSlist afterwards(nullptr, &curl_slist_free_all);
    if (folderReply &&
        (!curlcommon::appendToCurlSlist(afterwards, "*PWD") ||
         curl_easy_setopt(curl, CURLOPT_POSTQUOTE, afterwards.get()) !=
             CURLE_OK ||
         curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION,
                          captureFtpCommandReply) != CURLE_OK ||
         curl_easy_setopt(curl, CURLOPT_DEBUGDATA, folderReply) != CURLE_OK ||
         curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L) != CURLE_OK)) {
        return CURLE_FAILED_INIT;
    }
    CURLcode code = CURLE_OK;
    if (curlcommon::rejectInterrupted(interrupted, err, &code))
        return code;
    std::string detail;
    code = curlcommon::performWithErrorDetail(curl, detail);
    if (code == CURLE_OK) {
        (void)curl_easy_getinfo(curl, CURLINFO_FILETIME_T, &fileTime);
        (void)curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
                                &length);
    }
    return code;
}

// Without MLST, asks for the path as a file and then as a folder. Missing
// tells "not found" like a 550 to MLST does; Unknown, from a server that
// gives neither size nor time or from another failure, leaves the parent
// listing to decide.
enum class FtpProbeResult { Found, NotFound, Unknown, Interrupted };

FtpProbeResult probeFtpEntry(CURL *curl, const SessionOptions &opt,
                             const std::string &target,
                             const std::atomic<bool> *interrupted,
                             FileInfo &info) {
    curl_off_t fileTime = -1;
    curl_off_t length = -1;
    const CURLcode asFile = probeFtpUrl(curl, opt, buildFtpUrl(opt, target),
                                        interrupted, fileTime, length);
    if (asFile == CURLE_ABORTED_BY_CALLBACK)
        return FtpProbeResult::Interrupted;
    if (asFile == CURLE_OK) {
        if (fileTime < 0 && length < 0)
            return FtpProbeResult::Unknown;
        info = FileInfo{};
        info.name = remoteBaseName(target);
        info.is_dir = false;
        info.mode = 0100000u;
        if (length >= 0) {
            info.size = static_cast<std::uint64_t>(length);
            info.has_size = true;
        }
        if (fileTime >= 0)
            info.mtime = static_cast<std::uint64_t>(fileTime);
        return FtpProbeResult::Found;
    }
    // A missing parent folder fails its CWD before MDTM is sent.
    if (asFile == CURLE_REMOTE_ACCESS_DENIED)
        return FtpProbeResult::NotFound;
    if (asFile != CURLE_REMOTE_FILE_NOT_FOUND)
        return FtpProbeResult::Unknown;

    const CURLcode asFolder =
        probeFtpUrl(curl, opt, buildFtpUrl(opt, target, true), interrupted,
                    fileTime, length);
    if (asFolder == CURLE_ABORTED_BY_CALLBACK)
        return FtpProbeResult::Interrupted;
    if (asFolder == CURLE_OK) {
        info = FileInfo{};
        info.name = remoteBaseName(target);
        info.is_dir = true;
        info.mode = 0040000u;
        return FtpProbeResult::Found;
    }
    if (asFolder == CURLE_REMOTE_ACCESS_DENIED)
        return FtpProbeResult::NotFound;
    return FtpProbeResult::Unknown;
}

// Finds one remote entry. MLST answers on the control connection; servers
// without it, such as vsftpd, are asked with MDTM, SIZE and CWD, also on the
// control connection, and the parent directory listing is searched only when
// those cannot tell. A 550 reply is taken as "not found", as FTP does not
// tell it apart from denied access.
FtpLookupResult lookupFtpEntry(CURL *curl, const SessionOptions &opt,
                               const std::string &commandRoot,
                               const std::string &target,
                               const std::atomic<bool> *interrupted,
                               bool &mlstRejected, bool &mlsdRejected,
                               FileInfo &info, std::string &err,
                               CURLcode &curlCode, long &responseCode) {
    if (!mlstRejected) {
        FtpCommandReplyCapture capture;
        capture.commandPrefix = "MLST ";
        if (!runFtpCommands(
                curl, opt,
                {"*MLST " + curlcommon::serverPathBelow(commandRoot, target)},
                interrupted, err, curlCode, responseCode, &capture)) {
            return FtpLookupResult::Failed;
        }
        const long replyCode = ftpReplyCode(capture.reply);
        if (replyCode == 550)
            return FtpLookupResult::NotFound;
        const bool parsed =
            replyCode >= 200 && replyCode < 300 && !capture.overflow &&
            curlparser::parseFtpMlstReply(capture.reply, info) ==
                curlparser::ListingParseStatus::Success;
        if (parsed) {
            info.name = remoteBaseName(target);
            return FtpLookupResult::Found;
        }
        // Other failures, such as a busy file, retry through the listing
        // without giving up on MLST for later paths.
        if (replyCode == 0 || (replyCode >= 200 && replyCode < 300) ||
            isUnsupportedCommandReply(replyCode)) {
            mlstRejected = true;
        }
        info = FileInfo{};
        err.clear();
    }

    switch (probeFtpEntry(curl, opt, target, interrupted, info)) {
    case FtpProbeResult::Found:
        return FtpLookupResult::Found;
    case FtpProbeResult::NotFound:
        info = FileInfo{};
        return FtpLookupResult::NotFound;
    case FtpProbeResult::Interrupted:
        info = FileInfo{};
        curlCode = CURLE_ABORTED_BY_CALLBACK;
        err = "Interrupted";
        return FtpLookupResult::Failed;
    case FtpProbeResult::Unknown:
        info = FileInfo{};
        break;
    }

    std::vector<FileInfo> parentEntries;
    if (!fetchFtpListing(curl, opt, remoteParentPath(target), interrupted,
                         mlsdRejected, parentEntries, err, &curlCode,
                         &responseCode)) {
        return FtpLookupResult::Failed;
    }
    const std::string name = remoteBaseName(target);
    const auto it = std::find_if(
        parentEntries.begin(), parentEntries.end(),
        [&name](const FileInfo &entry) { return entry.name == name; });
    if (it == parentEntries.end())
        return FtpLookupResult::NotFound;
    info = *it;
    return FtpLookupResult::Found;
}

// FTP answers 550 both for a missing path and for refused access. After a
// failed DELE, RMD or RNFR, a lookup tells a missing path apart, so deleting
// it again counts as done.
RemoteError ftpPathErrorFromResult(CURL *curl, const SessionOptions &opt,
                                   const std::string &commandRoot,
                                   const std::string &target,
                                   const std::atomic<bool> *interrupted,
                                   bool &mlstRejected, bool &mlsdRejected,
                                   CURLcode code, long responseCode,
                                   const std::string &message) {
    RemoteError error = ftpErrorFromResult(code, responseCode, message, true);
    if (responseCode != 550)
        return error;
    FileInfo info;
    std::string lookupError;
    CURLcode lookupCode = CURLE_OK;
    long lookupResponse = 0;
    if (lookupFtpEntry(curl, opt, commandRoot, target, interrupted,
                       mlstRejected, mlsdRejected, info, lookupError,
                       lookupCode,
                       lookupResponse) == FtpLookupResult::NotFound) {
        error.kind = RemoteErrorKind::NotFound;
        error.commit_uncertain = false;
    }
    return error;
}

std::vector<std::string> ftpRenameCommands(const std::string &commandRoot,
                                           const std::string &from,
                                           const std::string &to) {
    return {"RNFR " + curlcommon::serverPathBelow(commandRoot, from),
            "RNTO " + curlcommon::serverPathBelow(commandRoot, to)};
}

// Renames `from` to `to`, replacing a file there. A server that refuses RNTO
// over an existing file, as IIS does by default, gets that file moved aside
// under a free name first, and moved back if the rename still fails, so it is
// never lost; once the rename succeeds, the file aside is deleted.
bool renameReplacingFile(CURL *curl, const SessionOptions &opt,
                         const std::string &commandRoot,
                         const std::string &from, const std::string &to,
                         const std::atomic<bool> *interrupted,
                         bool &mlstRejected, bool &mlsdRejected,
                         std::string &err, CURLcode &code, long &response) {
    if (runFtpCommands(curl, opt, ftpRenameCommands(commandRoot, from, to),
                       interrupted, err, code, response)) {
        return true;
    }
    if (from == to || response < 500 || response >= 600)
        return false;

    const std::string refusal = err;
    const CURLcode refusalCode = code;
    const long refusalResponse = response;
    const auto keepRefusal = [&] {
        err = refusal;
        code = refusalCode;
        response = refusalResponse;
        return false;
    };
    std::string stepError;
    CURLcode stepCode = CURLE_OK;
    long stepResponse = 0;
    FileInfo existing;
    if (lookupFtpEntry(curl, opt, commandRoot, to, interrupted, mlstRejected,
                       mlsdRejected, existing, stepError, stepCode,
                       stepResponse) != FtpLookupResult::Found ||
        existing.is_dir) {
        return keepRefusal();
    }
    std::random_device random;
    std::ostringstream asideName;
    asideName << to << ".openscp-backup-" << std::hex << random() << random();
    const std::string aside = asideName.str();
    FileInfo taken;
    if (lookupFtpEntry(curl, opt, commandRoot, aside, interrupted, mlstRejected,
                       mlsdRejected, taken, stepError, stepCode,
                       stepResponse) != FtpLookupResult::NotFound) {
        return keepRefusal();
    }
    // From here on a pause or a cancel has to wait: stopping halfway would
    // leave the old file aside and nothing at the destination.
    const std::atomic<bool> *const uninterrupted = nullptr;
    if (!runFtpCommands(curl, opt, ftpRenameCommands(commandRoot, to, aside),
                        uninterrupted, stepError, stepCode, stepResponse)) {
        return keepRefusal();
    }

    if (runFtpCommands(curl, opt, ftpRenameCommands(commandRoot, from, to),
                       uninterrupted, err, code, response)) {
        // A file left aside is all that a failed DELE costs.
        (void)runFtpCommands(
            curl, opt,
            {"DELE " + curlcommon::serverPathBelow(commandRoot, aside)},
            uninterrupted, stepError, stepCode, stepResponse);
        return true;
    }
    err += runFtpCommands(curl, opt, ftpRenameCommands(commandRoot, aside, to),
                          uninterrupted, stepError, stepCode, stepResponse)
               ? " [old destination restored]"
               : " [old destination remains at " + aside + "]";
    return false;
}

} // namespace

bool fetchFtpsServerPublicKeyPin(const SessionOptions &opt, std::string &pin,
                                 std::string &err) {
    pin.clear();
    err.clear();
    if (opt.protocol != Protocol::Ftps) {
        err = "Only FTPS connections present a TLS certificate.";
        return false;
    }
    if (!curlcommon::validateUrlHost(opt.host, "FTP host", err) ||
        !ensureCurlInitialized(err))
        return false;
    // Without credentials the handle logs in anonymously, and the probe stops
    // before that login completes.
    SessionOptions probeOptions = opt;
    probeOptions.username.clear();
    probeOptions.password.reset();
    probeOptions.ftps_mode = normalizeFtpsMode(probeOptions.ftps_mode);
    probeOptions.ftps_verify_peer = false;
    probeOptions.tls_pinned_public_key.reset();
    if (probeOptions.port == 0)
        probeOptions.port = defaultPortForProtocol(Protocol::Ftps);
    curlcommon::CurlEasySession session;
    if (!session.initialize(err) ||
        !configureCommonCurlHandle(session.get(), probeOptions, err))
        return false;
    return curlcommon::readServerPublicKeyPin(
        session.get(), buildFtpUrl(probeOptions, "/"),
        opt.connection_stop_token, pin, err);
}

CurlFtpClient::CurlFtpClient(Protocol protocol)
    : protocol_(isFtpFamilyProtocol(protocol) ? protocol : Protocol::Ftp),
      state_(std::make_unique<curlcommon::CurlClientState>(
          defaultFtpOptions(protocol_))) {
}

CurlFtpClient::~CurlFtpClient() {
    disconnect();
}

bool CurlFtpClient::connect(const SessionOptions &opt, std::string &err) {
    auto operation = state_->beginOperation();
    clearLastOperationError();
    err.clear();
    if (operation.disconnecting()) {
        err = "Interrupted";
        setLastOperationError(RemoteErrorKind::Canceled, err);
        return false;
    }
    if (!curlcommon::validateUrlHost(opt.host, "FTP host", err)) {
        setLastOperationError(RemoteErrorKind::InvalidRequest, err);
        return false;
    }
    if (!isFtpFamilyProtocol(opt.protocol)) {
        err = "CurlFtpClient only supports FTP and FTPS protocols.";
        setLastOperationError(RemoteErrorKind::InvalidRequest, err);
        return false;
    }
    if (opt.protocol != protocol_) {
        err = std::string("CurlFtpClient protocol mismatch: expected ") +
              protocolLabel(protocol_) + ", got " +
              protocolLabel(opt.protocol) + ".";
        setLastOperationError(RemoteErrorKind::InvalidRequest, err);
        return false;
    }
    if (opt.jump_host.has_value() && !opt.jump_host->empty()) {
        err = "FTP/FTPS backend does not support SSH jump host.";
        setLastOperationError(RemoteErrorKind::Unsupported, err);
        return false;
    }
    if (!ensureCurlInitialized(err)) {
        setLastOperationError(RemoteErrorKind::LocalIo, err);
        return false;
    }

    SessionOptions normalized = opt;
    normalized.protocol = protocol_;
    normalized.ftps_mode = normalizeFtpsMode(normalized.ftps_mode);
    if (normalized.port == 0)
        normalized.port = defaultPortForProtocol(protocol_);

    state_->prepareForConnect();
    auto newEasySession = std::make_unique<curlcommon::CurlEasySession>();
    if (!newEasySession->initialize(err)) {
        setLastOperationError(RemoteErrorKind::LocalIo, err);
        return false;
    }
    CURL *curl = newEasySession->get();
    if (!configureCommonCurlHandle(curl, normalized, err)) {
        setLastOperationError(RemoteErrorKind::InvalidRequest, err);
        return false;
    }

    const std::string url = buildFtpUrl(normalized, "/");
    // Authenticate and obtain the login directory without opening a data
    // connection or downloading a potentially huge root listing.
    curlcommon::CurlSlist probeCommands(nullptr, &curl_slist_free_all);
    if (!curlcommon::appendToCurlSlist(probeCommands, "PWD")) {
        err = "Could not allocate FTP connection probe command.";
        setLastOperationError(RemoteErrorKind::LocalIo, err);
        return false;
    }
    curlcommon::TransferProgressContext cancelContext{
        {},
        [token = opt.connection_stop_token] { return token.stop_requested(); },
        operation.interrupted(),
        false};
    if (curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_QUOTE, probeCommands.get()) !=
            CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                         curlcommon::transferProgressCallback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelContext) !=
            CURLE_OK) {
        err = "Could not configure FTP connection probe.";
        setLastOperationError(RemoteErrorKind::LocalIo, err);
        return false;
    }

    CURLcode rc = CURLE_OK;
    if (curlcommon::rejectInterrupted(operation.interrupted(), err, &rc)) {
        setLastOperationError(RemoteErrorKind::Canceled, err,
                              static_cast<std::int64_t>(rc));
        return false;
    }
    std::string detail;
    rc = curlcommon::performWithErrorDetail(curl, detail);
    long responseCode = 0;
    (void)curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);
    if (operation.interrupted()->load() ||
        opt.connection_stop_token.stop_requested()) {
        err = "Interrupted";
        setLastOperationError(
            RemoteErrorKind::Canceled, err,
            static_cast<std::int64_t>(CURLE_ABORTED_BY_CALLBACK));
        return false;
    }
    if (rc != CURLE_OK) {
        err = formatCurlProbeFailure(normalized.protocol, rc, detail,
                                     responseCode);
        setLastOperationError(ftpErrorFromResult(rc, responseCode, err));
        return false;
    }

    char *entryPath = nullptr;
    if (curl_easy_getinfo(curl, CURLINFO_FTP_ENTRY_PATH, &entryPath) !=
        CURLE_OK) {
        err = "Could not determine the FTP login directory.";
        setLastOperationError(RemoteErrorKind::Protocol, err);
        return false;
    }
    std::string commandRoot;
    if (!normalizeFtpCommandRoot(entryPath, commandRoot, err)) {
        setLastOperationError(RemoteErrorKind::Protocol, err);
        return false;
    }

    mlstRejected_ = false;
    mlsdRejected_ = false;
    normalized.connection_stop_token = {};
    state_->commitConnection(
        std::make_shared<const SessionOptions>(std::move(normalized)),
        std::move(newEasySession), std::move(commandRoot));
    return true;
}

void CurlFtpClient::disconnect() {
    state_->disconnect(defaultFtpOptions(protocol_));
}

void CurlFtpClient::interrupt() {
    state_->requestInterrupt();
}

void CurlFtpClient::clearInterrupt() {
    state_->clearInterrupt();
}

bool CurlFtpClient::isConnected() const {
    return state_->isConnected();
}

bool CurlFtpClient::list(const std::string &remote_path,
                         std::vector<FileInfo> &out, std::string &err) {
    clearLastOperationError();
    out.clear();
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_path});
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;

    CURLcode rc = CURLE_OK;
    long responseCode = 0;
    const bool ok = fetchFtpListing(connection.session->get(), opt, remote_path,
                                    operation.interrupted(), mlsdRejected_, out,
                                    err, &rc, &responseCode);
    if (!ok) {
        if (rc == CURLE_ABORTED_BY_CALLBACK && operation.interrupted()->load())
            err = "Interrupted";
        setLastOperationError(ftpErrorFromResult(rc, responseCode, err));
    }
    return ok;
}

bool CurlFtpClient::get(const std::string &remote, const std::string &local,
                        std::string &err,
                        std::function<void(std::size_t, std::size_t)> progress,
                        std::function<bool()> shouldCancel, bool resume) {
    clearLastOperationError();
    setLastDownloadModifiedTime(std::nullopt);
    if (resume) {
        err = std::string(protocolLabel(protocol_)) +
              " backend does not support resume.";
        setLastOperationError(RemoteErrorKind::Unsupported, err);
        return false;
    }
    const std::string_view preflightError =
        normalizeRemotePath(remote) == "/" || local.empty()
            ? "FTP download requires a file path and local destination."
            : "";
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote}, preflightError);
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;

    const std::string url = buildFtpUrl(opt, remote);
    RemoteError failure;
    long replyCode = 0;
    if (!curlcommon::downloadToLocalFile(
            connection.session->get(), local, opt.local_file_durability,
            std::move(progress), std::move(shouldCancel),
            operation.interrupted(),
            std::string(protocolLabel(opt.protocol)) + " download",
            [&](CURL *curl, std::FILE *file,
                curlcommon::TransferProgressContext &progressContext,
                std::string &configurationError) {
                // FILETIME sends MDTM on the control connection, so the
                // file's time comes without a later stat.
                return configureCommonCurlHandle(curl, opt,
                                                 configurationError) &&
                       curlcommon::configureFileDownload(
                           curl, file, progressContext, configurationError) &&
                       curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) ==
                           CURLE_OK &&
                       curl_easy_setopt(curl, CURLOPT_FILETIME, 1L) ==
                           CURLE_OK &&
                       followReplyCode(curl, replyCode);
            },
            [&](CURLcode code, long, const std::string &message) {
                return ftpErrorFromResult(code, replyCode, message);
            },
            [&](long,
                std::string &responseError) -> std::optional<RemoteError> {
                if (!isRefusal(replyCode))
                    return std::nullopt;
                responseError = std::string(protocolLabel(opt.protocol)) +
                                " download was rejected (server response " +
                                std::to_string(replyCode) + ").";
                return curlcommon::errorFromCurl(CURLE_REMOTE_FILE_NOT_FOUND,
                                                 responseError, replyCode);
            },
            failure, err)) {
        setLastOperationError(failure);
        return false;
    }
    curl_off_t fileTime = -1;
    if (curl_easy_getinfo(connection.session->get(), CURLINFO_FILETIME_T,
                          &fileTime) == CURLE_OK &&
        fileTime > 0) {
        setLastDownloadModifiedTime(static_cast<std::uint64_t>(fileTime));
    }
    return true;
}

bool CurlFtpClient::put(const std::string &local, const std::string &remote,
                        std::string &err,
                        std::function<void(std::size_t, std::size_t)> progress,
                        std::function<bool()> shouldCancel, bool resume) {
    clearLastOperationError();
    if (resume) {
        err = std::string(protocolLabel(protocol_)) +
              " backend does not support resume.";
        setLastOperationError(RemoteErrorKind::Unsupported, err);
        return false;
    }
    const std::string_view preflightError =
        normalizeRemotePath(remote) == "/" || local.empty()
            ? "FTP upload requires a local file and remote file path."
            : "";
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote}, preflightError);
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;
    const std::string &commandRoot = connection.commandRoot;

    const std::string remotePartial =
        partialPathFor(normalizeRemotePath(remote));
    curlcommon::ActiveDestinationLease destinationLease(
        ftpDestinationKey(opt, remote));
    curlcommon::ActiveDestinationLease partialLease(
        ftpDestinationKey(opt, remotePartial));
    if (!destinationLease.acquired() || !partialLease.acquired()) {
        err = "Another transfer is already using this remote destination.";
        setLastOperationError(RemoteErrorKind::Conflict, err);
        return false;
    }

    CURL *curl = connection.session->get();
    const std::string url = buildFtpUrl(opt, remotePartial);
    RemoteError failure;
    long replyCode = 0;
    if (!curlcommon::uploadFromLocalFile(
            curl, local, std::move(progress), std::move(shouldCancel),
            operation.interrupted(),
            std::string(protocolLabel(opt.protocol)) + " upload",
            [&](CURL *handle, std::FILE *file, curl_off_t fileSize,
                curlcommon::TransferProgressContext &progressContext,
                std::string &configurationError) {
                return configureCommonCurlHandle(handle, opt,
                                                 configurationError) &&
                       curlcommon::configureFileUpload(handle, file, fileSize,
                                                       progressContext,
                                                       configurationError) &&
                       curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) ==
                           CURLE_OK &&
                       // The queue creates missing folders before the upload.
                       // One CWD reaches the folder, so this recreates only
                       // its last level if that went away since.
                       curl_easy_setopt(handle, CURLOPT_FTP_CREATE_MISSING_DIRS,
                                        CURLFTP_CREATE_DIR_RETRY) == CURLE_OK &&
                       curl_easy_setopt(
                           handle, CURLOPT_FTP_RESPONSE_TIMEOUT,
                           static_cast<long>(
                               curlcommon::uploadReplyLimit(fileSize)
                                   .count())) == CURLE_OK &&
                       followReplyCode(handle, replyCode);
            },
            [&](CURLcode code, long, const std::string &message) {
                return ftpErrorFromResult(code, replyCode, message);
            },
            [&](long,
                std::string &responseError) -> std::optional<RemoteError> {
                if (!isRefusal(replyCode))
                    return std::nullopt;
                responseError = std::string(protocolLabel(opt.protocol)) +
                                " upload was rejected (server response " +
                                std::to_string(replyCode) + ").";
                return curlcommon::errorFromCurl(CURLE_UPLOAD_FAILED,
                                                 responseError, replyCode);
            },
            failure, err)) {
        setLastOperationError(failure);
        return false;
    }

    CURLcode renameCode = CURLE_OK;
    long renameResponse = 0;
    if (!renameReplacingFile(curl, opt, commandRoot, remotePartial,
                             normalizeRemotePath(remote),
                             operation.interrupted(), mlstRejected_,
                             mlsdRejected_, err, renameCode, renameResponse)) {
        setLastOperationError(
            ftpErrorFromResult(renameCode, renameResponse, err, true));
        return false;
    }
    return true;
}

bool CurlFtpClient::exists(const std::string &remote_path, bool &isDir,
                           std::string &err) {
    isDir = false;
    FileInfo info{};
    if (!stat(remote_path, info, err))
        return false;
    isDir = info.is_dir;
    return true;
}

bool CurlFtpClient::stat(const std::string &remote_path, FileInfo &info,
                         std::string &err) {
    clearLastOperationError();
    info = FileInfo{};
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_path});
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const std::string target = normalizeRemotePath(remote_path);
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;
    CURLcode rc = CURLE_OK;
    long responseCode = 0;
    if (target == "/") {
        // The root needs no lookup, but a health check asks for it to learn
        // whether the server still answers.
        if (!runFtpCommands(connection.session->get(), opt, {"PWD"},
                            operation.interrupted(), err, rc, responseCode)) {
            setLastOperationError(ftpErrorFromResult(rc, responseCode, err));
            return false;
        }
        info.name = "/";
        info.is_dir = true;
        info.mode = 0040000u;
        return true;
    }
    switch (lookupFtpEntry(connection.session->get(), opt,
                           connection.commandRoot, target,
                           operation.interrupted(), mlstRejected_,
                           mlsdRejected_, info, err, rc, responseCode)) {
    case FtpLookupResult::Found:
        return true;
    case FtpLookupResult::NotFound:
        info = FileInfo{};
        err.clear(); // "not found" remains source-compatible and
                     // non-exceptional.
        setLastOperationError(RemoteErrorKind::NotFound,
                              "Remote path was not found.", 550);
        return false;
    case FtpLookupResult::Failed:
        break;
    }
    info = FileInfo{};
    if (rc == CURLE_ABORTED_BY_CALLBACK && operation.interrupted()->load())
        err = "Interrupted";
    setLastOperationError(ftpErrorFromResult(rc, responseCode, err));
    return false;
}

bool CurlFtpClient::chmod(const std::string &remote_path, std::uint32_t mode,
                          std::string &err) {
    clearLastOperationError();
    (void)remote_path;
    (void)mode;
    const bool ok = unsupportedFtpOperation("chmod", err);
    setLastOperationError(RemoteErrorKind::Unsupported, err);
    return ok;
}

bool CurlFtpClient::mkdir(const std::string &remote_dir, std::string &err,
                          unsigned int mode) {
    clearLastOperationError();
    (void)mode;
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_dir});
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const std::string target = normalizeRemotePath(remote_dir);
    if (target == "/")
        return true;

    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;
    const std::string &commandRoot = connection.commandRoot;
    CURLcode rc = CURLE_OK;
    long responseCode = 0;
    const bool ok = runFtpCommands(
        connection.session->get(), opt,
        {"MKD " + curlcommon::serverPathBelow(commandRoot, target)},
        operation.interrupted(), err, rc, responseCode);
    if (!ok)
        setLastOperationError(ftpErrorFromResult(rc, responseCode, err, true));
    return ok;
}

bool CurlFtpClient::removeFile(const std::string &remote_path,
                               std::string &err) {
    clearLastOperationError();
    const std::string target = normalizeRemotePath(remote_path);
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_path},
        target == "/" ? "Refusing to delete the FTP server root." : "");
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;
    const std::string &commandRoot = connection.commandRoot;
    CURLcode rc = CURLE_OK;
    long responseCode = 0;
    const bool ok = runFtpCommands(
        connection.session->get(), opt,
        {"DELE " + curlcommon::serverPathBelow(commandRoot, target)},
        operation.interrupted(), err, rc, responseCode);
    if (!ok) {
        setLastOperationError(ftpPathErrorFromResult(
            connection.session->get(), opt, commandRoot, target,
            operation.interrupted(), mlstRejected_, mlsdRejected_, rc,
            responseCode, err));
    }
    return ok;
}

bool CurlFtpClient::removeDir(const std::string &remote_dir, std::string &err) {
    clearLastOperationError();
    const std::string target = normalizeRemotePath(remote_dir);
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_dir},
        target == "/" ? "Refusing to delete the FTP server root." : "");
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;
    const std::string &commandRoot = connection.commandRoot;
    CURLcode rc = CURLE_OK;
    long responseCode = 0;
    const bool ok = runFtpCommands(
        connection.session->get(), opt,
        {"RMD " + curlcommon::serverPathBelow(commandRoot, target)},
        operation.interrupted(), err, rc, responseCode);
    if (!ok) {
        setLastOperationError(ftpPathErrorFromResult(
            connection.session->get(), opt, commandRoot, target,
            operation.interrupted(), mlstRejected_, mlsdRejected_, rc,
            responseCode, err));
    }
    return ok;
}

// FTP cannot ask whether an entry is a link, but many servers tell where they
// really are after entering one.
bool CurlFtpClient::isLink(const std::string &remote_path, std::string &err) {
    clearLastOperationError();
    const std::string target = normalizeRemotePath(remote_path);
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_path});
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const auto enter = [&](const std::string &folder, std::string &reached) {
        FtpCommandReplyCapture capture;
        capture.commandPrefix = "PWD";
        curl_off_t fileTime = -1;
        curl_off_t length = -1;
        const CURLcode rc =
            probeFtpUrl(connection.session->get(), *connection.options,
                        buildFtpUrl(*connection.options, folder, true),
                        operation.interrupted(), fileTime, length, &capture);
        if (rc != CURLE_OK) {
            err = std::string(protocolLabel(protocol_)) +
                  " folder could not be opened: " + curl_easy_strerror(rc);
            setLastOperationError(curlcommon::errorFromCurl(rc, err));
            return false;
        }
        reached = pathInPwdReply(capture.reply);
        return true;
    };

    std::string reached;
    if (!enter(target, reached) || reached.empty() ||
        reached == curlcommon::serverPathBelow(connection.commandRoot, target))
        return false;
    // The link can also be one of the folders above.
    std::string above;
    return enter(remoteParentPath(target), above) && !above.empty() &&
           reached !=
               curlcommon::serverPathBelow(above, "/" + remoteBaseName(target));
}

bool CurlFtpClient::removeLink(const std::string &remote_path,
                               std::string &err) {
    clearLastOperationError();
    const std::string target = normalizeRemotePath(remote_path);
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {remote_path},
        target == "/" ? "Refusing to delete the FTP server root." : "");
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    // FTP cannot ask whether an entry is a link, but RMD takes a Windows
    // junction away, DELE any other link, and neither a folder in use.
    for (const std::string command : {"RMD ", "DELE "}) {
        FtpCommandReplyCapture capture;
        capture.commandPrefix = command;
        CURLcode rc = CURLE_OK;
        long responseCode = 0;
        if (!runFtpCommands(
                connection.session->get(), *connection.options,
                {"*" + command +
                 curlcommon::serverPathBelow(connection.commandRoot, target)},
                operation.interrupted(), err, rc, responseCode, &capture)) {
            setLastOperationError(
                ftpErrorFromResult(rc, responseCode, err, true));
            return false;
        }
        const long replyCode = ftpReplyCode(capture.reply);
        if (replyCode >= 200 && replyCode < 300)
            return true;
        if (capture.reply.find("not empty") != std::string::npos)
            return false;
        // It can be a link that has to stay, and so has what is behind it.
        if (command == "DELE " &&
            capture.reply.find("Permission denied") != std::string::npos) {
            err = std::string(protocolLabel(protocol_)) +
                  " command was rejected (server response " +
                  std::to_string(replyCode) + ").";
            setLastOperationError(RemoteErrorKind::PermissionDenied, err,
                                  replyCode);
            return false;
        }
    }
    return false;
}

bool CurlFtpClient::rename(const std::string &from, const std::string &to,
                           std::string &err, bool overwrite) {
    clearLastOperationError();
    const std::string source = normalizeRemotePath(from);
    const std::string destination = normalizeRemotePath(to);
    auto operation = state_->beginConnectedOperation(
        err, protocolLabel(protocol_), {from, to},
        source == "/" || destination == "/"
            ? "Refusing to rename the FTP server root."
            : "");
    if (!operation) {
        setLastOperationError(operation.failure());
        return false;
    }
    const auto &connection = operation.connection();
    const SessionOptions &opt = *connection.options;
    const std::string &commandRoot = connection.commandRoot;
    if (!overwrite) {
        FileInfo existing;
        CURLcode lookupCode = CURLE_OK;
        long lookupResponse = 0;
        const FtpLookupResult lookup = lookupFtpEntry(
            connection.session->get(), opt, commandRoot, destination,
            operation.interrupted(), mlstRejected_, mlsdRejected_, existing,
            err, lookupCode, lookupResponse);
        if (lookup == FtpLookupResult::Failed) {
            setLastOperationError(
                ftpErrorFromResult(lookupCode, lookupResponse, err));
            return false;
        }
        if (lookup == FtpLookupResult::Found) {
            err = "FTP rename destination already exists.";
            setLastOperationError(RemoteErrorKind::Conflict, err, 550);
            return false;
        }
        err.clear();
    }

    CURLcode rc = CURLE_OK;
    long responseCode = 0;
    const bool ok =
        overwrite ? renameReplacingFile(connection.session->get(), opt,
                                        commandRoot, source, destination,
                                        operation.interrupted(), mlstRejected_,
                                        mlsdRejected_, err, rc, responseCode)
                  : runFtpCommands(
                        connection.session->get(), opt,
                        ftpRenameCommands(commandRoot, source, destination),
                        operation.interrupted(), err, rc, responseCode);
    if (!ok) {
        setLastOperationError(ftpPathErrorFromResult(
            connection.session->get(), opt, commandRoot, source,
            operation.interrupted(), mlstRejected_, mlsdRejected_, rc,
            responseCode, err));
    }
    return ok;
}

} // namespace openscp
