// Internal RemoteClient implementation using libssh2 for SSH/SFTP.
// Encapsulates the SSH session, SFTP channel, and TCP socket.
#pragma once
#include "libssh2/detail/PlatformSocket.hpp"
#include "openscp/KnownHostsUtils.hpp"
#include "openscp/RemoteClient.hpp"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Forward declarations of libssh2 internal types (with leading underscore)
struct _LIBSSH2_SESSION;
struct _LIBSSH2_SFTP;
struct _LIBSSH2_SFTP_HANDLE;

namespace openscp {

namespace libssh2detail {
using Sha256Digest = std::array<unsigned char, 32>;
#ifdef _WIN32
class SshJumpTunnel;
#endif
} // namespace libssh2detail

class Libssh2SftpClient : public RemoteClient {
    public:
    Libssh2SftpClient();
    ~Libssh2SftpClient() override;

    Protocol protocol() const override { return Protocol::Sftp; }

    bool connect(const SessionOptions &opt, std::string &err) override;
    // Internal entry point used by protocol adapters (e.g. SCP) that need a
    // raw authenticated SSH transport without opening the SFTP subsystem.
    bool connectTransportOnly(const SessionOptions &opt, std::string &err);
    // Opens the SFTP subsystem on a transport connected with
    // connectTransportOnly(), so SCP can fall back to SFTP without a second
    // SSH login. Does nothing when the subsystem is already open.
    bool ensureSftpSubsystem(std::string &err);
    void disconnect() override;
    void interrupt() override;
    bool isConnected() const override { return connected_.load(); }

    bool list(const std::string &remote_path, std::vector<FileInfo> &out,
              std::string &err) override;

    bool get(const std::string &remote, const std::string &local,
             std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool resume) override;

    bool put(const std::string &local, const std::string &remote,
             std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool resume) override;

    bool exists(const std::string &remote_path, bool &isDir,
                std::string &err) override;

    bool stat(const std::string &remote_path, FileInfo &info,
              std::string &err) override;

    bool chmod(const std::string &remote_path, std::uint32_t mode,
               std::string &err) override;

    bool chown(const std::string &remote_path, std::uint32_t uid,
               std::uint32_t gid, std::string &err) override;

    bool setTimes(const std::string &remote_path, std::uint64_t atime,
                  std::uint64_t mtime, std::string &err) override;

    bool mkdir(const std::string &remote_dir, std::string &err,
               unsigned int mode = 0755) override;

    bool removeFile(const std::string &remote_path, std::string &err) override;

    bool removeDir(const std::string &remote_dir, std::string &err) override;

    bool rename(const std::string &from, const std::string &to,
                std::string &err, bool overwrite = false) override;

    bool checksum(const std::string &remote_path, const std::string &algorithm,
                  std::vector<std::uint8_t> &digest, std::string &err,
                  std::function<void(std::size_t, std::size_t)> progress = {},
                  std::function<bool()> shouldCancel = {}) override;

    // Exposed for protocol adapters that share the authenticated SSH transport
    // (for example, SCP channel operations).
    _LIBSSH2_SESSION *sessionHandle() const { return session_; }
    [[nodiscard]] std::unique_lock<std::recursive_timed_mutex> lockIo() {
        return std::unique_lock<std::recursive_timed_mutex>(ioMutex_);
    }

    private:
    friend struct Libssh2SftpClientTestAccess;

    class StructuredErrorScope {
        public:
        StructuredErrorScope(Libssh2SftpClient &owner, std::string &error,
                             bool mutation);
        ~StructuredErrorScope();
        StructuredErrorScope(const StructuredErrorScope &) = delete;
        StructuredErrorScope &operator=(const StructuredErrorScope &) = delete;

        private:
        Libssh2SftpClient &owner_;
        std::string &error_;
        bool mutation_ = false;
        std::unique_lock<std::recursive_timed_mutex> ioLock_;
    };

    // Once engaged, holds off interrupt() until it ends, and then carries out
    // an interrupt that came meanwhile. A replacement engages it before it
    // moves the old destination aside, so that a pause cannot leave nothing
    // in its place.
    class InterruptHold {
        public:
        explicit InterruptHold(Libssh2SftpClient &owner) : owner_(owner) {}
        ~InterruptHold();
        InterruptHold(const InterruptHold &) = delete;
        InterruptHold &operator=(const InterruptHold &) = delete;
        void engage();

        private:
        Libssh2SftpClient &owner_;
        bool engaged_ = false;
    };

    StructuredErrorScope beginStructuredOperation(std::string &err,
                                                  bool mutation = false);
    RemoteError classifyStructuredFailure(const std::string &message,
                                          bool mutation) const;

    // Ends the session if its last request timed out. libssh2 still expects
    // that answer, and would take it for the answer to the next request, so
    // even an operation that can go on without the answer must stop.
    bool endSessionIfTimedOut();

    // Hashes `length` bytes from `offset`, or the whole file without a
    // `length`; only the whole file reports a total.
    bool hashRemoteFile(
        const std::string &remote, std::uint64_t offset,
        std::optional<std::uint64_t> length, libssh2detail::Sha256Digest &out,
        std::string &why, const std::function<bool()> *shouldCancel,
        const std::function<void(std::size_t, std::size_t)> &progress = {});
    bool verifyFinalIntegrity(const std::string &localPath,
                              const std::string &remotePath,
                              const char *transferKind, std::string &err,
                              const std::function<bool()> *shouldCancel);

    // Atomic because interrupt() clears it from another thread.
    std::atomic_bool connected_{false};
    libssh2detail::SocketHandle sock_ = libssh2detail::kInvalidSocket;
    _LIBSSH2_SESSION *session_ = nullptr; // <- uses internal libssh2 types
    _LIBSSH2_SFTP *sftp_ = nullptr;       // <- same
    TransferIntegrityPolicy transferIntegrityPolicy_ =
        TransferIntegrityPolicy::Optional;
    LocalFileDurability localFileDurability_ =
        LocalFileDurability::FileAndDirectory;
    mutable std::mutex stateMutex_;
    // Guarded by stateMutex_; see InterruptHold.
    bool interruptsHeld_ = false;
    bool interruptDeferred_ = false;
    // Timed, so that disconnect() can wait for it between cancellations.
    mutable std::recursive_timed_mutex ioMutex_;
#ifdef _WIN32
    std::unique_ptr<libssh2detail::SshJumpTunnel> jumpTunnel_;
#else
    int jumpProxyPid_ = -1;
    int jumpProxyStderrFd_ = -1;
#endif

    // TCP connection + SSH handshake and authentication.
    bool tcpConnect(const SessionOptions &opt, std::string &err);
    // Opens a new connection to the proxy in place of the current one.
    bool reconnectToProxy(const SessionOptions &opt,
                          libssh2detail::SocketHandle &socketFd,
                          std::string &err);
    bool sshHandshakeAuth(const SessionOptions &opt, std::string &err,
                          bool initializeSftpSubsystem);
    bool connectInternal(const SessionOptions &opt, std::string &err,
                         bool initializeSftpSubsystem);
    bool describeJumpTunnelFailure(std::string &err);
};

} // namespace openscp
