// Shared internal helpers for libcurl-based backends (FTP/WebDAV).
#include "CurlBackendCommon.hpp"

#include "common/AsciiText.hpp"
#include "common/UniqueFile.hpp"
#include "openscp/RemotePath.hpp"
#include "openscp/SafeLocalFile.hpp"

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>

#ifdef _WIN32
#include "common/Win32Text.hpp"
#include "curl/WindowsServerTrust_win.hpp"

#include <windows.h>
#else
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace openscp::curlcommon {
namespace {

std::mutex activeDestinationMutex;
std::unordered_set<std::string> activeDestinations;

std::string localDestinationKey(const std::string &path) {
#ifdef _WIN32
    // The full path, with the letter case NTFS ignores folded, from UTF-16:
    // std::filesystem would read the UTF-8 bytes in the system code page and
    // throw on a sequence that page does not have.
    std::wstring wide;
    if (!win32::toWidePath(path, wide))
        return std::string("local:") + path;
    const DWORD length = ::GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
    if (length == 0)
        return std::string("local:") + path;
    std::wstring full(length, L'\0');
    const DWORD written =
        ::GetFullPathNameW(wide.c_str(), length, full.data(), nullptr);
    full.resize(written < length ? written : 0);
    if (full.empty() ||
        ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, full.data(),
                        static_cast<int>(full.size()), full.data(),
                        static_cast<int>(full.size()), nullptr, nullptr,
                        0) == 0)
        return std::string("local:") + path;
    return std::string("local:") + win32::toUtf8(full);
#else
    std::error_code pathError;
    const std::filesystem::path absolutePath =
        std::filesystem::absolute(std::filesystem::path(path), pathError);
    if (pathError)
        return std::string("local:") + path;
    return std::string("local:") + absolutePath.lexically_normal().string();
#endif
}

size_t readFileCallback(char *ptr, size_t size, size_t nmemb, void *userdata) {
    if (!userdata)
        return 0;
    std::FILE *file = static_cast<std::FILE *>(userdata);
    const size_t total = size * nmemb;
    return std::fread(ptr, 1, total, file);
}

RemoteError makeRemoteError(RemoteErrorKind kind, std::string message,
                            std::int64_t nativeCode = 0) {
    RemoteError error;
    error.kind = kind;
    error.message = std::move(message);
    error.native_code = nativeCode;
    return error;
}

#if LIBCURL_VERSION_NUM >= 0x075500
const char *curlProtocolName(CurlUrlScheme scheme) {
    switch (scheme) {
    case CurlUrlScheme::Ftp:
        return "ftp";
    case CurlUrlScheme::Ftps:
        return "ftps";
    case CurlUrlScheme::Http:
        return "http";
    case CurlUrlScheme::Https:
        return "https";
    }
    return "";
}
#else
long curlProtocolMask(CurlUrlScheme scheme) {
    switch (scheme) {
    case CurlUrlScheme::Ftp:
        return static_cast<long>(CURLPROTO_FTP);
    case CurlUrlScheme::Ftps:
        return static_cast<long>(CURLPROTO_FTPS);
    case CurlUrlScheme::Http:
        return static_cast<long>(CURLPROTO_HTTP);
    case CurlUrlScheme::Https:
        return static_cast<long>(CURLPROTO_HTTPS);
    }
    return 0L;
}
#endif

} // namespace

bool ensureCurlInitialized(std::string &err) {
    static std::once_flag initFlag;
    static CURLcode initResult = CURLE_OK;
    // libcurl global init is process-wide and must run exactly once.
    std::call_once(initFlag,
                   [] { initResult = curl_global_init(CURL_GLOBAL_DEFAULT); });
    if (initResult != CURLE_OK) {
        err = std::string("libcurl initialization failed: ") +
              curl_easy_strerror(initResult);
        return false;
    }
    return true;
}

CurlEasySession::~CurlEasySession() {
    if (!handle_)
        return;
    // Before libcurl 8.24, closing an FTP connection sends QUIT and waits for
    // its answer, up to 30 seconds when the server has gone silent. Without the
    // reading side, it only sends it.
    curl_socket_t socket = CURL_SOCKET_BAD;
    if (curl_easy_getinfo(handle_, CURLINFO_ACTIVESOCKET, &socket) ==
            CURLE_OK &&
        socket != CURL_SOCKET_BAD) {
#ifdef _WIN32
        (void)::shutdown(socket, SD_RECEIVE);
#else
        (void)::shutdown(socket, SHUT_RD);
#endif
    }
    curl_easy_cleanup(handle_);
}

bool CurlEasySession::initialize(std::string &err) {
    if (handle_)
        return true;
    if (!ensureCurlInitialized(err))
        return false;
    handle_ = curl_easy_init();
    if (!handle_) {
        err = "Could not create CURL handle.";
        return false;
    }
    return true;
}

CurlClientState::Operation::Operation(CurlClientState &owner)
    : owner_(&owner), lock_(owner.operationMutex_) {
}

CurlClientState::Operation::Operation(Operation &&other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)),
      lock_(std::move(other.lock_)) {
}

CurlClientState::ConnectedOperation::ConnectedOperation(
    Operation operation, CurlConnectionSnapshot connection, RemoteError failure)
    : operation_(std::move(operation)), connection_(std::move(connection)),
      failure_(std::move(failure)) {
}

bool CurlClientState::Operation::disconnecting() const noexcept {
    return owner_ && owner_->disconnecting_.load();
}

std::atomic<bool> *CurlClientState::Operation::interrupted() const noexcept {
    return owner_ ? &owner_->interrupted_ : nullptr;
}

CurlClientState::CurlClientState(SessionOptions defaultOptions)
    : options_(
          std::make_shared<const SessionOptions>(std::move(defaultOptions))) {
}

CurlClientState::~CurlClientState() = default;

CurlClientState::Operation CurlClientState::beginOperation() {
    return Operation(*this);
}

