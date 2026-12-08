// Supported protocols, storage conversion, and operation capabilities.
#pragma once

#include "RemotePath.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#ifndef OPENSCP_HAS_CURL_FTP
#define OPENSCP_HAS_CURL_FTP 1
#endif

#ifndef OPENSCP_HAS_CURL_WEBDAV
#define OPENSCP_HAS_CURL_WEBDAV 0
#endif

namespace openscp {

enum class KnownHostsPolicy { Strict, AcceptNew, Off };
enum class TransferIntegrityPolicy { Off, Optional, Required };
enum class LocalFileDurability { Buffered, File, FileAndDirectory };
enum class ProxyType { None, Socks5, HttpConnect };
enum class Protocol { Sftp, Scp, Ftp, Ftps, WebDav };
enum class WebDavScheme { Https, Http };
enum class FtpsMode { Auto, ExplicitTls, ImplicitTls };
enum class ScpTransferMode { Auto, ScpOnly };

struct ProtocolCapabilities {
    bool implemented = false;
    bool can_list = false;
    bool can_upload = false;
    bool can_download = false;
    bool can_stat = false;
    bool can_mkdir = false;
    bool can_delete = false;
    bool can_rename = false;
    bool can_resume_download = false;
    bool can_resume_upload = false;
    bool can_read_metadata = false;
    bool can_set_permissions = false;
    bool can_set_ownership = false;
    bool can_set_timestamps = false;
    bool can_checksum = false;

