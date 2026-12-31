// Shared helper utilities for MainWindow split implementation files.
#include "logic/common/MainWindowSharedUtils.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/LocalLinks.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/updates/UpdateMetadata.hpp"
#include "openscp/SafeLocalFile.hpp"

#include <QCoreApplication>
#include <QCursor>
#include <QDir>
#include <QFile>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QStorageInfo>
#include <QUuid>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#endif
#ifdef Q_OS_MACOS
#include <copyfile.h>
#include <sys/mount.h>
#elif !defined(Q_OS_WIN)
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDBusUnixFileDescriptor>

#include <cstdio>
#include <mntent.h>
#endif

namespace {

std::filesystem::path localFilesystemPath(const QString &path) {
#ifdef Q_OS_WIN
    // With this prefix Windows takes the path as it is. Without it, it does not
    // find a path over 260 characters, and drops a final dot or space, which
    // can name another entry.
    QString native = QDir::toNativeSeparators(path);
    if (native.startsWith(QLatin1String("\\\\")))
        native.replace(0, 1, QStringLiteral("\\\\?\\UNC"));
    else if (QDir::isAbsolutePath(path))
        native.prepend(QStringLiteral("\\\\?\\"));
    return std::filesystem::path(native.toStdWString());
#else
    return std::filesystem::path(QFile::encodeName(path).constData());
#endif
}

QString nativePathText(const std::filesystem::path &path) {
#ifdef Q_OS_WIN
    // fromNativeSeparators() takes the prefix of localFilesystemPath() out.
    return QDir::toNativeSeparators(
        QDir::fromNativeSeparators(QString::fromStdWString(path.wstring())));
#else
    return QFile::decodeName(path.c_str());
#endif
}

// Why the system refused something, in plain words when it is a common reason.
QString localProblem(const std::error_code &error) {
#ifdef Q_OS_WIN
    // Windows answers in the language of the user.
    return QString::fromLocal8Bit(error.message().c_str());
#else
    if (error == std::errc::permission_denied ||
        error == std::errc::operation_not_permitted) {
        return QCoreApplication::translate(
            "MainWindow", "You do not have permission on this computer.");
    }
    if (error == std::errc::no_space_on_device) {
        return QCoreApplication::translate("MainWindow",
                                           "There is not enough space.");
    }
    if (error == std::errc::read_only_file_system) {
        return QCoreApplication::translate("MainWindow",
                                           "This disk is read-only.");
    }
    if (error == std::errc::no_such_file_or_directory) {
        return QCoreApplication::translate(
            "MainWindow", "Something in this path is missing.");
    }
    return QString::fromStdString(error.message()) + QLatin1Char('.');
#endif
}

// A failure is told as its reason and, below, the path it is about.
QString withPath(const QString &reason, const QString &path) {
    return reason + QLatin1Char('\n') + QDir::toNativeSeparators(path);
}

QString folderNotCreated(const QString &path) {
    return withPath(
        newEntryProblem(path, QCoreApplication::translate(
                                  "MainWindow", "This folder could not be "
                                                "created.")),
        path);
}

bool localEntryExists(const QString &path) {
    const QFileInfo info(path);
    return info.exists() || isLocalLink(info);
}

bool renameEntry(const QString &from, const QString &to) {
    const QFileInfo info(from);
    if (info.isDir() && !isLocalLink(info))
        return QDir().rename(from, to);
    return QFile::rename(from, to);
}

// Recreates a link with its original target text, so a relative link stays
// relative and the target is never copied.
bool copyLink(const QString &srcPath, const QString &dstPath, QString &error) {
    std::error_code nativeError;
    std::filesystem::copy_symlink(localFilesystemPath(srcPath),
                                  localFilesystemPath(dstPath), nativeError);
    if (!nativeError)
        return true;
    error = withPath(localProblem(nativeError), srcPath);
    return false;
}

// Copies keep the date of their source, as in other file managers.
void copyDate(const QString &srcPath, const QString &dstPath) {
    std::error_code error;
    const auto date =
        std::filesystem::last_write_time(localFilesystemPath(srcPath), error);
    if (!error)
        std::filesystem::last_write_time(localFilesystemPath(dstPath), date,
                                         error);
}

#ifdef Q_OS_MACOS
// QFile::copy() leaves out the attributes that macOS keeps with a file: the
// tags of Finder, or the mark of a downloaded one, which Gatekeeper checks.
bool copyFile(const QString &srcPath, const QString &dstPath,
              QString &problem) {
    const QByteArray source = QFile::encodeName(srcPath);
    const QByteArray copy = QFile::encodeName(dstPath);
    struct stat info {};
    const bool copied =
        ::copyfile(source.constData(), copy.constData(), nullptr,
                   COPYFILE_CLONE) == 0 &&
        ::lstat(copy.constData(), &info) == 0 &&
        // A locked copy could not take its final name.
        ((info.st_flags & UF_IMMUTABLE) == 0 ||
         ::chflags(copy.constData(), info.st_flags & ~quint32{UF_IMMUTABLE}) ==
             0);
    if (!copied)
        problem = localProblem({errno, std::generic_category()});
    return copied;
}

// Disks such as exFAT have no place for those attributes, so macOS keeps the
// ones of "name" there in a second file, "._name".
bool keepsAttributesApart(const QString &folder) {
    struct statfs disk {};
    return ::statfs(QFile::encodeName(folder).constData(), &disk) == 0 &&
           qstrcmp(disk.f_fstypename, "apfs") != 0 &&
           qstrcmp(disk.f_fstypename, "hfs") != 0;
}

// Whether `info` has the name of such a file, next to the entry it is for.
bool hasAttributeFileName(const QFileInfo &info) {
    return info.fileName().startsWith(QLatin1String("._")) &&
           localEntryExists(info.dir().filePath(info.fileName().mid(2)));
}

bool holdsAttributes(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) &&
           file.read(4) == QByteArray::fromHex("00051607");
}
#else
// QFile::copy() tells which of its steps failed, not why.
QString copyProblem(const QFile &source, const QString &dstPath) {
    QString problem = source.errorString();
#ifndef Q_OS_WIN
    if (::access(QFile::encodeName(source.fileName()).constData(), R_OK) != 0)
        return localProblem({errno, std::generic_category()});
    std::error_code error;
    const std::filesystem::space_info disk = std::filesystem::space(
        localFilesystemPath(QFileInfo(dstPath).absolutePath()), error);
    // Some network disks do not say how large they are.
    if (!error && disk.capacity > 0 &&
        disk.available < static_cast<std::uintmax_t>(source.size())) {
        problem =
            localProblem(std::make_error_code(std::errc::no_space_on_device));
    }
#endif
    return newEntryProblem(dstPath, problem);
}

// On Linux, QFile::copy() leaves the date out.
bool copyFile(const QString &srcPath, const QString &dstPath,
              QString &problem) {
    QFile source(srcPath);
    if (!source.copy(dstPath)) {
        problem = copyProblem(source, dstPath);
        return false;
    }
    copyDate(srcPath, dstPath);
    return true;
}
#endif