CurlClientState::ConnectedOperation CurlClientState::beginConnectedOperation(
    std::string &err, const char *backendLabel,
    std::initializer_list<std::string_view> remotePaths,
    std::string_view semanticError) {
    auto operation = beginOperation();
    err.clear();

    const auto failure = [&](RemoteErrorKind kind, std::string message,
                             std::int64_t nativeCode = 0) {
        err = message;
        RemoteError error;
        error.kind = kind;
        error.message = std::move(message);
        error.native_code = nativeCode;
        return ConnectedOperation(std::move(operation), {}, std::move(error));
    };

    if (operation.disconnecting())
        return failure(RemoteErrorKind::Canceled, "Interrupted");
    for (const std::string_view remotePath : remotePaths) {
        if (!validateRemotePath(std::string(remotePath), backendLabel, err)) {
            return failure(RemoteErrorKind::InvalidRequest, err);
        }
    }
    if (!semanticError.empty())
        return failure(RemoteErrorKind::InvalidRequest,
                       std::string(semanticError));

    CurlConnectionSnapshot connection = snapshot(operation);
    if (!connection)
        return failure(RemoteErrorKind::Connection, "Not connected.");
    if (!ensureCurlInitialized(err))
        return failure(RemoteErrorKind::LocalIo, err);
    return ConnectedOperation(std::move(operation), std::move(connection));
}

void CurlClientState::prepareForConnect() {
    std::lock_guard<std::mutex> lock(stateMutex_);
    connected_ = false;
    session_.reset();
}

void CurlClientState::commitConnection(
    std::shared_ptr<const SessionOptions> options,
    std::unique_ptr<CurlEasySession> session, std::string commandRoot) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    options_ = std::move(options);
    session_ = std::move(session);
    commandRoot_ = normalizeRemotePath(commandRoot);
    connected_ = options_ && session_ && session_->get();
}

void CurlClientState::disconnect(SessionOptions defaultOptions) {
    disconnecting_.store(true);
    interrupted_.store(true);
    std::lock_guard<std::mutex> operationLock(operationMutex_);
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        session_.reset();
        options_ =
            std::make_shared<const SessionOptions>(std::move(defaultOptions));
        commandRoot_ = "/";
        connected_ = false;
    }
    interrupted_.store(false);
    disconnecting_.store(false);
}

void CurlClientState::requestInterrupt() noexcept {
    interrupted_.store(true);
}

void CurlClientState::clearInterrupt() noexcept {
    interrupted_.store(false);
}

bool CurlClientState::isConnected() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return connected_;
}

CurlConnectionSnapshot
CurlClientState::snapshot(const Operation &operation) const {
    if (operation.owner_ != this)
        return {};
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!connected_)
        return {};
    return {options_, session_.get(), commandRoot_};
}

bool appendToCurlSlist(CurlSlist &list, const std::string &item) {
    curl_slist *head = curl_slist_append(list.get(), item.c_str());
    if (!head)
        return false;
    (void)list.release();
    list.reset(head);
    return true;
}

bool rejectInterrupted(const std::atomic<bool> *interrupted, std::string &err,
                       CURLcode *curlCodeOut) {
    if (!interrupted || !interrupted->load())
        return false;
    if (curlCodeOut)
        *curlCodeOut = CURLE_ABORTED_BY_CALLBACK;
    err = "Interrupted";
    return true;
}

std::string trimAscii(std::string value) {
    std::size_t first = 0;
    std::size_t last = value.size();
    while (first < last && ascii::isSpace(value[first]))
        ++first;
    while (last > first && ascii::isSpace(value[last - 1]))
        --last;
    // Shift the retained content once, after scanning the bounds in O(L).
    value.resize(last);
    value.erase(0, first);
    return value;
}

std::string toLowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), ascii::toLower);
    return value;
}

