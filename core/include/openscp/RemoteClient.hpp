// Abstract, protocol-neutral interface for remote operations.
#pragma once

#include "Protocol.hpp"
#include "RemoteError.hpp"
#include "RemoteFileInfo.hpp"
#include "SessionOptions.hpp"

#include <cerrno>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace openscp {

class RemoteClient {
    public:
    virtual ~RemoteClient() = default;

    virtual Protocol protocol() const { return Protocol::Sftp; }
    virtual ProtocolCapabilities capabilities() const {
        return capabilitiesForProtocol(protocol());
    }

    RemoteError lastOperationError() const {
        std::lock_guard<std::mutex> lk(lastErrorMutex_);
        return lastError_;
    }

    // The remote file's modification time, in seconds, as the last get()
    // learned it while downloading. Empty when that get() failed or the
    // backend does not track it, so a caller that needs it asks stat().
    std::optional<std::uint64_t> lastDownloadModifiedTime() const {
        std::lock_guard<std::mutex> lk(lastErrorMutex_);
        return lastDownloadModifiedTime_;
    }

    virtual bool connect(const SessionOptions &opt, std::string &err) = 0;
    virtual void disconnect() = 0;
    // Aborts the operation in progress, and those that follow until
    // clearInterrupt(); may be called from another thread. A backend that has
    // to drop the connection to do so reports it through isConnected().
    virtual void interrupt() {}
    // Lets operations run again after interrupt(). Whoever starts work on the
    // client calls it first, so an interrupt that arrives just before or
    // between that work's operations still stops it.
    virtual void clearInterrupt() {}
    virtual bool isConnected() const = 0;

    virtual bool list(const std::string &remote_path,
                      std::vector<FileInfo> &out, std::string &err) = 0;

    virtual bool
    get(const std::string &remote, const std::string &local, std::string &err,
        std::function<void(std::size_t /*done*/, std::size_t /*total*/)>
            progress = {},
        std::function<bool()> shouldCancel = {}, bool resume = false) = 0;

    virtual bool
    put(const std::string &local, const std::string &remote, std::string &err,
        std::function<void(std::size_t /*done*/, std::size_t /*total*/)>
            progress = {},
        std::function<bool()> shouldCancel = {}, bool resume = false) = 0;

    virtual bool exists(const std::string &remote_path, bool &isDir,
                        std::string &err) = 0;

    virtual bool stat(const std::string &remote_path, FileInfo &info,
                      std::string &err) = 0;

    virtual bool chmod(const std::string &remote_path, std::uint32_t mode,
                       std::string &err) = 0;

    virtual bool mkdir(const std::string &remote_dir, std::string &err,
                       unsigned int mode = 0755) = 0;

    virtual bool removeFile(const std::string &remote_path,
                            std::string &err) = 0;

    virtual bool removeDir(const std::string &remote_dir, std::string &err) = 0;

    // Whether a path is a link, for servers that list a link as the folder
    // behind it. Returns false with an empty err when it is not, or when the
    // server does not tell, as WebDAV never does.
    virtual bool isLink(const std::string &remote_path, std::string &err) {
        (void)remote_path;
        err.clear();
        return false;
    }

    // Deletes a link and never what it leads to, for servers that list a link
    // as the folder behind it. An empty folder may go too. Returns false with
    // an empty err for anything else, and by default, as WebDAV cannot tell.
    virtual bool removeLink(const std::string &remote_path, std::string &err) {
        (void)remote_path;
        err.clear();
        return false;
    }

    virtual bool rename(const std::string &from, const std::string &to,
                        std::string &err, bool overwrite = false) = 0;

    // Calculates a digest of a remote file. Backends without a server-side
    // hash (SFTP, for example) read the whole file over the connection, but
    // never store it locally. Backends must only advertise can_checksum when
    // they implement this operation. The default lets derived clients omit
    // unsupported checksum behavior and fails safely with a structured
    // Unsupported error.
    virtual bool
    checksum(const std::string &remote_path, const std::string &algorithm,
             std::vector<std::uint8_t> &digest, std::string &err,
             std::function<void(std::size_t /*done*/, std::size_t /*total*/)>
                 progress = {},
             std::function<bool()> shouldCancel = {}) {
        (void)remote_path;
        (void)algorithm;
        (void)progress;
        digest.clear();
        if (shouldCancel && shouldCancel()) {
            err = "Checksum calculation canceled";
            setLastOperationError(RemoteErrorKind::Canceled, err);
            return false;
        }
        err = "Remote checksums are not supported by this protocol";
        setLastOperationError(RemoteErrorKind::Unsupported, err);
        return false;
    }

    protected:
    // A time of 0 means unknown.
    void setLastDownloadModifiedTime(std::optional<std::uint64_t> seconds) {
        std::lock_guard<std::mutex> lk(lastErrorMutex_);
        lastDownloadModifiedTime_ =
            seconds && *seconds > 0 ? seconds : std::nullopt;
    }

    void clearLastOperationError() {
        std::lock_guard<std::mutex> lk(lastErrorMutex_);
        lastError_ = RemoteError{};
    }

    void setLastOperationError(RemoteError error) {
        std::lock_guard<std::mutex> lk(lastErrorMutex_);
        lastError_ = std::move(error);
    }

    void setLastOperationError(
        RemoteErrorKind kind, std::string message, std::int64_t nativeCode = 0,
        bool transient = false, bool commitUncertain = false,
        std::optional<std::uint32_t> retryAfter = std::nullopt) {
        RemoteError error;
        error.kind = (kind == RemoteErrorKind::LocalIo && nativeCode == ENOSPC)
                         ? RemoteErrorKind::InsufficientSpace
                         : kind;
        error.message = std::move(message);
        error.native_code = nativeCode;
        error.retry_after_seconds = retryAfter;
        error.transient = transient;
        error.commit_uncertain = commitUncertain;
        setLastOperationError(std::move(error));
    }

    private:
    mutable std::mutex lastErrorMutex_;
    RemoteError lastError_{};
    std::optional<std::uint64_t> lastDownloadModifiedTime_;
};

} // namespace openscp