    // Transport capabilities that are not represented by a filesystem action.
    bool supports_proxy = false;
    bool supports_jump_host = false;
    bool supports_known_hosts = false;
    bool supports_transfer_integrity = false;
};

inline constexpr bool isValidKnownHostsPolicy(KnownHostsPolicy policy) {
    return policy == KnownHostsPolicy::Strict ||
           policy == KnownHostsPolicy::AcceptNew ||
           policy == KnownHostsPolicy::Off;
}

// Invalid persisted values must never weaken host-key verification.
inline constexpr KnownHostsPolicy
normalizeKnownHostsPolicy(KnownHostsPolicy policy) {
    return isValidKnownHostsPolicy(policy) ? policy : KnownHostsPolicy::Strict;
}

inline KnownHostsPolicy knownHostsPolicyFromStorageValue(int raw) {
    return normalizeKnownHostsPolicy(static_cast<KnownHostsPolicy>(raw));
}

inline constexpr bool
isValidTransferIntegrityPolicy(TransferIntegrityPolicy policy) {
    return policy == TransferIntegrityPolicy::Off ||
           policy == TransferIntegrityPolicy::Optional ||
           policy == TransferIntegrityPolicy::Required;
}

inline constexpr TransferIntegrityPolicy
normalizeTransferIntegrityPolicy(TransferIntegrityPolicy policy) {
    return isValidTransferIntegrityPolicy(policy)
               ? policy
               : TransferIntegrityPolicy::Optional;
}

inline TransferIntegrityPolicy
transferIntegrityPolicyFromStorageValue(int raw) {
    return normalizeTransferIntegrityPolicy(
        static_cast<TransferIntegrityPolicy>(raw));
}

inline constexpr bool isValidLocalFileDurability(LocalFileDurability policy) {
    return policy == LocalFileDurability::Buffered ||
           policy == LocalFileDurability::File ||
           policy == LocalFileDurability::FileAndDirectory;
}

// Corrupt persisted values must preserve the strongest durability guarantee.
inline constexpr LocalFileDurability
normalizeLocalFileDurability(LocalFileDurability policy) {
    return isValidLocalFileDurability(policy)
               ? policy
               : LocalFileDurability::FileAndDirectory;
}

inline LocalFileDurability localFileDurabilityFromStorageValue(int raw) {
    return normalizeLocalFileDurability(static_cast<LocalFileDurability>(raw));
}

inline constexpr bool isValidProxyType(ProxyType type) {
    return type == ProxyType::None || type == ProxyType::Socks5 ||
           type == ProxyType::HttpConnect;
}

inline constexpr ProxyType normalizeProxyType(ProxyType type) {
    return isValidProxyType(type) ? type : ProxyType::None;
}

inline constexpr bool isValidWebDavScheme(WebDavScheme scheme) {
    return scheme == WebDavScheme::Https || scheme == WebDavScheme::Http;
}

inline constexpr WebDavScheme normalizeWebDavScheme(WebDavScheme scheme) {
    return isValidWebDavScheme(scheme) ? scheme : WebDavScheme::Https;
}

inline constexpr bool isValidFtpsMode(FtpsMode mode) {
    return mode == FtpsMode::Auto || mode == FtpsMode::ExplicitTls ||
           mode == FtpsMode::ImplicitTls;
}

inline constexpr FtpsMode normalizeFtpsMode(FtpsMode mode) {
    return isValidFtpsMode(mode) ? mode : FtpsMode::Auto;
}

inline constexpr std::uint16_t defaultPortForProxyType(ProxyType type) {
    switch (type) {
    case ProxyType::Socks5:
        return 1080;
    case ProxyType::HttpConnect:
        return 8080;
    case ProxyType::None:
        return 0;
    }
    return 0;
}

inline constexpr std::uint16_t defaultPortForWebDavScheme(WebDavScheme scheme) {
    return normalizeWebDavScheme(scheme) == WebDavScheme::Http ? 80 : 443;
}

inline constexpr const char *webDavSchemeStorageName(WebDavScheme scheme) {
    return normalizeWebDavScheme(scheme) == WebDavScheme::Http ? "http"
                                                               : "https";
}

inline WebDavScheme webDavSchemeFromStorageName(const std::string &raw) {
    std::string normalized = raw;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return normalized == "http" ? WebDavScheme::Http : WebDavScheme::Https;
}

inline constexpr const char *ftpsModeStorageName(FtpsMode mode) {
    switch (normalizeFtpsMode(mode)) {
    case FtpsMode::ExplicitTls:
        return "explicit";
    case FtpsMode::ImplicitTls:
        return "implicit";
    case FtpsMode::Auto:
        return "auto";
    }
    return "auto";
}

inline FtpsMode ftpsModeFromStorageName(const std::string &raw) {
    std::string normalized = raw;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    if (normalized == "explicit" || normalized == "explicit-tls")
        return FtpsMode::ExplicitTls;
    if (normalized == "implicit" || normalized == "implicit-tls")
        return FtpsMode::ImplicitTls;
    return FtpsMode::Auto;
}

// The base path of a WebDAV site, kept as the server names it: each request
// encodes the path again.
inline std::string normalizeWebDavBasePath(std::string raw) {
    return normalizeRemotePath(raw);
}

namespace detail {
inline int hexDigitValue(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Whether text[i] is a '%' followed by two hexadecimal digits.
inline bool startsPercentEscape(const std::string &text, std::size_t i) {
    return text[i] == '%' && i + 2 < text.size() &&
           hexDigitValue(text[i + 1]) >= 0 && hexDigitValue(text[i + 2]) >= 0;
}
} // namespace detail

// A base path as typed or saved. Copied from a URL, it can hold %XX escapes,
// such as %40 for '@', which are decoded here, once: decoding a path again
// would change a folder whose own name holds one. A '%' that starts no escape
// stays as it is.
inline std::string webDavBasePathFromText(const std::string &text) {
    std::string decoded;
    decoded.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (detail::startsPercentEscape(text, i)) {
            decoded.push_back(
                static_cast<char>(detail::hexDigitValue(text[i + 1]) * 16 +
                                  detail::hexDigitValue(text[i + 2])));
            i += 2;
        } else {
            decoded.push_back(text[i]);
        }
    }
    return normalizeWebDavBasePath(decoded);
}

// The text that webDavBasePathFromText() reads back as `path`: a '%' that
// would start an escape is written as %25.
inline std::string webDavBasePathToText(const std::string &path) {
    std::string text;
    text.reserve(path.size());
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (detail::startsPercentEscape(path, i))
            text += "%25";
        else
            text.push_back(path[i]);
    }
    return text;
}

inline constexpr std::uint16_t defaultPortForProtocol(Protocol protocol) {
    switch (protocol) {
    case Protocol::Sftp:
    case Protocol::Scp:
        return 22;
    case Protocol::Ftp:
        return 21;
    case Protocol::Ftps:
        return 990;
    case Protocol::WebDav:
        return 443;
    }
    return 22;
}

inline constexpr const char *protocolStorageName(Protocol protocol) {
    switch (protocol) {
    case Protocol::Sftp:
        return "sftp";
    case Protocol::Scp:
        return "scp";
    case Protocol::Ftp:
        return "ftp";
    case Protocol::Ftps:
        return "ftps";
    case Protocol::WebDav:
        return "webdav";
    }
    return "sftp";
}

inline constexpr const char *protocolDisplayName(Protocol protocol) {
    switch (protocol) {
    case Protocol::Sftp:
        return "SFTP";
    case Protocol::Scp:
        return "SCP";
    case Protocol::Ftp:
        return "FTP";
    case Protocol::Ftps:
        return "FTPS";
    case Protocol::WebDav:
        return "WebDAV";
    }
    return "SFTP";
}

inline Protocol protocolFromStorageName(const std::string &raw) {
    std::string normalized = raw;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    if (normalized == "scp")
        return Protocol::Scp;
    if (normalized == "ftp")
        return Protocol::Ftp;
    if (normalized == "ftps")
        return Protocol::Ftps;
    if (normalized == "webdav")
        return Protocol::WebDav;
    return Protocol::Sftp;
}