bool parseUnsignedDec(std::string_view token, std::uint64_t &out) {
    if (token.empty())
        return false;
    std::uint64_t value = 0;
    for (char ch : token) {
        if (ch < '0' || ch > '9')
            return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

bool validateUrlHost(const std::string &host, const char *fieldLabel,
                     std::string &err) {
    const std::string label =
        (fieldLabel && *fieldLabel) ? fieldLabel : "Remote host";
    if (host.empty()) {
        err = label + " is required.";
        return false;
    }

    const auto forbiddenAuthorityCharacter = [](const unsigned char ch) {
        return ch < 0x20 || ch == 0x7f || ch == ' ' || ch == '/' ||
               ch == '\\' || ch == '@' || ch == '?' || ch == '#';
    };
    if (std::any_of(host.begin(), host.end(), forbiddenAuthorityCharacter)) {
        err = label + " contains a forbidden URL authority character.";
        return false;
    }

    const bool bracketed = host.front() == '[' || host.back() == ']';
    if (bracketed) {
        if (host.size() < 4 || host.front() != '[' || host.back() != ']' ||
            host.find('[', 1) != std::string::npos ||
            host.find(']') != host.size() - 1) {
            err = label + " contains malformed IPv6 brackets.";
            return false;
        }
        const std::string_view literal =
            std::string_view(host).substr(1, host.size() - 2);
        if (literal.find(':') == std::string_view::npos) {
            err = label + " contains brackets around a non-IPv6 host.";
            return false;
        }
        return true;
    }

    if (host.find('[') != std::string::npos ||
        host.find(']') != std::string::npos) {
        err = label + " contains malformed IPv6 brackets.";
        return false;
    }

    const std::size_t firstColon = host.find(':');
    if (firstColon != std::string::npos &&
        host.find(':', firstColon + 1) == std::string::npos) {
        err =
            label + " must not include a port; use the separate port setting.";
        return false;
    }
    if (firstColon == std::string::npos &&
        host.find('%') != std::string::npos) {
        err = label + " contains an invalid percent escape.";
        return false;
    }
    return true;
}

std::string normalizeHostAuthorityForUrl(const std::string &host) {
    if (host.find(':') != std::string::npos &&
        host.find(']') == std::string::npos) {
        return "[" + host + "]";
    }
    return host;
}

bool validateRemotePath(const std::string &path, const char *backendLabel,
                        std::string &err) {
    if (path.find('\0') != std::string::npos ||
        path.find('\r') != std::string::npos ||
        path.find('\n') != std::string::npos) {
        err = std::string(backendLabel ? backendLabel : "Remote") +
              " path contains a forbidden control character.";
        return false;
    }
    return true;
}

std::string serverPathBelow(std::string_view root,
                            std::string_view logicalPath) {
    std::string base = normalizeRemotePath(root);
    std::string logical = normalizeRemotePath(logicalPath);
    if (base == "/")
        return logical;
    if (logical == "/")
        return base;
    return base + logical;
}

bool webDavLogicalPath(std::string_view basePath, std::string_view serverPath,
                       std::string &logicalPath) {
    const std::string base = normalizeRemotePath(basePath);
    const std::string server = normalizeRemotePath(serverPath);
    if (base == "/") {
        logicalPath = server;
        return true;
    }
    if (server == base) {
        logicalPath = "/";
        return true;
    }
    const std::string prefix = base + "/";
    if (server.rfind(prefix, 0) != 0)
        return false;
    logicalPath =
        normalizeRemotePath(std::string_view(server).substr(base.size()));
    return true;
}

bool isWebDavCollectionRedirect(std::string_view redirectUrl,
                                std::string_view serverPath) {
    const std::string path = normalizeRemotePath(serverPath);
    if (path == "/")
        return false;
    CURLU *url = curl_url();
    if (!url)
        return false;
    const std::string redirect(redirectUrl);
    char *redirectPath = nullptr;
    const bool matches =
        curl_url_set(url, CURLUPART_URL, redirect.c_str(), 0) == CURLUE_OK &&
        curl_url_get(url, CURLUPART_PATH, &redirectPath, CURLU_URLDECODE) ==
            CURLUE_OK &&
        redirectPath && path + "/" == redirectPath;
    curl_free(redirectPath);
    curl_url_cleanup(url);
    return matches;
}

bool isCompletedWebDavGetStatus(long statusCode) {
    return statusCode == 200;
}

bool isCompletedWebDavWriteStatus(long statusCode) {
    return statusCode == 200 || statusCode == 201 || statusCode == 204;
}

std::optional<std::uint32_t> parseRetryAfter(std::string_view value,
                                             std::time_t now) {
    constexpr std::uint64_t maxRetrySeconds = 60;
    const std::string normalized = trimAscii(std::string(value));
    std::uint64_t seconds = 0;
    if (parseUnsignedDec(normalized, seconds)) {
        return static_cast<std::uint32_t>(
            std::min<std::uint64_t>(seconds, maxRetrySeconds));
    }

    const std::time_t retryAt = curl_getdate(normalized.c_str(), nullptr);
    if (retryAt < 0)
        return std::nullopt;
    if (retryAt <= now)
        return std::uint32_t{0};
    const auto delay = static_cast<std::uint64_t>(retryAt - now);
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(delay, maxRetrySeconds));
}

std::string encodeUrlPath(const std::string &path) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(path.size());
    for (const char character : path) {
        const auto c = static_cast<unsigned char>(character);
        const bool unreserved = ascii::isAlphanumeric(character) || c == '-' ||
                                c == '.' || c == '_' || c == '~' || c == '/';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0x0f]);
            out.push_back(hex[c & 0x0f]);
        }
    }
    return out;
}

std::string encodeFtpUrlPath(std::string_view logicalPath, bool directory) {
    std::string normalized = normalizeRemotePath(logicalPath);
    if (directory && normalized != "/")
        normalized.push_back('/');
    return encodeUrlPath(normalized);
}

std::FILE *openFileForUpload(const std::string &path, std::uint64_t &fileSize,
                             std::string &err) {
    fileSize = 0;
    UniqueFile file(openLocalFile(path, "rb"));
    if (!file) {
        err = "Could not open local file for reading.";
        return nullptr;
    }
    if (!localFileSize(file.get(), fileSize)) {
        err = "Could not determine local file size.";
        return nullptr;
    }
    return file.release();
}

RemoteError errorFromCurl(CURLcode code, std::string message, long responseCode,
                          bool commitUncertain) {
    RemoteError error;
    error.message = std::move(message);
    error.native_code =
        responseCode > 0 ? responseCode : static_cast<std::int64_t>(code);
    switch (code) {
    case CURLE_OK:
        error.kind = RemoteErrorKind::None;
        break;
    case CURLE_ABORTED_BY_CALLBACK:
        error.kind = RemoteErrorKind::Canceled;
        break;
    case CURLE_OPERATION_TIMEDOUT:
        error.kind = RemoteErrorKind::Timeout;
        error.transient = true;
        break;
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_CONNECT:
    case CURLE_RECV_ERROR:
    case CURLE_SEND_ERROR:
    case CURLE_GOT_NOTHING:
    // A handshake that broke off, such as on a reset, not a certificate that
    // failed verification.
    case CURLE_SSL_CONNECT_ERROR:
        error.kind = RemoteErrorKind::Connection;
        error.transient = true;
        break;
    case CURLE_PARTIAL_FILE:
        error.kind = RemoteErrorKind::RemoteIo;
        error.transient = true;
        break;
    case CURLE_LOGIN_DENIED:
        error.kind = RemoteErrorKind::Authentication;
        break;
    case CURLE_REMOTE_ACCESS_DENIED:
        error.kind = RemoteErrorKind::PermissionDenied;
        break;
    case CURLE_REMOTE_FILE_NOT_FOUND:
        error.kind = RemoteErrorKind::NotFound;
        break;
    case CURLE_REMOTE_DISK_FULL:
        error.kind = RemoteErrorKind::InsufficientSpace;
        break;
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_CRL_BADFILE:
    case CURLE_SSL_ISSUER_ERROR:
    case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
    case CURLE_SSL_INVALIDCERTSTATUS:
#if LIBCURL_VERSION_NUM >= 0x074d00
    case CURLE_SSL_CLIENTCERT:
#endif
        error.kind = RemoteErrorKind::Certificate;
        break;
    case CURLE_WRITE_ERROR:
    case CURLE_READ_ERROR:
        error.kind = RemoteErrorKind::LocalIo;
        break;
    case CURLE_QUOTE_ERROR:
    case CURLE_WEIRD_SERVER_REPLY:
    case CURLE_FILESIZE_EXCEEDED:
        error.kind = RemoteErrorKind::Protocol;
        break;
    default:
        error.kind = RemoteErrorKind::RemoteIo;
        break;
    }
    error.commit_uncertain =
        commitUncertain && (error.kind == RemoteErrorKind::Connection ||
                            error.kind == RemoteErrorKind::Timeout ||
                            error.kind == RemoteErrorKind::RemoteIo);
    return error;
}

