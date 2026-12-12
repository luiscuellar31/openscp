// Measures the speed that a transfer shows.
#pragma once

#include <chrono>
#include <cstddef>

// The speed over about a second. One report alone says little: data moves in
// bursts, with a wait for the server between them.
class SpeedMeter {
    public:
    using TimePoint = std::chrono::steady_clock::time_point;

    explicit SpeedMeter(TimePoint now) : windowStart_(now) {}

    void restart(std::size_t completedBytes, TimePoint now) {
        windowStart_ = now;
        windowBytes_ = completedBytes;
    }

    // The speed in KiB/s once completedBytes have moved in total.
    double update(std::size_t completedBytes, TimePoint now) {
        constexpr double kWindowSeconds = 1.0;
        constexpr double kBytesPerKiB = 1024.0;
        const double seconds =
            std::chrono::duration<double>(now - windowStart_).count();
        const bool windowFull = seconds >= kWindowSeconds;
        // The first window shows what it has measured so far.
        if (completedBytes > windowBytes_ && seconds > 0.000001 &&
            (windowFull || !measured_)) {
            speedKBps_ =
                double(completedBytes - windowBytes_) / kBytesPerKiB / seconds;
        }
        if (windowFull || completedBytes < windowBytes_) {
            measured_ = measured_ || windowFull;
            restart(completedBytes, now);
        }
        return speedKBps_;
    }

    private:
    TimePoint windowStart_;
    std::size_t windowBytes_ = 0;
    bool measured_ = false;
    double speedKBps_ = 0.0;
};
