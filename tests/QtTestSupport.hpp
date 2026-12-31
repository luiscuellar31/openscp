#pragma once

#include <QCoreApplication>
#include <QEventLoop>
#include <QSettings>
#include <QTemporaryDir>
#include <QThreadPool>

#include <chrono>
#include <functional>
#include <stdexcept>
#include <thread>

namespace openscp::testsupport {

// The folder of a test, which ends when it has none: every path that it builds
// would otherwise lead to the folder where the program started.
class TemporaryDir final : public QTemporaryDir {
    public:
    TemporaryDir() { requireFolder(); }
    explicit TemporaryDir(const QString &templatePath)
        : QTemporaryDir(templatePath) {
        requireFolder();
    }

    private:
    void requireFolder() const {
        if (!isValid())
            throw std::runtime_error("no temporary folder: " +
                                     errorString().toStdString());
    }
};

class IsolatedSettings final {
    public:
    IsolatedSettings() {
        if (!directory_.isValid())
            return;
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                           directory_.path());
    }

    bool isValid() const { return directory_.isValid(); }
    QString path() const { return directory_.path(); }

    private:
    QTemporaryDir directory_;
};

inline bool
waitUntil(const std::function<bool()> &predicate,
          std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents();
        if (predicate())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    QCoreApplication::processEvents();
    return predicate();
}

inline void flushUiEvents(int passes = 5) {
    for (int pass = 0; pass < passes; ++pass)
        QCoreApplication::processEvents(QEventLoop::AllEvents);
}

inline void drainThreadPool(int timeoutMs = 2000) {
    if (auto *pool = QThreadPool::globalInstance()) {
        pool->waitForDone(timeoutMs);
    }
}

} // namespace openscp::testsupport
