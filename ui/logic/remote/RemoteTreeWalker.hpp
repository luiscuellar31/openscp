// Shared, cancelable depth-first traversal for remote directory trees.
#pragma once

#include "openscp/RemoteClient.hpp"

#include <QString>

#include <chrono>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>

class RemoteTreeWalker {
    public:
    // Opens another connection to the walked session, or returns null with
    // an error. Called from helper threads, and stopped when the walk ends.
    using ConnectionFactory =
        std::function<std::unique_ptr<openscp::RemoteClient>(std::stop_token,
                                                             std::string &)>;

    enum class Control {
        Continue,
        // From onEnterDirectory, leaves that directory out.
        SkipDirectory,
        Abort,
    };

    enum class DepthPolicy {
        StopBeforeLimit,
        IncludeLimit,
    };

    struct Options {
        bool includeHidden = true;
        bool skipSymlinks = true;
        // Asks about each folder, the root too, before entering it, and skips
        // those that are a link. For walks that change what they find, as
        // nobody chose what such a link leads to.
        bool skipLinksShownAsFolders = false;
        int maxDepth = 32;
        DepthPolicy depthPolicy = DepthPolicy::StopBeforeLimit;

        // A walk that is still running after parallelDelay may list
        // directories on up to maxListingConnections extra connections.
        // Callbacks keep running on the calling thread and a directory is
        // still reported before its contents, but siblings are no longer
        // visited depth first. Walks with onEnterDirectory or
        // onLeaveDirectory rely on that order and always run serially.
        ConnectionFactory openListingConnection;
        int maxListingConnections = 0;
        std::chrono::milliseconds parallelDelay{1000};
    };

    struct Entry {
        QString path;
        QString relativePath;
        openscp::FileInfo info;
        int depth = 0;
        bool isSymlink = false;
        bool isRoot = false;
    };

    struct Statistics {
        quint64 entriesSeen = 0;
        quint64 directoriesListed = 0;
        quint64 skippedSymlinks = 0;
        quint64 depthLimits = 0;
        quint64 invalidNames = 0;
        quint64 unknownSizes = 0;
    };

    struct Result {
        bool completed = false;
        bool canceled = false;
        bool aborted = false;
        Statistics statistics;
    };

    struct Callbacks {
        // May block while paused. False requests cooperative cancellation.
        std::function<bool()> waitUntilReady;
        std::function<Control(const Entry &)> onEnterDirectory;
        std::function<Control(const Entry &)> onDirectoryListed;
        std::function<Control(const Entry &)> onEntry;
        std::function<Control(const Entry &)> onLeaveDirectory;
        std::function<Control(const Entry &, const std::string &)> onListError;
        std::function<Control(const Entry &, const openscp::FileInfo &)>
            onInvalidName;
        std::function<Control(const Entry &)> onSkippedSymlink;
        std::function<Control(const Entry &)> onDepthLimit;
    };

    explicit RemoteTreeWalker(openscp::RemoteClient &client);

    [[nodiscard]] Result walk(const QString &rootPath, const Options &options,
                              const Callbacks &callbacks) const;

    private:
    Result walkSerial(Entry root, const Options &options,
                      const Callbacks &callbacks) const;
    Result walkParallel(Entry root, const Options &options,
                        const Callbacks &callbacks) const;

    openscp::RemoteClient &client_;
};