CURLcode performWithErrorDetail(CURL *curl, std::string &detail) {
    char buffer[CURL_ERROR_SIZE] = {};
    (void)curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, buffer);
    CURLcode code = curl_easy_perform(curl);
    // The handle outlives this buffer.
    (void)curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, nullptr);
    detail = buffer;
    // libcurl reports a proxy that refused the tunnel as a connection that
    // failed, or before 8.20, as on Ubuntu 22.04 and 24.04, as a receive
    // error; either would be retried as a network outage. A 407 asks for
    // other proxy credentials, which no retry brings.
    long proxyResponse = 0;
    if ((code == CURLE_COULDNT_CONNECT || code == CURLE_RECV_ERROR) &&
        curl_easy_getinfo(curl, CURLINFO_HTTP_CONNECTCODE, &proxyResponse) ==
            CURLE_OK &&
        proxyResponse == 407)
        code = CURLE_LOGIN_DENIED;
    return code;
}

std::string curlFailureText(CURLcode code, const std::string &detail) {
    std::string text = curl_easy_strerror(code);
    if (!detail.empty() && detail != text)
        text += ": " + detail;
    return text;
}

RemoteError errorFromHttpStatus(long statusCode, std::string message,
                                bool commitUncertain,
                                std::optional<std::uint32_t> retryAfter) {
    RemoteError error;
    error.message = std::move(message);
    error.native_code = statusCode;
    error.retry_after_seconds = retryAfter;
    error.commit_uncertain = commitUncertain && statusCode >= 500;
    if (statusCode == 401) {
        error.kind = RemoteErrorKind::Authentication;
    } else if (statusCode == 403) {
        error.kind = RemoteErrorKind::PermissionDenied;
    } else if (statusCode == 404 || statusCode == 410) {
        error.kind = RemoteErrorKind::NotFound;
    } else if (statusCode == 408 || statusCode == 504) {
        error.kind = RemoteErrorKind::Timeout;
        error.transient = true;
    } else if (statusCode == 409 || statusCode == 412 || statusCode == 423) {
        error.kind = RemoteErrorKind::Conflict;
    } else if (statusCode == 429) {
        error.kind = RemoteErrorKind::RateLimited;
        error.transient = true;
    } else if (statusCode == 507) {
        error.kind = RemoteErrorKind::InsufficientSpace;
        error.commit_uncertain = false;
    } else if (statusCode >= 500 && statusCode <= 599) {
        error.kind = RemoteErrorKind::RemoteIo;
        error.transient = true;
    } else {
        error.kind = RemoteErrorKind::Protocol;
    }
    return error;
}

ActiveDestinationLease::ActiveDestinationLease(std::string key)
    : key_(std::move(key)) {
    std::lock_guard<std::mutex> lock(activeDestinationMutex);
    acquired_ = activeDestinations.insert(key_).second;
}

ActiveDestinationLease::~ActiveDestinationLease() {
    if (!acquired_)
        return;
    std::lock_guard<std::mutex> lock(activeDestinationMutex);
    activeDestinations.erase(key_);
}

bool configureBaseCurlHandle(CURL *curl, const char *backendLabel,
                             bool acceptCompressedResponses,
                             std::optional<long> responseTimeoutSeconds,
                             std::string &err) {
    if (!curl) {
        err = "Could not create CURL handle.";
        return false;
    }
    if (curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                         static_cast<long>(kStallLimit.count())) != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " client timeouts.";
        return false;
    }
    // The FTP control connection stays silent during a long transfer, and a
    // NAT or load balancer drops it after a few idle minutes.
    if (curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 60L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 30L) != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " TCP keepalive.";
        return false;
    }
    if (responseTimeoutSeconds &&
        curl_easy_setopt(curl, CURLOPT_FTP_RESPONSE_TIMEOUT,
                         *responseTimeoutSeconds) != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " client timeouts.";
        return false;
    }
    if (acceptCompressedResponses &&
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "") != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " response encoding.";
        return false;
    }
    return true;
}

bool configureAllowedProtocol(CURL *curl, CurlUrlScheme scheme,
                              const char *backendLabel, std::string &err) {
    if (!curl) {
        err = "Could not create CURL handle.";
        return false;
    }

    CURLcode result = CURLE_UNKNOWN_OPTION;
#if LIBCURL_VERSION_NUM >= 0x075500
    result =
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, curlProtocolName(scheme));
#else
    // Ubuntu 22.04 ships curl 7.81, before CURLOPT_PROTOCOLS_STR. Keep the
    // legacy bitmask isolated to old headers so new builds avoid deprecated
    // APIs while retaining the same one-scheme policy.
    result =
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS, curlProtocolMask(scheme));
#endif
    if (result != CURLE_OK) {
        err = std::string("Could not restrict ") + backendLabel +
              " client protocol.";
        return false;
    }
    return true;
}