// Creates a folder with the permissions of the one it copies, so that a
// private one is private from the start. Its owner can always change it, or
// the copy could not be filled or replaced. On Windows a folder takes its
// permissions from the one it is in.
bool createFolderLike(const QString &srcPath, const QString &dstPath) {
    if (!QDir().mkpath(dstPath))
        return false;
#ifndef Q_OS_WIN
    namespace fs = std::filesystem;
    std::error_code error;
    const fs::perms source =
        fs::status(localFilesystemPath(srcPath), error).permissions();
    if (!error) {
        const fs::perms allowed =
            (source & fs::perms::all) | fs::perms::owner_all;
        const fs::path folder = localFilesystemPath(dstPath);
        // In two steps, to leave alone the set-group-ID bit that a folder
        // inherits on Linux.
        fs::permissions(folder, fs::perms::all & ~allowed,
                        fs::perm_options::remove, error);
        fs::permissions(folder, allowed, fs::perm_options::add, error);
    }
#else
    (void)srcPath;
#endif
    return true;
}

// True when path is folder or lies inside it, once both are resolved.
bool isSameOrInside(const QString &path, const QString &folder) {
    const QString canonicalPath = QFileInfo(path).canonicalFilePath();
    QString canonicalFolder = QFileInfo(folder).canonicalFilePath();
    if (canonicalPath.isEmpty() || canonicalFolder.isEmpty())
        return false;
    if (!canonicalFolder.endsWith(QLatin1Char('/')))
        canonicalFolder += QLatin1Char('/');
    return (canonicalPath + QLatin1Char('/')).startsWith(canonicalFolder);
}

bool copyCanceled(const std::function<bool()> &shouldCancel, QString &error) {
    if (!shouldCancel || !shouldCancel())
        return false;
    error = QCoreApplication::translate("MainWindow", "Canceled");
    return true;
}

// What tells whether an entry is still as a copy read it.
struct EntryState {
    std::filesystem::file_type type = std::filesystem::file_type::none;
    std::uintmax_t size = 0;
    std::filesystem::file_time_type date;
    std::filesystem::path linkTarget;

    bool operator==(const EntryState &) const = default;
};

// Empty when it cannot be read.
std::optional<EntryState> entryState(const std::filesystem::path &path) {
    std::error_code error;
    EntryState state;
    state.type = std::filesystem::symlink_status(path, error).type();
    if (!error && state.type == std::filesystem::file_type::symlink)
        state.linkTarget = std::filesystem::read_symlink(path, error);
    if (!error && state.type == std::filesystem::file_type::regular) {
        state.size = std::filesystem::file_size(path, error);
        if (!error)
            state.date = std::filesystem::last_write_time(path, error);
    }
    if (error)
        return std::nullopt;
    return state;
}

// Each entry a copy read, as it was then, by its native path.
using CopiedEntries =
    std::unordered_map<std::filesystem::path::string_type, EntryState>;

bool copyEntryToEmptyDestination(const QString &srcPath, const QString &dstPath,
                                 QString &error,
                                 const std::function<bool()> &shouldCancel,
                                 CopiedEntries *copied) {
    const auto remember = [copied](const std::filesystem::path &path) {
        if (!copied)
            return;
        if (const auto state = entryState(path))
            copied->emplace(path.native(), *state);
    };
    const QFileInfo srcInfo(srcPath);
    const std::filesystem::path source = localFilesystemPath(srcPath);
    remember(source);

    // isFile() and isDir() follow links, so check for a link first.
    if (isLocalLink(srcInfo))
        return copyLink(srcPath, dstPath, error);

    // QFile::copy() copies a shortcut itself.
    if (isLocalFile(srcInfo)) {
        QDir().mkpath(QFileInfo(dstPath).dir().absolutePath());
        QString problem;
        if (!copyFile(srcPath, dstPath, problem)) {
            error = withPath(problem, srcPath);
            return false;
        }
        return true;
    }

    if (isLocalFolder(srcInfo)) {
        // Create destination directory
        if (!createFolderLike(srcPath, dstPath)) {
            error = folderNotCreated(dstPath);
            return false;
        }
        // Writing in a folder changes its date, so those come at the end.
        QStringList copiedFolders{QStringLiteral(".")};
        const auto copyFailed = [&error](const QString &path,
                                         const QString &problem) {
            error = withPath(problem, path);
            return false;
        };
#ifdef Q_OS_MACOS
        const bool attributesApart = keepsAttributesApart(dstPath);
#endif
        // Listed without Qt, which would leave out, and not say so, a folder
        // that it cannot read or a name that is not valid text.
        QString lastFolder = srcPath;
        std::error_code listError;
        std::filesystem::recursive_directory_iterator entry(source, listError);
        for (; !listError &&
               entry != std::filesystem::recursive_directory_iterator();
             entry.increment(listError)) {
            if (copyCanceled(shouldCancel, error))
                return false;
            const QFileInfo entryFileInfo(nativePathText(entry->path()));
            remember(entry->path());
            const QString relativePath = QDir::fromNativeSeparators(
                nativePathText(entry->path().lexically_relative(source)));
            const QString target = QDir(dstPath).filePath(relativePath);

#ifdef Q_OS_MACOS
            // macOS makes this file with the copy of the entry it is for, over
            // any other that has the name.
            if (attributesApart && hasAttributeFileName(entryFileInfo)) {
                if (holdsAttributes(entryFileInfo.filePath()))
                    continue;
                return copyFailed(
                    entryFileInfo.absoluteFilePath(),
                    QCoreApplication::translate(
                        "MainWindow", "This file could not be copied."));
            }
#endif
            if (isLocalLink(entryFileInfo)) {
                entry.disable_recursion_pending();
                QDir().mkpath(QFileInfo(target).dir().absolutePath());
                if (!copyLink(entryFileInfo.absoluteFilePath(), target, error))
                    return false;
            } else if (isLocalFolder(entryFileInfo)) {
                if (!createFolderLike(entryFileInfo.absoluteFilePath(),
                                      target)) {
                    error = folderNotCreated(target);
                    return false;
                }
                copiedFolders.append(relativePath);
                lastFolder = entryFileInfo.absoluteFilePath();
            } else if (isLocalFile(entryFileInfo) || !entryFileInfo.exists()) {
                // Qt finds nothing under a name that is not valid text, and
                // that copy fails here.
                QDir().mkpath(QFileInfo(target).dir().absolutePath());
                QString problem;
                if (!copyFile(entryFileInfo.absoluteFilePath(), target,
                              problem))
                    return copyFailed(entryFileInfo.absoluteFilePath(),
                                      problem);
            } else {
                // Reading a FIFO or device would block or never end.
                return copyFailed(entryFileInfo.absoluteFilePath(),
                                  QCoreApplication::translate(
                                      "MainWindow",
                                      "This is not a regular file, so it was "
                                      "not copied."));
            }
        }
        if (listError) {
            error = withPath(localProblem(listError), lastFolder);
            return false;
        }
        for (const QString &folder : std::as_const(copiedFolders)) {
            // Windows does not find "folder\." in the form of its long paths.
            const QString from =
                QDir::cleanPath(QDir(srcPath).filePath(folder));
            const QString to = QDir::cleanPath(QDir(dstPath).filePath(folder));
#ifdef Q_OS_MACOS
            ::copyfile(QFile::encodeName(from).constData(),
                       QFile::encodeName(to).constData(), nullptr,
                       COPYFILE_XATTR);
#endif
            copyDate(from, to);
        }
        return true;
    }

    error =
        withPath(QCoreApplication::translate(
                     "MainWindow", "It is no longer there, or it is neither a "
                                   "file nor a folder."),
                 srcPath);
    return false;
}

} // namespace

