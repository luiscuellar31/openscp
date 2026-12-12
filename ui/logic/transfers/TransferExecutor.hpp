// Performs one transfer attempt without owning queue or scheduling state.
#pragma once

#include "logic/transfers/TransferTypes.hpp"

#include <functional>
#include <memory>
#include <string>

namespace openscp {
class RemoteClient;
}

class TransferExecutor final {
    public:
    struct Callbacks {
        std::function<bool()> shouldCancel;
        std::function<bool(quint64 bytes)> acquireGlobalBandwidth;
        std::function<int()> taskSpeedLimitKBps;
        // Once a download has its name, before it gets its source's date,
        // which any later write would replace.
        std::function<void()> downloaded;
        std::function<void(std::size_t done, std::size_t total,
                           double measuredKBps, int etaSeconds,
                           bool publishNow)>
            progress;
    };

    [[nodiscard]] static bool
    run(TransferTask &task,
        const std::shared_ptr<openscp::RemoteClient> &remoteClient, bool resume,
        std::string &error, const Callbacks &callbacks);

    // afterEarlierRun: the transfer ended in another run, so the remote source
    // may be another file by now.
    [[nodiscard]] static bool
    runPostAction(TransferTask &task,
                  const std::shared_ptr<openscp::RemoteClient> &remoteClient,
                  bool afterEarlierRun, std::string &error);
};