bool configureProxy(CURL *curl, const SessionOptions &opt,
                    const char *backendLabel, const char *backendKindLabel,
                    std::string &err) {
    if (opt.proxy_type == ProxyType::None) {
        // An empty explicit proxy disables libcurl's implicit ALL_PROXY,
        // http_proxy and ftp_proxy environment handling.
        if (curl_easy_setopt(curl, CURLOPT_PROXY, "") != CURLE_OK) {
            err = std::string("Could not disable environment proxy use for ") +
                  backendLabel + ".";
            return false;
        }
        return true;
    }

    if (opt.proxy_host.empty() || opt.proxy_port == 0) {
        err = std::string(backendLabel) + " proxy requires host and port.";
        return false;
    }
    if (!validateUrlHost(opt.proxy_host, "Proxy host", err))
        return false;
    const std::string proxy = normalizeHostAuthorityForUrl(opt.proxy_host) +
                              ":" + std::to_string(opt.proxy_port);
    if (curl_easy_setopt(curl, CURLOPT_PROXY, proxy.c_str()) != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " proxy endpoint.";
        return false;
    }
    // Without a list of its own, libcurl reads no_proxy and NO_PROXY and
    // connects directly to the hosts they name, even with the proxy above.
    // An empty list sends every host through the proxy, as SFTP does.
    if (curl_easy_setopt(curl, CURLOPT_NOPROXY, "") != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " proxy for every host.";
        return false;
    }

    const ProxyType normalizedProxyType = normalizeProxyType(opt.proxy_type);
    // Map app-level proxy enum to libcurl proxy transport.
    long proxyType = 0;
    switch (normalizedProxyType) {
    case ProxyType::Socks5:
        proxyType = CURLPROXY_SOCKS5_HOSTNAME;
        break;
    case ProxyType::HttpConnect:
        proxyType = CURLPROXY_HTTP;
        break;
    case ProxyType::None:
        err = std::string("Unsupported proxy type for ") + backendKindLabel +
              " backend.";
        return false;
    }
    if (curl_easy_setopt(curl, CURLOPT_PROXYTYPE, proxyType) != CURLE_OK) {
        err =
            std::string("Could not configure ") + backendLabel + " proxy type.";
        return false;
    }
    if (curl_easy_setopt(curl, CURLOPT_HTTPPROXYTUNNEL,
                         (normalizedProxyType == ProxyType::HttpConnect)
                             ? 1L
                             : 0L) != CURLE_OK) {
        err = std::string("Could not configure ") + backendLabel +
              " proxy tunnel mode.";
        return false;
    }

    if (opt.proxy_username && !opt.proxy_username->empty()) {
        if (curl_easy_setopt(curl, CURLOPT_PROXYUSERNAME,
                             opt.proxy_username->c_str()) != CURLE_OK) {
            err = std::string("Could not configure ") + backendLabel +
                  " proxy username.";
            return false;
        }
        // libcurl would send the password in Basic, in clear, to any HTTP
        // proxy. ANY asks the proxy first and picks the safest method it
        // offers among libcurl's: Digest, and Negotiate (Kerberos, or NTLM
        // within it) where libcurl has it, as the Windows builds do through
        // SSPI. libcurl leaves NTLM on its own out by default.
        if (normalizedProxyType == ProxyType::HttpConnect &&
            curl_easy_setopt(curl, CURLOPT_PROXYAUTH, CURLAUTH_ANY) !=
                CURLE_OK) {
            err = std::string("Could not configure ") + backendLabel +
                  " proxy authentication.";
            return false;
        }
    }
    if (opt.proxy_password && !opt.proxy_password->empty()) {
        if (curl_easy_setopt(curl, CURLOPT_PROXYPASSWORD,
                             opt.proxy_password->c_str()) != CURLE_OK) {
            err = std::string("Could not configure ") + backendLabel +
                  " proxy password.";
            return false;
        }
    }

    return true;
}

bool configureTlsPolicy(CURL *curl, bool verifyPeer,
                        const std::optional<std::string> &caCertPath,
                        const std::optional<std::string> &pinnedPublicKey,
                        const char *minimumVersionError,
                        const char *verificationError, const char *caPathError,
                        std::string &err) {
    if (!curl) {
        err = "Could not create CURL handle.";
        return false;
    }
    if (curl_easy_setopt(curl, CURLOPT_SSLVERSION,
                         static_cast<long>(CURL_SSLVERSION_TLSv1_2)) !=
        CURLE_OK) {
        err = minimumVersionError;
        return false;
    }
    const long verifyPeerValue = verifyPeer ? 1L : 0L;
    const long verifyHostValue = verifyPeer ? 2L : 0L;
    if (curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, verifyPeerValue) !=
            CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, verifyHostValue) !=
            CURLE_OK) {
        err = verificationError;
        return false;
    }
    const bool chosenCa = caCertPath && !caCertPath->empty();
    if (chosenCa && curl_easy_setopt(curl, CURLOPT_CAINFO,
                                     caCertPath->c_str()) != CURLE_OK) {
        err = caPathError;
        return false;
    }
#ifdef __linux__
    // libcurl's default CA file is fixed when libcurl is built. The AppImage
    // bundles Rocky Linux's, whose path Debian and Ubuntu do not have, so name
    // the bundle of the system it runs on.
    if (verifyPeer && !chosenCa) {
        static const std::string systemBundle = firstExistingFile({
            "/etc/ssl/certs/ca-certificates.crt",                // Debian
            "/etc/pki/tls/certs/ca-bundle.crt",                  // Fedora
            "/etc/ssl/ca-bundle.pem",                            // openSUSE
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // RHEL
            "/etc/ssl/cert.pem",                                 // Alpine
        });
        if (!systemBundle.empty() &&
            curl_easy_setopt(curl, CURLOPT_CAINFO, systemBundle.c_str()) !=
                CURLE_OK) {
            err = caPathError;
            return false;
        }
    }
#endif
#ifdef _WIN32
    // OpenSSL has no trust store of its own on Windows, so Windows itself
    // checks the server, as it does for its own connections. A chosen CA file
    // stays the only one trusted.
    const curl_ssl_ctx_callback windowsTrust =
        verifyPeer && !chosenCa ? &useWindowsServerTrust : nullptr;
    if (curl_easy_setopt(curl, CURLOPT_SSL_CTX_FUNCTION, windowsTrust) !=
        CURLE_OK) {
        err = verificationError;
        return false;
    }
#endif
    if (pinnedPublicKey && !pinnedPublicKey->empty()) {
        if (curl_easy_setopt(curl, CURLOPT_PINNEDPUBLICKEY,
                             pinnedPublicKey->c_str()) != CURLE_OK) {
            err = "This libcurl build cannot pin the server's TLS public key.";
            return false;
        }
    }
    return true;
}

