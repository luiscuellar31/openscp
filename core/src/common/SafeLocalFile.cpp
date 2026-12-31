// POSIX implementation of SafeLocalFile.hpp; Windows uses
// SafeLocalFile_win.cpp.
#include "openscp/SafeLocalFile.hpp"

#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace openscp::localfiles {
namespace {

std::string ioError(const char *operation) {
    return std::string(operation) + ": " + std::strerror(errno);
}

// Reading the umask means changing it, which would race with the files other
// threads create, so it is read once, before main() starts any thread.
const mode_t kProcessUmask = [] {
    const mode_t mask = ::umask(0);
    ::umask(mask);
    return mask;
}();

constexpr int kDirectoryFlags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
// Enough to pass through a folder that may be entered but not listed, as
// /home is on some shared systems.
#ifdef __linux__
constexpr int kPassageFlags = O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
#else
constexpr int kPassageFlags = O_SEARCH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
#endif
constexpr int kMaximumTrustedSymlinks = 8;

void prependComponents(std::deque<std::string> &pending,
                       const std::filesystem::path &path) {
    std::vector<std::string> components;
    for (const auto &component : path) {
        const std::string value = component.string();
        if (!value.empty() && value != "/" && value != ".")
            components.push_back(value);
    }
    for (auto it = components.rbegin(); it != components.rend(); ++it)
        pending.push_front(*it);
}

bool isTrustedSystemDirectory(int descriptor) {
    struct stat metadata {};
    return ::fstat(descriptor, &metadata) == 0 && metadata.st_uid == 0 &&
           (metadata.st_mode & (S_IWGRP | S_IWOTH)) == 0 &&
           ::faccessat(descriptor, ".", W_OK, 0) != 0;
}

int openSafeDirectory(const std::filesystem::path &path, bool create,
                      std::string &error) {
    int current = ::open(path.is_absolute() ? "/" : ".", kDirectoryFlags);
    if (current < 0) {
        error = ioError("Could not open local destination directory");
        return -1;
    }

    std::deque<std::string> pending;
    prependComponents(pending, path);
    int followedSymlinks = 0;
    while (!pending.empty()) {
        const std::string component = std::move(pending.front());
        pending.pop_front();
        if (component == "..") {
            ::close(current);
            errno = EINVAL;
            error = "Local destination path contains a parent traversal.";
            return -1;
        }

        int next = ::openat(current, component.c_str(), kDirectoryFlags);
        if (next < 0 && errno == EACCES && !pending.empty())
            next = ::openat(current, component.c_str(), kPassageFlags);
        if (next < 0 && errno == ENOENT && create) {
            if (::mkdirat(current, component.c_str(), 0755) == 0 ||
                errno == EEXIST) {
                next = ::openat(current, component.c_str(), kDirectoryFlags);
            }
        }
        if (next >= 0) {
            ::close(current);
            current = next;
            continue;
        }

        const int openError = errno;
        struct stat entry {};
        if (::fstatat(current, component.c_str(), &entry,
                      AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISLNK(entry.st_mode)) {
            if (++followedSymlinks > kMaximumTrustedSymlinks ||
                !isTrustedSystemDirectory(current)) {
                ::close(current);
                errno = ELOOP;
                error = "Local destination path contains an untrusted "
                        "symbolic link.";
                return -1;
            }
            std::array<char, 4096> target{};
            const ssize_t size = ::readlinkat(current, component.c_str(),
                                              target.data(), target.size());
            if (size < 0 || static_cast<std::size_t>(size) == target.size()) {
                const int savedError = size < 0 ? errno : ENAMETOOLONG;
                ::close(current);
                errno = savedError;
                error = ioError("Could not resolve system directory link");
                return -1;
            }
            const std::filesystem::path linkTarget(
                std::string(target.data(), static_cast<std::size_t>(size)));
            if (linkTarget.is_absolute()) {
                const int root = ::open("/", kDirectoryFlags);
                if (root < 0) {
                    const int savedError = errno;
                    ::close(current);
                    errno = savedError;
                    error = ioError("Could not open local filesystem root");
                    return -1;
                }
                ::close(current);
                current = root;
            }
            prependComponents(pending, linkTarget);
            continue;
        }

        ::close(current);
        errno = openError;
        error = ioError("Could not safely open local destination directory");
        return -1;
    }
    return current;
}

bool syncParentDirectory(int descriptor, std::string &error) {
    // Some file systems cannot synchronize a folder and answer EINVAL. The
    // file is already in place there, so that is no failure.
    if (::fsync(descriptor) != 0 && errno != EINVAL) {
        error = ioError("Could not synchronize destination directory");
        return false;
    }
    return true;
}

bool readRegularFileIdentity(int parent, const std::filesystem::path &name,
                             LocalFileIdentity &identity, std::string &error) {
    struct stat metadata {};
    if (::fstatat(parent, name.c_str(), &metadata, AT_SYMLINK_NOFOLLOW) != 0) {
        error = ioError("Could not inspect local source file");
        return false;
    }
    if (!S_ISREG(metadata.st_mode)) {
        errno = EINVAL;
        error = "Local source is not a regular file.";
        return false;
    }
#ifdef __APPLE__
    const auto modified = metadata.st_mtimespec;
    const auto changed = metadata.st_ctimespec;
#else
    const auto modified = metadata.st_mtim;
    const auto changed = metadata.st_ctim;
#endif
    identity = {static_cast<std::uint64_t>(metadata.st_dev),
                static_cast<std::uint64_t>(metadata.st_ino),
                static_cast<std::uint64_t>(metadata.st_size),
                static_cast<std::int64_t>(modified.tv_sec),
                static_cast<std::int64_t>(modified.tv_nsec),
                static_cast<std::int64_t>(changed.tv_sec),
                static_cast<std::int64_t>(changed.tv_nsec)};
    return true;
}

} // namespace

std::string localNameProblem(const std::string &name) {
    if (name.empty() || name == "." || name == "..")
        return "A name cannot be empty, '.' or '..'.";
    if (name.find('/') != std::string::npos ||
        name.find('\0') != std::string::npos)
        return "A name cannot contain '/' or a NUL character.";
    return std::string();
}

std::string localEntryName(const std::string &path) {
    struct ::stat status {};
    if (::lstat(path.c_str(), &status) != 0)
        return std::string();
#ifdef __APPLE__
    // realpath() returns the names as macOS stores them. A link keeps its own
    // name, which realpath() would replace with its target's.
    char resolved[PATH_MAX];
    if (!S_ISLNK(status.st_mode) && ::realpath(path.c_str(), resolved))
        return std::filesystem::path(resolved).filename().string();
#endif
    return std::filesystem::path(path).filename().string();
}

bool ensureLocalDirectories(const std::string &path, std::string &error) {
    error.clear();
    const int descriptor = openSafeDirectory(path, true, error);
    if (descriptor < 0)
        return false;
    ::close(descriptor);
    return true;
}

bool removeLocalPath(const std::string &path, bool directory,
                     std::string &error) {
    error.clear();
    const std::filesystem::path requested(path);
    const std::filesystem::path name = requested.filename();
    if (name.empty() || name == "." || name == "..") {
        errno = EINVAL;
        error = "Local removal path does not identify an entry.";
        return false;
    }
    const int parent = openSafeDirectory(requested.parent_path(), false, error);
    if (parent < 0) {
        if (errno == ENOENT) {
            error.clear();
            return true;
        }
        return false;
    }
    const int result =
        ::unlinkat(parent, name.c_str(), directory ? AT_REMOVEDIR : 0);
    const int savedError = errno;
    ::close(parent);
    if (result == 0 || savedError == ENOENT)
        return true;
    errno = savedError;
    error = ioError("Could not safely remove local path");
    return false;
}

bool localFileIdentity(const std::string &path, LocalFileIdentity &identity,
                       std::string &error) {
    error.clear();
    const std::filesystem::path requested(path);
    const auto name = requested.filename();
    if (name.empty() || name == "." || name == "..") {
        error = "Local source path does not identify a file.";
        return false;
    }
    const int parent = openSafeDirectory(requested.parent_path(), false, error);
    if (parent < 0)
        return false;
    const bool result = readRegularFileIdentity(parent, name, identity, error);
    ::close(parent);
    return result;
}

bool removeLocalFileIfUnchanged(const std::string &path,
                                const LocalFileIdentity &identity,
                                std::string &error) {
    error.clear();
    const std::filesystem::path requested(path);
    const auto name = requested.filename();
    if (name.empty() || name == "." || name == "..") {
        errno = EINVAL;
        error = "Local source path does not identify a file.";
        return false;
    }
    const int parent = openSafeDirectory(requested.parent_path(), false, error);
    if (parent < 0) {
        if (errno == ENOENT) {
            error.clear();
            return true;
        }
        return false;
    }
    LocalFileIdentity current;
    const bool found = readRegularFileIdentity(parent, name, current, error);
    if (!found && errno == ENOENT) {
        ::close(parent);
        error.clear();
        return true;
    }
    if (!found || current != identity) {
        ::close(parent);
        if (found) {
            errno = ESTALE;
            error = "Local source changed after transfer; it was not removed.";
        }
        return false;
    }
    ::close(parent);
    // POSIX has no unlink-if-inode-matches operation. Another process can
    // replace this name after inspection, even with the parent held open.
    // Preserve the entry rather than risk deleting an untransferred file.
    errno = ENOTSUP;
    error = "Automatic local source removal requires manual review.";
    return false;
}

bool setLocalModificationTime(const std::string &path,
                              std::int64_t modifiedSeconds,
                              std::string &error) {
    error.clear();
    const std::filesystem::path requested(path);
    const std::filesystem::path name = requested.filename();
    if (name.empty() || name == "." || name == "..") {
        errno = EINVAL;
        error = "Local timestamp path does not identify a file.";
        return false;
    }
    const int parent = openSafeDirectory(requested.parent_path(), false, error);
    if (parent < 0)
        return false;
    const int file = ::openat(parent, name.c_str(),
                              O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    const int openError = errno;
    ::close(parent);
    if (file < 0) {
        errno = openError;
        error = ioError("Could not safely open local file for timestamp");
        return false;
    }
    struct stat metadata {};
    const int statResult = ::fstat(file, &metadata);
    if (statResult != 0 || !S_ISREG(metadata.st_mode)) {
        const int savedError = statResult != 0 ? errno : EINVAL;
        ::close(file);
        errno = savedError;
        error = "Local timestamp path is not a regular file.";
        return false;
    }
    const timespec times[2] = {{0, UTIME_OMIT},
                               {static_cast<time_t>(modifiedSeconds), 0}};
    const int result = ::futimens(file, times);
    const int savedError = errno;
    ::close(file);
    if (result != 0) {
        errno = savedError;
        error = ioError("Could not set local modification time");
        return false;
    }
    return true;
}

std::FILE *openRegularFileForWrite(const std::string &path, WriteMode mode,
                                   std::string &error) {
    error.clear();
    // A FIFO must not wait for a reader before fstat can reject its type.
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    if (mode == WriteMode::Append)
        flags |= O_APPEND;

    const std::filesystem::path requestedPath(path);
    std::filesystem::path parentPath = requestedPath.parent_path();
    const std::filesystem::path fileName = requestedPath.filename();
    if (parentPath.empty())
        parentPath = ".";
    if (fileName.empty() || fileName == "." || fileName == "..") {
        error = "Local partial path does not identify a file.";
        errno = EINVAL;
        return nullptr;
    }
    const int parentDescriptor = openSafeDirectory(parentPath, false, error);
    if (parentDescriptor < 0)
        return nullptr;
    const int descriptor =
        ::openat(parentDescriptor, fileName.c_str(), flags, 0600);
    const int openError = errno;
    ::close(parentDescriptor);
    if (descriptor < 0) {
        errno = openError;
        error = ioError("Could not safely open local file for writing");
        return nullptr;
    }

    struct stat metadata {};
    const int statResult = ::fstat(descriptor, &metadata);
    if (statResult != 0 || !S_ISREG(metadata.st_mode) ||
        metadata.st_uid != ::geteuid() || metadata.st_nlink != 1) {
        const int savedError = statResult != 0 ? errno : EINVAL;
        ::close(descriptor);
        errno = savedError;
        error = "Local partial path must be a user-owned regular file without "
                "additional hard links.";
        return nullptr;
    }
    // Keep stdio's normal blocking semantics, preserving flags such as
    // O_APPEND. Only change the mode after verifying this exact descriptor.
    const int statusFlags = ::fcntl(descriptor, F_GETFL);
    if (statusFlags < 0 ||
        ::fcntl(descriptor, F_SETFL, statusFlags & ~O_NONBLOCK) < 0) {
        const int savedError = errno;
        ::close(descriptor);
        errno = savedError;
        error = ioError("Could not restore blocking mode for local file");
        return nullptr;
    }
    if (::fchmod(descriptor, S_IRUSR | S_IWUSR) != 0) {
        const int savedError = errno;
        ::close(descriptor);
        errno = savedError;
        error = ioError("Could not restrict local partial file permissions");
        return nullptr;
    }
    if (mode == WriteMode::Truncate && (::ftruncate(descriptor, 0) != 0 ||
                                        ::lseek(descriptor, 0, SEEK_SET) < 0)) {
        const int savedError = errno;
        ::close(descriptor);
        errno = savedError;
        error = ioError("Could not truncate local partial file");
        return nullptr;
    }

    std::FILE *file =
        ::fdopen(descriptor, mode == WriteMode::Append ? "ab" : "wb");
    if (!file) {
        const int savedError = errno;
        ::close(descriptor);
        errno = savedError;
        error = ioError("Could not create local file stream");
        return nullptr;
    }
    return file;
}

std::uint32_t uploadPermissions(std::FILE *file) {
    constexpr std::uint32_t kDefault = 0644;
    struct ::stat st {};
    if (!file || ::fstat(::fileno(file), &st) != 0)
        return kDefault;
    return static_cast<std::uint32_t>(st.st_mode) & 0777u;
}

void applyDownloadPermissions(const std::string &partial,
                              const std::string &destination,
                              std::optional<std::uint32_t> remoteMode) {
    const std::filesystem::path partialPath(partial);
    const std::filesystem::path destinationPath(destination);
    if (partialPath.parent_path().lexically_normal() !=
        destinationPath.parent_path().lexically_normal())
        return;
    std::string error;
    const int parent =
        openSafeDirectory(destinationPath.parent_path(), false, error);
    if (parent < 0)
        return;
    mode_t mode = remoteMode ? (static_cast<mode_t>(*remoteMode & 0777u) |
                                static_cast<mode_t>(S_IWUSR))
                             : static_cast<mode_t>(0666);
    mode &= static_cast<mode_t>(~kProcessUmask);
    struct stat replaced {};
    if (::fstatat(parent, destinationPath.filename().c_str(), &replaced,
                  AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISREG(replaced.st_mode))
        mode = replaced.st_mode & static_cast<mode_t>(0777);
    const int file = ::openat(parent, partialPath.filename().c_str(),
                              O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    ::close(parent);
    if (file < 0)
        return;
    struct stat metadata {};
    if (::fstat(file, &metadata) == 0 && S_ISREG(metadata.st_mode) &&
        metadata.st_uid == ::geteuid())
        (void)::fchmod(file, mode);
    ::close(file);
}

bool flushAndSync(std::FILE *file, std::string &error,
                  LocalFileDurability durability) {
    if (!file) {
        error = "Invalid local file handle.";
        errno = EINVAL;
        return false;
    }
    if (std::fflush(file) != 0) {
        error = ioError("Could not flush local file");
        return false;
    }
    durability = normalizeLocalFileDurability(durability);
    if (durability == LocalFileDurability::Buffered)
        return true;
    if (::fsync(::fileno(file)) != 0) {
        error = ioError("Could not synchronize local file");
        return false;
    }
    return true;
}

bool atomicReplace(const std::string &temporary, const std::string &destination,
                   std::string &error, LocalFileDurability durability) {
    durability = normalizeLocalFileDurability(durability);
    const std::filesystem::path temporaryPath(temporary);
    const std::filesystem::path destinationPath(destination);
    const std::filesystem::path temporaryName = temporaryPath.filename();
    const std::filesystem::path destinationName = destinationPath.filename();
    if (temporaryPath.parent_path().lexically_normal() !=
            destinationPath.parent_path().lexically_normal() ||
        temporaryName.empty() || destinationName.empty() ||
        temporaryName == "." || temporaryName == ".." ||
        destinationName == "." || destinationName == "..") {
        errno = EINVAL;
        error = "Local atomic replacement requires sibling file paths.";
        return false;
    }
    const int parent =
        openSafeDirectory(destinationPath.parent_path(), false, error);
    if (parent < 0)
        return false;
    const int result = ::renameat(parent, temporaryName.c_str(), parent,
                                  destinationName.c_str());
    const int savedError = errno;
    if (result != 0) {
        ::close(parent);
        errno = savedError;
        error = ioError("Could not atomically finalize local file");
        return false;
    }
    const bool synced = durability != LocalFileDurability::FileAndDirectory ||
                        syncParentDirectory(parent, error);
    const int syncError = errno;
    ::close(parent);
    if (!synced)
        errno = syncError;
    return synced;
}

} // namespace openscp::localfiles