bool createLocalFolder(const QString &path, QString *error) {
    std::error_code failure;
    if (std::filesystem::create_directory(localFilesystemPath(path), failure))
        return true;
    if (error)
        *error = localProblem(failure);
    return false;
}

QString newEntryProblem(const QString &path, const QString &problem) {
    if (localEntryExists(path)) {
        return QCoreApplication::translate(
            "MainWindow", "There is already something with that name.");
    }
#ifndef Q_OS_WIN
    const QByteArray folder = QFile::encodeName(QFileInfo(path).absolutePath());
    if (::access(folder.constData(), W_OK) != 0)
        return localProblem({errno, std::generic_category()});
#endif
    return problem;
}

QString storedLocalName(const QFileInfo &info) {
    QString name = info.fileName();
#ifdef Q_OS_LINUX
    // Linux has no call for the stored name, so it is looked for in the
    // folder. Most volumes there distinguish case, so the folder is read only
    // if the name also exists with its case swapped, as on exFAT or a network
    // share. FAT ignores the case of ASCII letters only.
    const QDir folder = info.dir();
    QString swapped = name;
    for (QChar &letter : swapped) {
        if (letter.unicode() < 0x80)
            letter = letter.isLower() ? letter.toUpper() : letter.toLower();
    }
    const bool hasLetters = name.toLower() != name.toUpper();
    if (!hasLetters || !localEntryExists(folder.filePath(swapped)))
        return name;
    const QStringList entries = folder.entryList(
        QDir::AllEntries | QDir::Hidden | QDir::System, QDir::Unsorted);
    if (entries.contains(name))
        return name;
    for (const QString &entry : entries) {
        if (entry.compare(name, Qt::CaseInsensitive) == 0)
            return entry;
    }
    return name;
#else
    const QString stored =
        QString::fromStdString(openscp::localfiles::localEntryName(
            info.absoluteFilePath().toStdString()));
    return stored.isEmpty() ? name : stored;
#endif
}

LocalRenameResult renameLocalEntry(const QString &sourcePath,
                                   const QString &targetPath, QString *error) {
    std::error_code nativeError;
    std::filesystem::rename(localFilesystemPath(sourcePath),
                            localFilesystemPath(targetPath), nativeError);
    if (!nativeError)
        return LocalRenameResult::Moved;
    if (nativeError == std::errc::cross_device_link)
        return LocalRenameResult::CrossDevice;
    if (error)
        *error = localProblem(nativeError);
    return LocalRenameResult::Failed;
}