std::string firstExistingFile(std::initializer_list<std::string_view> paths) {
    for (const std::string_view path : paths) {
        std::error_code error;
        if (std::filesystem::is_regular_file(std::filesystem::path(path),
                                             error))
            return std::string(path);
    }
    return {};
}

bool publicKeyPinFromPem(std::string_view pem, std::string &pin) {
    pin.clear();
    if (pem.empty() ||
        pem.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return false;
    std::unique_ptr<BIO, decltype(&BIO_free)> bio(
        BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), &BIO_free);
    if (!bio)
        return false;
    std::unique_ptr<X509, decltype(&X509_free)> certificate(
        PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), &X509_free);
    if (!certificate)
        return false;
    unsigned char *der = nullptr;
    const int derLength =
        i2d_X509_PUBKEY(X509_get_X509_PUBKEY(certificate.get()), &der);
    if (derLength <= 0)
        return false;
    const auto freeDer = [](unsigned char *bytes) { OPENSSL_free(bytes); };
    std::unique_ptr<unsigned char, decltype(freeDer)> ownedDer(der, freeDer);
    unsigned char digest[EVP_MAX_MD_SIZE] = {};
    unsigned int digestLength = 0;
    if (EVP_Digest(der, static_cast<std::size_t>(derLength), digest,
                   &digestLength, EVP_sha256(), nullptr) != 1)
        return false;
    unsigned char encoded[4 * ((EVP_MAX_MD_SIZE + 2) / 3) + 1] = {};
    const int encodedLength =
        EVP_EncodeBlock(encoded, digest, static_cast<int>(digestLength));
    if (encodedLength <= 0)
        return false;
    pin = "sha256//" + std::string(reinterpret_cast<const char *>(encoded),
                                   static_cast<std::size_t>(encodedLength));
    return true;
}

namespace {

bool hasServerCertificate(CURL *curl) {
    struct curl_certinfo *info = nullptr;
    return curl_easy_getinfo(curl, CURLINFO_CERTINFO, &info) == CURLE_OK &&
           info && info->num_of_certs > 0;
}

// FTP logs in while it connects. The first reply after the handshake stops
// the probe, so the server sees USER but never PASS.
size_t stopAfterServerCertificate(char *, size_t size, size_t nmemb,
                                  void *userdata) {
    if (hasServerCertificate(static_cast<CURL *>(userdata)))
        return 0;
    return size * nmemb;
}

} // namespace

bool readServerPublicKeyPin(CURL *curl, const std::string &url,
                            const std::stop_token &stop, std::string &pin,
                            std::string &err) {
    pin.clear();
    TransferProgressContext cancelContext;
    cancelContext.shouldCancel = [&stop] { return stop.stop_requested(); };
    if (curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_CERTINFO, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 1L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
                         stopAfterServerCertificate) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, curl) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                         transferProgressCallback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelContext) !=
            CURLE_OK) {
        err = "Could not configure the TLS public key check.";
        return false;
    }
    std::string detail;
    const CURLcode code = performWithErrorDetail(curl, detail);
    if (stop.stop_requested()) {
        err = "Connection canceled by user";
        return false;
    }
    struct curl_certinfo *info = nullptr;
    if (curl_easy_getinfo(curl, CURLINFO_CERTINFO, &info) != CURLE_OK ||
        !info || info->num_of_certs <= 0) {
        err = code == CURLE_OK
                  ? std::string("The server did not present a certificate.")
                  : curlFailureText(code, detail);
        return false;
    }
    // The server's own certificate comes first in the chain.
    constexpr std::string_view kCertificateField = "Cert:";
    for (const curl_slist *field = info->certinfo[0]; field;
         field = field->next) {
        const std::string_view text = field->data ? field->data : "";
        if (text.starts_with(kCertificateField) &&
            publicKeyPinFromPem(text.substr(kCertificateField.size()), pin))
            return true;
    }
    err = "Could not read the public key of the server certificate.";
    return false;
}

size_t appendStringCallback(char *ptr, size_t size, size_t nmemb,
                            void *userdata) {
    auto *sink = static_cast<BoundedStringSink *>(userdata);
    if (!sink || !sink->output || !ptr)
        return 0;
    if (size != 0 && nmemb > std::numeric_limits<size_t>::max() / size) {
        sink->limitExceeded = true;
        return 0;
    }
    const size_t total = size * nmemb;
    if (sink->output->size() > sink->maxBytes ||
        total > sink->maxBytes - sink->output->size()) {
        sink->limitExceeded = true;
        return 0;
    }
    try {
        sink->output->append(ptr, total);
    } catch (...) {
        sink->allocationFailed = true;
        return 0;
    }
    return total;
}

bool refusedResponse(const BoundedStringSink &sink, const std::string &response,
                     CURLcode &code, std::string &err) {
    if (sink.limitExceeded) {
        code = CURLE_FILESIZE_EXCEEDED;
        err = response + " exceeded the " +
              std::to_string(sink.maxBytes / (1024 * 1024)) +
              " MiB safety limit.";
        return true;
    }
    if (sink.allocationFailed) {
        code = CURLE_WRITE_ERROR;
        err = response + " could not be stored in memory.";
        return true;
    }
    return false;
}

size_t writeFileCallback(char *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *context = static_cast<TransferProgressContext *>(userdata);
    if (!context || !context->downloadFile)
        return 0;
    const size_t total = size * nmemb;
    const size_t written = std::fwrite(ptr, 1, total, context->downloadFile);
    if (written != total)
        context->writeError = errno;
    return written;
}

