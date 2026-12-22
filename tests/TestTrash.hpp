#pragma once

#include "logic/common/MainWindowSharedUtils.hpp"

#include <QDir>
#include <QFileInfo>
#include <QStringList>

namespace openscp::testsupport {

// The Trash of a test program, whose main() sets it before anything else, so
// that no failure can fill the real one. It takes entries into `folder`, or
// none while that is empty, as on a disk without a Trash.
struct TestTrash {
    static inline QString folder;
    static inline QStringList asked;

    static bool take(const QString &path) {
        asked.push_back(path);
        return !folder.isEmpty() &&
               renameLocalEntry(
                   path, QDir(folder).filePath(QFileInfo(path).fileName())) ==
                   LocalRenameResult::Moved;
    }

    static void reset(const QString &newFolder = {}) {
        folder = newFolder;
        asked.clear();
    }
};

} // namespace openscp::testsupport
