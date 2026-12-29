#pragma once
#include <rbxl/format.hpp>
#include <rbxl/result.hpp>
#include <atomic>
#include <cstddef>
#include <functional>
#include <thread>

namespace rbxl {

// One load's use of LoadOptions: runs loops through the caller's parallel-for
// and carries the caller's wish to stop to every thread. Must be made on the
// thread that called the load, the only one that calls `progress`.
class LoadControl {
public:
    explicit LoadControl(const LoadOptions& options) : options_(options) {}

    // Everything reported from here on fills the stretch [begin, end] of the
    // whole load.
    void setRange(float begin, float end) { begin_ = begin; end_ = end; }

    // Reports the done part of the current stretch, 0 to 1. Returns false once
    // the load should stop. Other threads may call it and only learn that.
    bool step(double done) {
        if (stopped()) return false;
        if (options_.progress && std::this_thread::get_id() == owner_) {
            const float at = begin_ + (end_ - begin_) * static_cast<float>(done);
            if (at > highest_) highest_ = at;
            if (!options_.progress(highest_)) stopped_.store(true, std::memory_order_relaxed);
        }
        return !stopped();
    }

    bool stopped() const { return stopped_.load(std::memory_order_relaxed); }

    static Error stoppedError() {
        return makeError(ErrorCode::Stopped, "the load was stopped by its progress callback");
    }

    // Calls `body(index)` for every index below `count`, side by side when the
    // caller gave a parallel-for. Bodies must be independent. After a stop the
    // rest is skipped, so check stopped() before using what they made.
    template <typename Body>
    void forEach(std::size_t count, const Body& body) const {
        const auto range = [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end && !stopped(); ++i) body(i);
        };
        if (options_.parallelFor && count > 1) {
            options_.parallelFor(count, range);
        } else {
            range(0, count);
        }
    }

private:
    const LoadOptions& options_;
    const std::thread::id owner_ = std::this_thread::get_id();
    float begin_ = 0.0f, end_ = 1.0f, highest_ = 0.0f;
    std::atomic<bool> stopped_{false};
};

}  // namespace rbxl