int seekFileCallback(void *userdata, curl_off_t offset, int origin) {
    if (!userdata)
        return CURL_SEEKFUNC_FAIL;
    auto *file = static_cast<std::FILE *>(userdata);
#ifdef _WIN32
    const auto nativeOffset = static_cast<__int64>(offset);
    if (static_cast<curl_off_t>(nativeOffset) != offset ||
        _fseeki64(file, nativeOffset, origin) != 0) {
        return CURL_SEEKFUNC_FAIL;
    }
#else
    const auto nativeOffset = static_cast<off_t>(offset);
    if (static_cast<curl_off_t>(nativeOffset) != offset ||
        fseeko(file, nativeOffset, origin) != 0) {
        return CURL_SEEKFUNC_FAIL;
    }
#endif
    return CURL_SEEKFUNC_OK;
}

bool configureFileDownload(CURL *curl, std::FILE *file,
                           TransferProgressContext &progressContext,
                           std::string &err) {
    progressContext.downloadFile = file;
    progressContext.writeError = 0;
    const bool configured =
        curl && file &&
        (curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeFileCallback) ==
         CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_WRITEDATA, &progressContext) ==
         CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                          transferProgressCallback) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progressContext) ==
         CURLE_OK);
    if (!configured)
        err = "Could not configure CURL download transfer.";
    return configured;
}

bool configureFileUpload(CURL *curl, std::FILE *file, curl_off_t fileSize,
                         TransferProgressContext &progressContext,
                         std::string &err) {
    const bool configured =
        curl && file &&
        (curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_READFUNCTION, readFileCallback) ==
         CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_READDATA, file) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_SEEKFUNCTION, seekFileCallback) ==
         CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_SEEKDATA, file) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, fileSize) ==
         CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                          transferProgressCallback) == CURLE_OK) &&
        (curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progressContext) ==
         CURLE_OK);
    if (!configured)
        err = "Could not configure CURL upload transfer.";
    return configured;
}

bool detectTransferCancellation(const TransferProgressContext &progressContext,
                                std::string &err) {
    if (progressContext.shouldCancel && progressContext.shouldCancel()) {
        err = "Canceled by user";
        return true;
    }
    if (progressContext.interrupted && progressContext.interrupted->load()) {
        err = "Interrupted";
        return true;
    }
    return false;
}

CurlTransferResult
performCurlTransfer(CURL *curl, TransferProgressContext &progressContext,
                    std::string_view operationLabel,
                    const CurlTransferConfigurator &configure,
                    std::string &err) {
    CurlTransferResult result;
    if (!curl) {
        result.failure = CurlTransferFailure::Configuration;
        err = "Could not create CURL handle.";
        return result;
    }

    curl_easy_reset(curl);
    if (!configure || !configure(curl, err)) {
        result.failure = CurlTransferFailure::Configuration;
        if (err.empty())
            err = std::string("Could not configure ") +
                  std::string(operationLabel) + ".";
        return result;
    }

    if (detectTransferCancellation(progressContext, err)) {
        result.failure = CurlTransferFailure::Canceled;
        result.curlCode = CURLE_ABORTED_BY_CALLBACK;
        return result;
    }

    std::string detail;
    result.curlCode = performWithErrorDetail(curl, detail);
    (void)curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.responseCode);
    if (detectTransferCancellation(progressContext, err)) {
        result.failure = CurlTransferFailure::Canceled;
        result.curlCode = CURLE_ABORTED_BY_CALLBACK;
        return result;
    }
    if (progressContext.timedOut) {
        result.curlCode = CURLE_OPERATION_TIMEDOUT;
        detail.clear();
    }
    if (result.curlCode != CURLE_OK) {
        result.failure = CurlTransferFailure::Transport;
        err = std::string(operationLabel) +
              " failed: " + curlFailureText(result.curlCode, detail);
    }
    return result;
}

RemoteError
transferFailureError(const CurlTransferResult &result, std::string message,
                     const CurlTransportErrorMapper &transportErrorMapper) {
    if (result.failure == CurlTransferFailure::Canceled) {
        RemoteError error;
        error.kind = RemoteErrorKind::Canceled;
        error.message = std::move(message);
        error.native_code =
            static_cast<std::int64_t>(CURLE_ABORTED_BY_CALLBACK);
        return error;
    }
    if (result.failure == CurlTransferFailure::Configuration) {
        RemoteError error;
        error.kind = RemoteErrorKind::InvalidRequest;
        error.message = std::move(message);
        return error;
    }
    if (transportErrorMapper) {
        return transportErrorMapper(result.curlCode, result.responseCode,
                                    message);
    }
    return errorFromCurl(result.curlCode, std::move(message),
                         result.responseCode);
}

bool downloadToLocalFile(CURL *curl, const std::string &destination,
                         LocalFileDurability durability,
                         std::function<void(std::size_t, std::size_t)> progress,
                         std::function<bool()> shouldCancel,
                         const std::atomic<bool> *interrupted,
                         std::string_view operationLabel,
                         const CurlDownloadConfigurator &configure,
                         const CurlTransportErrorMapper &transportErrorMapper,
                         const CurlResponseErrorMapper &responseErrorMapper,
                         RemoteError &failure, std::string &err) {
    const std::string partial = partialPathFor(destination);
    ActiveDestinationLease destinationLease(localDestinationKey(destination));
    ActiveDestinationLease partialLease(localDestinationKey(partial));
    if (!destinationLease.acquired() || !partialLease.acquired()) {
        err = "Another transfer is already using this local destination.";
        failure = makeRemoteError(RemoteErrorKind::Conflict, err);
        return false;
    }

    std::string openError;
    std::FILE *localFile = localfiles::openRegularFileForWrite(
        partial, localfiles::WriteMode::Truncate, openError);
    if (!localFile) {
        const int openCode = errno;
        err = openError.empty()
                  ? "Could not open local partial file for writing."
                  : std::move(openError);
        failure = makeRemoteError(RemoteErrorKind::LocalIo, err, openCode);
        return false;
    }
    UniqueFile localFileOwner(localFile);

    TransferProgressContext progressContext{
        std::move(progress), std::move(shouldCancel), interrupted, false};
    const CurlTransferResult result = performCurlTransfer(
        curl, progressContext, operationLabel,
        [&](CURL *handle, std::string &configurationError) {
            return configure && configure(handle, localFile, progressContext,
                                          configurationError);
        },
        err);
    if (!result.succeeded()) {
        localFileOwner.reset();
        failure = transferFailureError(result, err, transportErrorMapper);
        if (result.curlCode == CURLE_WRITE_ERROR &&
            progressContext.writeError != 0) {
            failure.kind = progressContext.writeError == ENOSPC
                               ? RemoteErrorKind::InsufficientSpace
                               : RemoteErrorKind::LocalIo;
            failure.native_code = progressContext.writeError;
        }
        return false;
    }
    if (responseErrorMapper) {
        if (auto responseError =
                responseErrorMapper(result.responseCode, err)) {
            localFileOwner.reset();
            failure = std::move(*responseError);
            return false;
        }
    }
    if (!localfiles::flushAndSync(localFile, err, durability)) {
        const int flushCode = errno;
        localFileOwner.reset();
        failure = makeRemoteError(RemoteErrorKind::LocalIo, err, flushCode);
        return false;
    }
    if (localFileOwner.close() != 0) {
        const int closeCode = errno;
        err = "Could not close local partial file after download.";
        failure = makeRemoteError(RemoteErrorKind::LocalIo, err, closeCode);
        return false;
    }
    if (detectTransferCancellation(progressContext, err)) {
        failure = makeRemoteError(
            RemoteErrorKind::Canceled, err,
            static_cast<std::int64_t>(CURLE_ABORTED_BY_CALLBACK));
        return false;
    }
    localfiles::applyDownloadPermissions(partial, destination, std::nullopt);
    if (!localfiles::atomicReplace(partial, destination, err, durability)) {
        failure = makeRemoteError(RemoteErrorKind::LocalIo, err, errno);
        return false;
    }
    return true;
}