namespace {

// The first failure is the one that explains the rest.
bool destinationExists(const QString &path, QString &error) {
    error = withPath(
        QCoreApplication::translate(
            "MainWindow", "There is already something with that name."),
        path);
    return false;
}

bool removalFailed(QString &error, const std::filesystem::path &path,
                   const std::error_code &reason) {
    if (error.isEmpty())
        error = withPath(localProblem(reason), nativePathText(path));
    return false;
}

bool removalRefused(QString &error, const std::filesystem::path &path) {
    if (error.isEmpty())
        error =
            withPath(QCoreApplication::translate(
                         "MainWindow", "OpenSCP does not delete a whole disk "
                                       "or the home folder."),
                     nativePathText(path));
    return false;
}

// Asked before each entry of a removal. Returns true, and why, for one that
// has to stay. One that is gone by then is not asked about: on some disks macOS
// deletes the "._" file of an entry with it.
using KeepEntry =
    std::function<bool(const std::filesystem::path &path, QString &error)>;

bool isWholeDisk(const QString &path) {
#ifdef Q_OS_WIN
    // So is a shared folder, "//server/share".
    if (path.startsWith(QLatin1String("//")) &&
        path.count(QLatin1Char('/')) < 4)
        return true;
#endif
    return QDir(path).isRoot();
}

// Whether the folder at `path` is the home folder or holds it. It compares the
// folders themselves, so another way to write the path makes no difference.
bool holdsHome(const std::filesystem::path &path) {
    std::error_code error;
    std::filesystem::path folder = std::filesystem::canonical(
        localFilesystemPath(QDir::homePath()), error);
    while (!error) {
        if (std::filesystem::equivalent(path, folder, error))
            return true;
        if (folder == folder.parent_path())
            break;
        folder = folder.parent_path();
    }
    return false;
}

// What no command may delete, move or replace.
bool isNeverRemoved(const QString &path) {
    const QFileInfo info(path);
    return isWholeDisk(path) || (isLocalFolder(info) && !isLocalLink(info) &&
                                 holdsHome(localFilesystemPath(path)));
}

#ifdef Q_OS_WIN
// Whether the folder itself can go: Windows checks the right to delete it, and
// that no program keeps it open, when it opens it for that.
bool canRemoveFolder(const std::filesystem::path &path,
                     std::error_code &error) {
    const HANDLE folder = ::CreateFileW(
        path.c_str(), DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (folder == INVALID_HANDLE_VALUE) {
        error.assign(static_cast<int>(::GetLastError()),
                     std::system_category());
        return false;
    }
    ::CloseHandle(folder);
    return true;
}

// Removes a tree one level at a time. symlink_status() reports a junction as
// a junction, not a directory, and remove() deletes a link or junction
// itself, and a read-only file too, so nothing outside the tree is touched.
bool removeNativeTree(const std::filesystem::path &path, const KeepEntry &keep,
                      QString &error) {
    std::error_code failure;
    const auto status = std::filesystem::symlink_status(path, failure);
    if (status.type() == std::filesystem::file_type::not_found)
        return true;
    if (failure)
        return removalFailed(error, path, failure);
    if (keep(path, error))
        return false;
    if (status.type() == std::filesystem::file_type::directory) {
        if (!canRemoveFolder(path, failure))
            return removalFailed(error, path, failure);
        bool emptied = true;
        std::filesystem::directory_iterator entry(path, failure);
        for (; !failure && entry != std::filesystem::directory_iterator();
             entry.increment(failure))
            emptied = removeNativeTree(entry->path(), keep, error) && emptied;
        if (failure)
            return removalFailed(error, path, failure);
        if (!emptied)
            return false;
    }
    std::filesystem::remove(path, failure);
    return !failure || removalFailed(error, path, failure);
}
#else
struct CloseFolder {
    void operator()(DIR *folder) const { ::closedir(folder); }
};
using OpenFolder = std::unique_ptr<DIR, CloseFolder>;

// Removes the entry at `path`, which the open folder `parent` holds. What
// fails stays, and the rest goes on. Each step starts from the folder already
// open, so a link put in the place of a folder meanwhile leads nowhere.
bool removeNativeTree(DIR *parent, const std::filesystem::path &path,
                      const KeepEntry &keep, QString &error) {
    const auto failed = [&](int code) {
        return removalFailed(error, path,
                             std::error_code(code, std::generic_category()));
    };
    const int above = ::dirfd(parent);
    const std::string name = path.filename().string();
    struct stat info {};
    if (::fstatat(above, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT || failed(errno);
    if (keep(path, error))
        return false;
    if (!S_ISDIR(info.st_mode))
        return ::unlinkat(above, name.c_str(), 0) == 0 || errno == ENOENT ||
               failed(errno);

    // Tried before the folder is emptied. The system says why it cannot go
    // before saying that it is not empty, so such a folder keeps all it holds.
    // Only a Samba server can miss that its own permissions keep the folder.
    if (::unlinkat(above, name.c_str(), AT_REMOVEDIR) == 0 || errno == ENOENT)
        return true;
    const int reason = errno;
    // Another disk is mounted there.
    if (reason == EBUSY)
        return removalRefused(error, path);
    // sshfs gives EPERM for a folder that is not empty.
    const bool notEmptyOnSshfs =
        reason == EPERM && QStorageInfo(nativePathText(path.parent_path()))
                               .fileSystemType()
                               .contains("fuse");
    if (reason != ENOTEMPTY && reason != EEXIST && !notEmptyOnSshfs)
        return failed(reason);

    const int descriptor = ::openat(
        above, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        return errno == ENOENT || failed(errno);
    const OpenFolder folder(::fdopendir(descriptor));
    if (!folder) {
        const int openError = errno;
        ::close(descriptor);
        return failed(openError);
    }
    struct stat aboveInfo {};
    if (::fstat(above, &aboveInfo) != 0 || ::fstat(descriptor, &info) != 0)
        return failed(errno);
    if (info.st_dev != aboveInfo.st_dev)
        return removalRefused(error, path);

    // All the names first: removing entries while reading can skip some.
    std::vector<std::string> children;
    while (const dirent *child = ::readdir(folder.get())) {
        const std::string childName = child->d_name;
        if (childName != "." && childName != "..")
            children.push_back(childName);
    }
    bool emptied = true;
    for (const std::string &child : children)
        emptied = removeNativeTree(folder.get(), path / child, keep, error) &&
                  emptied;
    if (!emptied)
        return false;
    return ::unlinkat(above, name.c_str(), AT_REMOVEDIR) == 0 ||
           errno == ENOENT || failed(errno);
}
#endif

// Whether `keep` wants any entry of the tree at `path` to stay.
bool anyEntryStays(const std::filesystem::path &path, const KeepEntry &keep,
                   QString &error) {
    std::error_code failure;
    const auto type = std::filesystem::symlink_status(path, failure).type();
    if (type == std::filesystem::file_type::not_found)
        return false;
    if (keep(path, error))
        return true;
    if (type != std::filesystem::file_type::directory)
        return false;
    std::filesystem::directory_iterator entry(path, failure);
    for (; !failure && entry != std::filesystem::directory_iterator();
         entry.increment(failure)) {
        if (anyEntryStays(entry->path(), keep, error))
            return true;
    }
    return failure && !removalFailed(error, path, failure);
}

// Whether the entry at `path` may go, whoever asks for it.
bool mayBeRemoved(const QString &path, QString &problem) {
    const std::filesystem::path entry = localFilesystemPath(path);
    // "" or ".." would count from the folder where the program started.
    if (!QDir::isAbsolutePath(path) || QDir::cleanPath(path) != path)
        return removalFailed(problem, entry,
                             std::make_error_code(std::errc::invalid_argument));
    return !isNeverRemoved(path) || removalRefused(problem, entry);
}

bool removeEntry(const QString &path, QString &problem, const KeepEntry &keep) {
    problem.clear();
    if (!mayBeRemoved(path, problem))
        return false;
    const std::filesystem::path entry = localFilesystemPath(path);
#ifdef Q_OS_WIN
    return removeNativeTree(entry, keep, problem);
#else
    const OpenFolder parent(::opendir(entry.parent_path().c_str()));
    if (!parent)
        return errno == ENOENT ||
               removalFailed(problem, entry,
                             std::error_code(errno, std::generic_category()));
    return removeNativeTree(parent.get(), entry, keep, problem);
#endif
}

// The folders where a disk is mounted. The root is always one of them, unless
// they cannot be read.
QStringList mountedFolders() {
    QStringList folders;
#ifdef Q_OS_WIN
    std::wstring disk(MAX_PATH, L'\0');
    std::wstring names(32 * 1024, L'\0');
    const HANDLE disks =
        ::FindFirstVolumeW(disk.data(), static_cast<DWORD>(disk.size()));
    if (disks == INVALID_HANDLE_VALUE)
        return folders;
    do {
        DWORD length = 0;
        if (!::GetVolumePathNamesForVolumeNameW(
                disk.c_str(), names.data(), static_cast<DWORD>(names.size()),
                &length)) {
            folders.clear();
            break;
        }
        const QStringList found =
            QString::fromWCharArray(names.data(),
                                    static_cast<qsizetype>(length))
                .split(QChar(QChar::Null), Qt::SkipEmptyParts);
        for (const QString &folder : found)
            folders.append(QDir::cleanPath(QDir::fromNativeSeparators(folder)));
    } while (
        ::FindNextVolumeW(disks, disk.data(), static_cast<DWORD>(disk.size())));
    ::FindVolumeClose(disks);
#elif defined(Q_OS_MACOS)
    struct statfs *disks = nullptr;
    const int count = ::getmntinfo_r_np(&disks, MNT_NOWAIT);
    for (int index = 0; index < count; ++index)
        folders.append(QFile::decodeName(disks[index].f_mntonname));
    std::free(disks);
#else
    if (FILE *const table = ::setmntent("/proc/self/mounts", "re")) {
        struct mntent disk {};
        std::vector<char> text(64 * 1024);
        while (::getmntent_r(table, &disk, text.data(),
                             static_cast<int>(text.size())))
            folders.append(QFile::decodeName(disk.mnt_dir));
        ::endmntent(table);
    }
#endif
    return folders;
}

// Whether the system says that nothing is there. A disk that fails to answer
// does not say so.
bool isGone(const QString &path) {
    std::error_code failure;
    return std::filesystem::symlink_status(localFilesystemPath(path), failure)
               .type() == std::filesystem::file_type::not_found;
}

// Whether both paths name one entry, also when linked folders lead to it. A
// copy that replaced it would delete the original.
bool isSameEntry(const QString &left, const QString &right) {
    const QFileInfo leftInfo(left);
    const QFileInfo rightInfo(right);
    std::error_code error;
    return leftInfo.fileName() == rightInfo.fileName() &&
           std::filesystem::equivalent(
               localFilesystemPath(leftInfo.absolutePath()),
               localFilesystemPath(rightInfo.absolutePath()), error);
}

// A path next to `dstPath` for `entry` while it is copied or replaced. A folder
// gets a hidden name. A file does not: a Samba share hides a file renamed to
// one with a dot in front, and it stays hidden after the next rename.
QString temporaryPath(const QString &dstPath, const QString &purpose,
                      const QFileInfo &entry) {
    const bool folder = isLocalFolder(entry) && !isLocalLink(entry);
    const QString name =
        QStringLiteral("openscp-%1-%2")
            .arg(purpose, QUuid::createUuid().toString(QUuid::WithoutBraces));
    return QFileInfo(dstPath).dir().filePath(folder ? QLatin1Char('.') + name
                                                    : name);
}

bool copyEntry(const QString &srcPath, const QString &dstPath, QString &error,
               const std::function<bool()> &shouldCancel, bool replace,
               CopiedEntries *copied = nullptr) {
    if (copyCanceled(shouldCancel, error))
        return false;
    if (isSameEntry(srcPath, dstPath))
        return true;
    if (isNeverRemoved(dstPath))
        return removalRefused(error, localFilesystemPath(dstPath));
    const QString destinationParent = QFileInfo(dstPath).dir().absolutePath();
    if (!QDir().mkpath(destinationParent)) {
        error = folderNotCreated(destinationParent);
        return false;
    }

    // The staged copy would land inside the tree being copied and grow
    // without end.
    const QFileInfo srcInfo(srcPath);
    if (isLocalFolder(srcInfo) && !isLocalLink(srcInfo) &&
        isSameOrInside(destinationParent, srcPath)) {
        error = withPath(
            QCoreApplication::translate(
                "MainWindow", "A folder cannot be copied into itself."),
            srcPath);
        return false;
    }

    const QString stagedPath =
        temporaryPath(dstPath, QStringLiteral("stage"), srcInfo);
    if (!copyEntryToEmptyDestination(srcPath, stagedPath, error, shouldCancel,
                                     copied) ||
        copyCanceled(shouldCancel, error)) {
        (void)removeLocalEntry(stagedPath);
        // The name of the copy while it is made means nothing to the user.
        error.replace(QDir::toNativeSeparators(stagedPath),
                      QDir::toNativeSeparators(dstPath));
        return false;
    }

    const bool hadDestination = localEntryExists(dstPath);
    if (hadDestination && !replace) {
        (void)removeLocalEntry(stagedPath);
        return destinationExists(dstPath, error);
    }
    const QString backupPath =
        temporaryPath(dstPath, QStringLiteral("backup"), QFileInfo(dstPath));
    if (hadDestination && !renameEntry(dstPath, backupPath)) {
        (void)removeLocalEntry(stagedPath);
        error = withPath(
            QCoreApplication::translate(
                "MainWindow", "What was already there could not be replaced."),
            dstPath);
        return false;
    }

    if (!renameEntry(stagedPath, dstPath)) {
        (void)removeLocalEntry(stagedPath);
        const bool restored =
            !hadDestination || renameEntry(backupPath, dstPath);
        error =
            restored
                ? withPath(QCoreApplication::translate(
                               "MainWindow",
                               "The copy could not be left in its place."),
                           dstPath)
                : withPath(QCoreApplication::translate(
                               "MainWindow",
                               "The copy could not be left in its place, and "
                               "what was there before could not be put back. "
                               "You will find it here:"),
                           backupPath);
        return false;
    }

    if (hadDestination)
        (void)removeLocalEntry(backupPath);
    return true;
}

#ifdef Q_OS_LINUX
// In a sandbox Qt would use a Trash inside it, which no file manager shows. The
// desktop portal takes no links, but would take what one leads to, so what was
// opened, with `access`, has to be the entry itself.
bool moveToPortalTrash(const QString &path, int access) {
    const QByteArray name = QFile::encodeName(path);
    QDBusUnixFileDescriptor entry;
    entry.giveFileDescriptor(::open(name.constData(), access | O_CLOEXEC));
    struct stat opened {};
    struct stat named {};
    if (!entry.isValid() || ::fstat(entry.fileDescriptor(), &opened) != 0 ||
        ::lstat(name.constData(), &named) != 0 ||
        opened.st_dev != named.st_dev || opened.st_ino != named.st_ino)
        return false;
    QDBusMessage request = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.Trash"),
        QStringLiteral("TrashFile"));
    request << QVariant::fromValue(entry);
    const QDBusReply<uint> moved = QDBusConnection::sessionBus().call(request);
    return moved.isValid() && moved.value() == 1;
}
#endif

} // namespace

bool removeLocalEntry(const QString &path, QString *error,
                      const std::function<bool()> &shouldCancel) {
    QString ignored;
    return removeEntry(
        path, error ? *error : ignored,
        [&shouldCancel](const std::filesystem::path &, QString &reason) {
            return copyCanceled(shouldCancel, reason);
        });
}

bool (*moveToSystemTrash)(const QString &) = [](const QString &path) {
#ifdef Q_OS_LINUX
    using openscpui::UpdateInstallation;
    const UpdateInstallation package = openscpui::detectUpdateInstallation();
    if (package == UpdateInstallation::Flatpak)
        return moveToPortalTrash(path, O_PATH);
    // From a Snap the portal only takes what the Snap can write, which leaves
    // folders out.
    if (package == UpdateInstallation::Snap)
        return moveToPortalTrash(path, O_RDWR);
#endif
    return QFile::moveToTrash(path);
};

LocalTrashResult trashLocalEntry(const QString &path, QString *error) {
    QString ignored;
    QString &problem = error ? *error : ignored;
    problem.clear();
    if (!mayBeRemoved(path, problem))
        return LocalTrashResult::Refused;
    if (isGone(path))
        return LocalTrashResult::Moved;
    std::error_code failure;
    // Whether nothing else can go with it.
    bool goesAlone = true;
    Qt::CaseSensitivity letterCase = Qt::CaseSensitive;
#ifdef Q_OS_WIN
    // The system would take a name with a final dot, or one such as "CON", for
    // that of another entry.
    const std::filesystem::path plain(
        QDir::toNativeSeparators(path).toStdWString());
    goesAlone = std::filesystem::absolute(plain, failure) == plain;
    letterCase = Qt::CaseInsensitive;
#endif
    // Windows shows a folder where a disk is mounted as a junction, so only
    // symbolic links are left out.
    const QFileInfo info(path);
    if (goesAlone && info.isDir() && !info.isSymbolicLink()) {
        const QString folder = QDir::fromNativeSeparators(
                                   nativePathText(std::filesystem::canonical(
                                       localFilesystemPath(path), failure))) +
                               QLatin1Char('/');
        const QStringList disks = mountedFolders();
        goesAlone = !failure && !disks.isEmpty();
        for (const QString &disk : disks) {
            if (goesAlone &&
                (disk + QLatin1Char('/')).startsWith(folder, letterCase)) {
                (void)removalRefused(problem, localFilesystemPath(disk));
                return LocalTrashResult::Refused;
            }
        }
    }
    // On Windows Qt does not check whether the system gave up on the entry.
    if (goesAlone && moveToSystemTrash(path) && isGone(path))
        return LocalTrashResult::Moved;
    problem =
        withPath(QCoreApplication::translate(
                     "MainWindow", "It may be on a disk without a Trash."),
                 path);
    return LocalTrashResult::Failed;
}

bool copyLocalEntry(const QString &srcPath, const QString &dstPath,
                    QString &error, const std::function<bool()> &shouldCancel,
                    bool replace) {
    return copyEntry(srcPath, dstPath, error, shouldCancel, replace);
}

bool moveLocalEntry(const QString &srcPath, const QString &dstPath,
                    QString &error, const std::function<bool()> &shouldCancel,
                    bool replace) {
    if (copyCanceled(shouldCancel, error))
        return false;
    if (isSameEntry(srcPath, dstPath))
        return true;
    for (const QString &path : {srcPath, dstPath}) {
        if (isNeverRemoved(path))
            return removalRefused(error, localFilesystemPath(path));
    }

    const bool hadDestination = localEntryExists(dstPath);
    if (hadDestination && !replace)
        return destinationExists(dstPath, error);
    QString backupPath;
    if (hadDestination) {
        backupPath = temporaryPath(dstPath, QStringLiteral("backup"),
                                   QFileInfo(dstPath));
        QString backupError;
        if (renameLocalEntry(dstPath, backupPath, &backupError) !=
            LocalRenameResult::Moved) {
            error = withPath(backupError, dstPath);
            return false;
        }
    }

    QString renameError;
    const LocalRenameResult renameResult =
        renameLocalEntry(srcPath, dstPath, &renameError);
    if (renameResult == LocalRenameResult::Moved) {
        if (hadDestination)
            (void)removeLocalEntry(backupPath);
        return true;
    }

    if (hadDestination &&
        renameLocalEntry(backupPath, dstPath) != LocalRenameResult::Moved) {
        error = withPath(
            QCoreApplication::translate(
                "MainWindow",
                "It could not be moved, and what was there before could not be "
                "put back. You will find it here:"),
            backupPath);
        return false;
    }

    if (renameResult != LocalRenameResult::CrossDevice) {
        error = withPath(renameError, srcPath);
        return false;
    }

    CopiedEntries copied;
    if (!copyEntry(srcPath, dstPath, error, shouldCancel, replace, &copied))
        return false;
    // The copy can take long, and what was added or changed meanwhile is not
    // in it.
    const KeepEntry notCopied = [&copied](const std::filesystem::path &path,
                                          QString &reason) {
        const auto then = copied.find(path.native());
        const bool kept =
            then == copied.end() || entryState(path) != then->second;
        if (kept && reason.isEmpty())
            reason = withPath(QCoreApplication::translate(
                                  "MainWindow",
                                  "The original was kept, because this changed "
                                  "during the move:"),
                              nativePathText(path));
        return kept;
    };
    // One difference keeps the whole source. If only the difference stayed,
    // moving it again would replace the complete copy with it.
    return !anyEntryStays(localFilesystemPath(srcPath), notCopied, error) &&
           removeEntry(srcPath, error, notCopied);
}

bool PathDepthComparator::operator()(const QString &left,
                                     const QString &right) const {
    const qsizetype leftDepth =
        QDir::fromNativeSeparators(left).count(QLatin1Char('/'));
    const qsizetype rightDepth =
        QDir::fromNativeSeparators(right).count(QLatin1Char('/'));
    if (leftDepth != rightDepth)
        return deepestFirst ? leftDepth > rightDepth : leftDepth < rightDepth;
    return deepestFirst ? left > right : left < right;
}

bool canGoUpLocally(const QString &path) {
#ifdef Q_OS_WIN
    (void)path;
    return true;
#else
    QDir directory(path);
    return directory.cdUp();
#endif
}

QString chooseLocalDrive(QWidget *anchor, const QString &currentPath) {
#ifdef Q_OS_WIN
    QMenu menu(anchor);
    const QString currentRoot = QStorageInfo(currentPath).rootPath();
    for (const QStorageInfo &volume : QStorageInfo::mountedVolumes()) {
        if (!volume.isValid() || !volume.isReady())
            continue;
        const QString root = volume.rootPath();
        const QString drive = QDir::toNativeSeparators(root);
        const QString name = volume.displayName();
        QAction *action =
            menu.addAction(name.isEmpty() || name == root
                               ? drive
                               : QStringLiteral("%1  %2").arg(drive, name));
        action->setData(root);
        action->setCheckable(true);
        action->setChecked(root.compare(currentRoot, Qt::CaseInsensitive) == 0);
    }
    const QPoint position =
        anchor ? anchor->mapToGlobal(QPoint(0, anchor->height()))
               : QCursor::pos();
    const QAction *chosen = menu.exec(position);
    return chosen ? chosen->data().toString() : QString();
#else
    (void)anchor;
    (void)currentPath;
    return QString();
#endif
}

bool isValidEntryName(const QString &name, QString *why) {
    if (name == "." || name == "..") {
        if (why) {
            *why = QCoreApplication::translate("MainWindow",
                                               "A name cannot be “.” or “..”.");
        }
        return false;
    }
    if (name.contains('/') || name.contains('\\')) {
        if (why) {
            *why = QCoreApplication::translate(
                "MainWindow", "A name cannot contain / or \\.");
        }
        return false;
    }
    for (const QChar ch : name) {
        const ushort codePoint = ch.unicode();
        if (codePoint < 0x20u || codePoint == 0x7Fu) {
            if (why) {
                *why = QCoreApplication::translate(
                    "MainWindow", "A name cannot contain control characters, "
                                  "such as line breaks.");
            }
            return false;
        }
    }
    return true;
}

bool isValidLocalEntryName(const QString &name, QString *why) {
    if (!isValidEntryName(name, why))
        return false;
    // A name a server accepts can still be impossible here. On Windows ':'
    // opens an alternate data stream, CON or NUL a device, a final dot or
    // space is dropped, and REPORT~1.TXT can be another file's short name, so
    // the file would land elsewhere.
    if (!openscp::localfiles::localNameProblem(name.toStdString()).empty()) {
        if (why) {
            *why = QCoreApplication::translate(
                "MainWindow",
                "This name is not valid on this computer.\nWindows does not "
                "allow < > : \" | ? *, a dot or a space at the end, or the "
                "name of a device, such as CON, NUL or COM1. It can also take "
                "a name such as REPORT~1.TXT for the short name of another "
                "file.");
        }
        return false;
    }
    return true;
}

bool promptValidEntryName(QWidget *parent, const QString &dialogTitle,
                          const QString &labelText, const QString &initialValue,
                          QString &nameOut, EntryNameTarget target) {
    QInputDialog dialog(parent);
    dialog.setWindowTitle(dialogTitle);
    dialog.setLabelText(labelText);
    dialog.setOkButtonText(
        initialValue.isEmpty()
            ? QCoreApplication::translate("MainWindow", "Create")
            : QCoreApplication::translate("MainWindow", "Rename"));
    dialog.setTextValue(initialValue);
    // Wide enough to read most names whole.
    dialog.resize(400, dialog.sizeHint().height());
    while (dialog.exec() == QDialog::Accepted) {
        const QString name = dialog.textValue();
        if (name.isEmpty() || name == initialValue)
            return false;
        QString problem;
        if (target == EntryNameTarget::Local
                ? isValidLocalEntryName(name, &problem)
                : isValidEntryName(name, &problem)) {
            nameOut = name;
            return true;
        }
        UiAlerts::warning(
            parent, QCoreApplication::translate("MainWindow", "Invalid name"),
            problem);
    }
    return false;
}

QString leftOutSummary(const LeftOutEntries &leftOut) {
    QStringList parts;
    if (leftOut.invalidNames > 0) {
        parts << QCoreApplication::translate(
            "MainWindow", "%Ln items with invalid names", nullptr,
            pluralCount(leftOut.invalidNames));
    }
    if (leftOut.unlistedFolders > 0) {
        parts << QCoreApplication::translate(
            "MainWindow", "%Ln folders that could not be read", nullptr,
            pluralCount(leftOut.unlistedFolders));
    }
    if (leftOut.unreadableItems > 0) {
        parts << QCoreApplication::translate(
            "MainWindow", "%Ln items that could not be read", nullptr,
            pluralCount(leftOut.unreadableItems));
    }
    if (leftOut.skippedLinks > 0) {
        parts << QCoreApplication::translate("MainWindow", "%Ln links", nullptr,
                                             pluralCount(leftOut.skippedLinks));
    }
    if (leftOut.systemFiles > 0) {
        parts << QCoreApplication::translate("MainWindow", "%Ln system files",
                                             nullptr,
                                             pluralCount(leftOut.systemFiles));
    }
    if (leftOut.depthLimits > 0) {
        parts << QCoreApplication::translate(
            "MainWindow", "the contents of %Ln folders that are too deep",
            nullptr, pluralCount(leftOut.depthLimits));
    }
    if (parts.isEmpty())
        return {};
    return QCoreApplication::translate("MainWindow", "Left out: %1")
        .arg(parts.join(QStringLiteral(", ")));
}

TransferConflictPolicy storedExistingFilePolicy(const QSettings &settings) {
    const QString mode =
        settings.value(openscpui::settingskeys::kTransferExistingFileMode)
            .toString();
    if (mode == QStringLiteral("skip"))
        return TransferConflictPolicy::Skip;
    if (mode == QStringLiteral("newer"))
        return TransferConflictPolicy::NewerOnly;
    if (mode == QStringLiteral("rename"))
        return TransferConflictPolicy::Rename;
    return TransferConflictPolicy::Ask;
}

QString shortRemoteError(const QString &raw, const QString &fallback) {
    QString message = raw.trimmed();
    if (message.isEmpty()) {
        return fallback;
    }

    const QString lowercase = message.toLower();
    if (lowercase.contains("permission denied") ||
        lowercase.contains("http status 403")) {
        return QCoreApplication::translate(
            "MainWindow", "You do not have permission on the server.");
    }
    if (lowercase.contains("read-only")) {
        return QCoreApplication::translate(
            "MainWindow", "It is read-only: nothing can be changed there.");
    }
    if (lowercase.contains("no such file") || lowercase.contains("not found")) {
        return QCoreApplication::translate("MainWindow",
                                           "File or folder does not exist.");
    }
    if (lowercase.contains("timed out") || lowercase.contains("timeout")) {
        return QCoreApplication::translate(
            "MainWindow", "The server took too long to answer.");
    }

    const qsizetype newlineIndex = message.indexOf('\n');
    if (newlineIndex > 0) {
        message = message.left(newlineIndex);
    }
    message = message.simplified();
    if (message.size() > 96) {
        message = message.left(93) + "...";
    }
    return message;
}

QString connectionProblem(const QString &raw) {
    const QString lowercase = raw.toLower();
    const auto says = [&lowercase](const char *phrase) {
        return lowercase.contains(QLatin1String(phrase));
    };
    if (says("ssh jump tunnel")) {
        // What ssh says of the jump host comes after the first sentence.
        const QString reason =
            raw.section(QStringLiteral(". "), 1).simplified();
        return QCoreApplication::translate(
                   "MainWindow",
                   "The connection through the jump host failed.") +
               (reason.isEmpty() ? QString() : QLatin1Char('\n') + reason);
    }
    if (says("known_hosts exists but could not be read")) {
        return QCoreApplication::translate(
            "MainWindow",
            "The file of known servers (known_hosts) cannot be read, so the "
            "identity of this server cannot be checked.\nMake sure that you "
            "have permission to open it.");
    }
    if (says("unknown host in known_hosts") || says("strict policy")) {
        return QCoreApplication::translate(
            "MainWindow",
            "This computer does not know this server yet, and this connection "
            "only accepts known ones.\nTo be asked instead, choose “Ask the "
            "first time” in its security options.");
    }
    if (says("does not match known_hosts")) {
        return QCoreApplication::translate(
            "MainWindow",
            "The key of this server is not the one this computer knows.\n"
            "Someone may be posing as it, or it may have a new key. Ask its "
            "administrator before you remove the old key from the known_hosts "
            "file.");
    }
    // What libcurl says when it cannot use the file.
    if (says("ssl ca cert")) {
        return QCoreApplication::translate(
            "MainWindow",
            "The file of trusted certificates cannot be used.\nCheck “Trusted "
            "certificates” in the security options of this connection.");
    }
    if (says("certificate")) {
        return QCoreApplication::translate(
            "MainWindow",
            "This computer does not trust the certificate of the server. It "
            "may be self-signed, expired or made for another name.");
    }
    if (says("ssl level failed")) {
        return QCoreApplication::translate(
            "MainWindow",
            "This server does not offer FTPS. Try another protocol.");
    }
    if (says("no credentials")) {
        return QCoreApplication::translate(
            "MainWindow", "The server asks for a password or a key, and this "
                          "connection has neither.");
    }
    // libcurl gives the code of the proxy in one of these two ways.
    if (says("proxy authentication") || says("response 407") ||
        says("http code 407")) {
        return QCoreApplication::translate(
            "MainWindow", "The proxy did not accept the user or the password.");
    }
    if (says("authentication failed") || says("login denied") ||
        says("http status 401")) {
        return QCoreApplication::translate(
            "MainWindow", "Could not log in. Check the user and the password "
                          "or the key.");
    }
    if (says("http status 404") || says("http status 405")) {
        return QCoreApplication::translate(
            "MainWindow", "There is no WebDAV folder at that address. Check "
                          "“WebDAV folder” in the connection.");
    }
    if (says("getaddrinfo") || says("could not resolve")) {
        return QCoreApplication::translate(
            "MainWindow",
            "The server was not found. Check its name and your network.");
    }
    if (says("refused")) {
        return QCoreApplication::translate(
            "MainWindow", "The server refused the connection. Check the port.");
    }
    if (says("connect to server") || says("unreachable") ||
        says("no route to host")) {
        return QCoreApplication::translate(
            "MainWindow", "The server cannot be reached. Check its name, the "
                          "port and your network.");
    }
    if (says("timed out") || says("timeout")) {
        return QCoreApplication::translate(
            "MainWindow", "The server did not answer in time. Check the "
                          "protocol, its name and the port.");
    }
    return shortRemoteError(
        raw, QCoreApplication::translate(
                 "MainWindow",
                 "Check the server, the port, the user and the password."));
}

QString remoteProblem(const openscp::RemoteError &error, const std::string &raw,
                      const QString &hint) {
    // What SFTP servers answer when they do not say why: SSH_FX_FAILURE.
    constexpr std::int64_t kSftpFailure = 4;
    QString text = QString::fromStdString(raw);
    // Another text did not come from the backend, and explains itself.
    if (raw != error.message)
        return text;
    using Kind = openscp::RemoteErrorKind;
    switch (error.kind) {
    case Kind::PermissionDenied:
        return QCoreApplication::translate(
            "MainWindow", "You do not have permission on the server.");
    case Kind::NotFound:
        return QCoreApplication::translate("MainWindow",
                                           "File or folder does not exist.");
    case Kind::InsufficientSpace:
        return QCoreApplication::translate("MainWindow",
                                           "There is not enough space.");
    case Kind::Timeout:
        return QCoreApplication::translate(
            "MainWindow", "The server took too long to answer.");
    case Kind::Connection:
        return QCoreApplication::translate("MainWindow",
                                           "The connection was lost.");
    case Kind::LocalIo:
        if (text.contains(QLatin1String("permission denied"),
                          Qt::CaseInsensitive))
            return QCoreApplication::translate(
                "MainWindow", "You do not have permission on this computer.");
        if (text.contains(QLatin1String("for reading")) ||
            text.contains(QLatin1String("read failed")))
            return QCoreApplication::translate(
                "MainWindow", "The file could not be read on this computer.");
        return text;
    case Kind::RemoteIo: {
        if (error.native_code != kSftpFailure)
            return text;
        const QString noReason = QCoreApplication::translate(
            "MainWindow", "The server gave no reason.");
        return hint.isEmpty() ? noReason : noReason + QLatin1Char(' ') + hint;
    }
    default:
        return text;
    }
}

namespace {
// Yes or No for one entry, and with `several` also for all of them.
int askToOverwrite(QWidget *parent, const QString &text, bool several) {
    QMessageBox box(parent);
    UiAlerts::configure(box);
    box.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Already exists"));
    UiAlerts::setText(box, text);
    box.addButton(QMessageBox::Yes)
        ->setText(QCoreApplication::translate("MainWindow", "Overwrite"));
    box.addButton(QMessageBox::No)
        ->setText(QCoreApplication::translate("MainWindow", "Skip"));
    if (several) {
        box.addButton(QMessageBox::YesToAll)
            ->setText(
                QCoreApplication::translate("MainWindow", "Overwrite all"));
        box.addButton(QMessageBox::NoToAll)
            ->setText(QCoreApplication::translate("MainWindow", "Skip all"));
    }
    box.setDefaultButton(QMessageBox::No);
    box.setEscapeButton(QMessageBox::No);
    return box.exec();
}
} // namespace

QVector<LocalFsPair> buildLocalDestinationPairsWithOverwritePrompt(
    QWidget *parent, const QVector<QFileInfo> &sources,
    const QDir &destinationDir, int *skippedCount) {
    enum class OverwritePolicy { Ask, OverwriteFiles, OverwriteAll, SkipAll };
    OverwritePolicy policy = OverwritePolicy::Ask;

    int skipped = 0;
    QVector<LocalFsPair> pairs;
    pairs.reserve(sources.size());
    // Two sources can have one target. The second must not replace the copy of
    // the first.
    QSet<QString> replaced;

    for (const QFileInfo &sourceInfo : sources) {
        const QString targetPath =
            destinationDir.filePath(sourceInfo.fileName());
        // A whole disk has no name, and would replace the destination folder
        // itself. What is already in that folder would replace itself.
        if (sourceInfo.fileName().isEmpty() ||
            isSameEntry(sourceInfo.absoluteFilePath(), targetPath)) {
            ++skipped;
            continue;
        }
        const QFileInfo targetInfo(targetPath);
        const QString existing = storedLocalName(targetInfo);
        const bool replace =
            localEntryExists(targetPath) && !replaced.contains(existing);
        if (replace) {
            // The copy replaces a folder whole, so its own files go. An
            // "Overwrite all" given for a file does not cover that.
            const bool folder =
                !isLocalLink(targetInfo) && isLocalFolder(targetInfo);
            if (policy == OverwritePolicy::Ask ||
                (folder && policy == OverwritePolicy::OverwriteFiles)) {
                const QString text =
                    folder ? QCoreApplication::translate(
                                 "MainWindow",
                                 "The folder “%1” already exists at "
                                 "destination.\nOverwriting replaces it, and "
                                 "deletes the files that only it holds.")
                           : QCoreApplication::translate(
                                 "MainWindow",
                                 "“%1” already exists at destination.");
                const int decision =
                    askToOverwrite(parent, text.arg(sourceInfo.fileName()),
                                   sources.size() > 1);
                if (decision == QMessageBox::YesToAll)
                    policy = folder ? OverwritePolicy::OverwriteAll
                                    : OverwritePolicy::OverwriteFiles;
                else if (decision == QMessageBox::NoToAll)
                    policy = OverwritePolicy::SkipAll;

                if (decision == QMessageBox::No ||
                    policy == OverwritePolicy::SkipAll) {
                    ++skipped;
                    continue;
                }
            } else if (policy == OverwritePolicy::SkipAll) {
                ++skipped;
                continue;
            }
        }
        if (replace)
            replaced.insert(existing);
        pairs.push_back({sourceInfo.absoluteFilePath(), targetPath, replace});
    }

    if (skippedCount)
        *skippedCount = skipped;
    return pairs;
}