inline constexpr const char *scpTransferModeStorageName(ScpTransferMode mode) {
    return mode == ScpTransferMode::ScpOnly ? "scp-only" : "auto";
}

inline ScpTransferMode scpTransferModeFromStorageName(const std::string &raw) {
    std::string normalized = raw;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return normalized == "scp-only" ? ScpTransferMode::ScpOnly
                                    : ScpTransferMode::Auto;
}

inline constexpr std::string_view kPartialSuffix = ".part";

// What an unfinished upload adds to the name of its destination, until it is
// renamed into place. Classic SCP writes the destination itself, so it has
// none, and Nextcloud refuses names that end in ".part".
inline constexpr std::string_view uploadPartialSuffix(Protocol protocol,
                                                      ScpTransferMode scpMode) {
    if (protocol == Protocol::Scp && scpMode == ScpTransferMode::ScpOnly)
        return {};
    return protocol == Protocol::WebDav ? ".openscp-part" : kPartialSuffix;
}

// The file an unfinished transfer writes, "<destination><suffix>". Most file
// systems and servers limit a name to 255 bytes, and Windows to 255 UTF-16
// units, so a name with no room for the suffix keeps its first bytes and adds
// a hash of the whole name, which keeps it apart from other long names and
// makes it the same each time, for a resume to find.
inline std::string partialPathFor(const std::string &destination,
                                  std::string_view suffix = kPartialSuffix) {
    constexpr std::size_t kMaximumNameBytes = 255;
#ifdef _WIN32
    const std::size_t separator = destination.find_last_of("/\\");
#else
    const std::size_t separator = destination.rfind('/');
#endif
    const std::size_t nameStart =
        separator == std::string::npos ? 0 : separator + 1;
    if (destination.size() - nameStart + suffix.size() <= kMaximumNameBytes)
        return destination + std::string(suffix);

    std::uint64_t hash = 14695981039346656037ull; // 64-bit FNV-1a
    for (std::size_t index = nameStart; index < destination.size(); ++index) {
        hash ^= static_cast<unsigned char>(destination[index]);
        hash *= 1099511628211ull;
    }
    std::string hashText(16, '0');
    for (std::size_t digit = 16; digit-- > 0; hash >>= 4)
        hashText[digit] = "0123456789abcdef"[hash & 0xfu];
    // Bytes are counted, which never exceed UTF-16 units, and the cut falls
    // between UTF-8 characters.
    std::size_t kept = kMaximumNameBytes - 1 - hashText.size() - suffix.size();
    while (kept > 0 &&
           (static_cast<unsigned char>(destination[nameStart + kept]) &
            0xc0u) == 0x80u)
        --kept;
    return destination.substr(0, nameStart + kept) + '~' + hashText +
           std::string(suffix);
}

inline ProtocolCapabilities capabilitiesForProtocol(Protocol protocol) {
    ProtocolCapabilities capabilities;
    bool managedFilesSupported = protocol == Protocol::Sftp;
#if OPENSCP_HAS_CURL_FTP
    managedFilesSupported = managedFilesSupported ||
                            protocol == Protocol::Ftp ||
                            protocol == Protocol::Ftps;
#endif
#if OPENSCP_HAS_CURL_WEBDAV
    managedFilesSupported =
        managedFilesSupported || protocol == Protocol::WebDav;
#endif
    const auto enableManagedFiles = [&capabilities] {
        capabilities.implemented = true;
        capabilities.can_list = true;
        capabilities.can_upload = true;
        capabilities.can_download = true;
        capabilities.can_stat = true;
        capabilities.can_mkdir = true;
        capabilities.can_delete = true;
        capabilities.can_rename = true;
        capabilities.can_read_metadata = true;
        capabilities.supports_proxy = true;
    };

    switch (protocol) {
    case Protocol::Sftp:
        capabilities.can_resume_download = true;
        capabilities.can_resume_upload = true;
        capabilities.can_set_permissions = true;
        capabilities.can_set_ownership = true;
        capabilities.can_set_timestamps = true;
        capabilities.can_checksum = true;
        capabilities.supports_jump_host = true;
        capabilities.supports_known_hosts = true;
        capabilities.supports_transfer_integrity = true;
        break;
    case Protocol::Scp:
        capabilities.implemented = true;
        capabilities.can_upload = true;
        capabilities.can_download = true;
        capabilities.supports_proxy = true;
        capabilities.supports_jump_host = true;
        capabilities.supports_known_hosts = true;
        break;
    case Protocol::Ftp:
    case Protocol::Ftps:
    case Protocol::WebDav:
        break;
    }
    if (managedFilesSupported)
        enableManagedFiles();
    return capabilities;
}

} // namespace openscp