bool uploadFromLocalFile(CURL *curl, const std::string &source,
                         std::function<void(std::size_t, std::size_t)> progress,
                         std::function<bool()> shouldCancel,
                         const std::atomic<bool> *interrupted,
                         std::string_view operationLabel,
                         const CurlUploadConfigurator &configure,
                         const CurlTransportErrorMapper &transportErrorMapper,
                         const CurlResponseErrorMapper &responseErrorMapper,
                         RemoteError &failure, std::string &err) {
    std::uint64_t total = 0;
    std::FILE *localFile = openFileForUpload(source, total, err);
    if (!localFile) {
        failure = makeRemoteError(RemoteErrorKind::LocalIo, err, errno);
        return false;
    }
    UniqueFile localFileOwner(localFile);

    TransferProgressContext progressContext{
        std::move(progress), std::move(shouldCancel), interrupted, true};
    const CurlTransferResult result = performCurlTransfer(
        curl, progressContext, operationLabel,
        [&](CURL *handle, std::string &configurationError) {
            return configure &&
                   configure(handle, localFile, static_cast<curl_off_t>(total),
                             progressContext, configurationError);
        },
        err);
    localFileOwner.reset();
    if (!result.succeeded()) {
        failure = transferFailureError(result, err, transportErrorMapper);
        return false;
    }
    if (responseErrorMapper) {
        if (auto responseError =
                responseErrorMapper(result.responseCode, err)) {
            failure = std::move(*responseError);
            return false;
        }
    }
    if (detectTransferCancellation(progressContext, err)) {
        failure = makeRemoteError(
            RemoteErrorKind::Canceled, err,
            static_cast<std::int64_t>(CURLE_ABORTED_BY_CALLBACK));
        return false;
    }
    return true;
}

int transferProgressCallback(void *userdata, curl_off_t dltotal,
                             curl_off_t dlnow, curl_off_t ultotal,
                             curl_off_t ulnow) {
    auto *ctx = static_cast<TransferProgressContext *>(userdata);
    if (!ctx)
        return 0;

    // An exception from the UI's callbacks must not cross libcurl's C frames,
    // so it stops the transfer.
    try {
        const bool preferUpload = ctx->preferUploadCounters;
        // Some protocols only report one side reliably; pick preferred counters
        // and fallback to the opposite side when needed.
        const curl_off_t totalRaw = preferUpload
                                        ? ((ultotal > 0) ? ultotal : dltotal)
                                        : ((dltotal > 0) ? dltotal : ultotal);
        const curl_off_t doneRaw = preferUpload ? ((ulnow > 0) ? ulnow : dlnow)
                                                : ((dlnow > 0) ? dlnow : ulnow);
        if (totalRaw > 0 && doneRaw >= totalRaw)
            ctx->payloadComplete = true;

        if (ctx->interrupted && ctx->interrupted->load())
            return 1;
        if (!ctx->payloadComplete && ctx->shouldCancel && ctx->shouldCancel())
            return 1;
        if (ctx->replyLimit.count() > 0) {
            const auto now = std::chrono::steady_clock::now();
            if (doneRaw != ctx->lastDone) {
                ctx->lastDone = doneRaw;
                ctx->lastAdvance = now;
            } else if (now - ctx->lastAdvance >=
                       (ctx->payloadComplete ? ctx->replyLimit : kStallLimit)) {
                ctx->timedOut = true;
                return 1;
            }
        }
        if (!ctx->progressCb)
            return 0;

        const std::size_t total =
            totalRaw > 0 ? static_cast<std::size_t>(totalRaw) : 0u;
        const std::size_t done =
            doneRaw > 0 ? static_cast<std::size_t>(doneRaw) : 0u;
        const auto callStart = std::chrono::steady_clock::now();
        ctx->progressCb(done, total);
        // The speed limit waits inside that call, while nothing can advance.
        ctx->lastAdvance += std::chrono::steady_clock::now() - callStart;
        // A progress callback can itself publish the state that makes
        // shouldCancel() true. Abort incomplete payloads immediately; completed
        // payloads finish their response so callers can retain the remote/local
        // partial while still refusing the final publish step.
        if (ctx->interrupted && ctx->interrupted->load())
            return 1;
        if (!ctx->payloadComplete && ctx->shouldCancel && ctx->shouldCancel())
            return 1;
        return 0;
    } catch (...) {
        return 1;
    }
}

} // namespace openscp::curlcommon
