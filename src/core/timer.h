#pragma once

#include <cstdint>

namespace garadget {

// Rollover-safe monotonic millisecond timer (uses unsigned subtraction: now - start >= duration).
class Timer {
public:
    Timer() = default;
    explicit Timer(uint32_t durationMs) : durationMs_(durationMs) {}

    void setDuration(uint32_t durationMs) { durationMs_ = durationMs; }
    uint32_t duration() const { return durationMs_; }

    void start(uint32_t nowMs) {
        if (durationMs_ == 0) {
            running_ = false;
            return;
        }
        startMs_ = nowMs;
        running_ = true;
    }

    void start(uint32_t nowMs, uint32_t durationMs) {
        durationMs_ = durationMs;
        start(nowMs);
    }

    void stop() { running_ = false; }

    bool isRunning() const { return running_; }

    // Returns true once when the timer transitions from running to expired.
    bool expired(uint32_t nowMs) {
        if (!running_) {
            return false;
        }
        if (static_cast<uint32_t>(nowMs - startMs_) >= durationMs_) {
            running_ = false;
            return true;
        }
        return false;
    }

    uint32_t remaining(uint32_t nowMs) const {
        if (!running_) {
            return 0;
        }
        uint32_t elapsed = static_cast<uint32_t>(nowMs - startMs_);
        return (elapsed >= durationMs_) ? 0 : (durationMs_ - elapsed);
    }

private:
    uint32_t startMs_ = 0;
    uint32_t durationMs_ = 0;
    bool running_ = false;
};

// Extends 32-bit millis() into a 64-bit monotonic millisecond clock across 49.7-day wraparounds.
// Ignores minor backward jitter so slightly older timestamps never trigger a false +49.7-day jump.
class MonotonicMillis {
public:
    uint64_t reset(uint32_t now32) {
        high_ = 0;
        last32_ = now32;
        initialized_ = true;
        return now32;
    }

    uint64_t update(uint32_t now32) {
        if (!initialized_) {
            initialized_ = true;
            last32_ = now32;
            return now32;
        }
        uint32_t delta = static_cast<uint32_t>(now32 - last32_);
        if (delta < 0x80000000u) {
            if (now32 < last32_) {
                high_ += (1ULL << 32);
            }
            last32_ = now32;
        }
        return high_ | last32_;
    }

    uint64_t peek(uint32_t now32) const {
        if (!initialized_) {
            return now32;
        }
        uint32_t delta = static_cast<uint32_t>(now32 - last32_);
        if (delta < 0x80000000u) {
            uint64_t h = high_ + ((now32 < last32_) ? (1ULL << 32) : 0ULL);
            return h | now32;
        }
        return high_ | last32_;
    }

private:
    uint64_t high_ = 0;
    uint32_t last32_ = 0;
    bool initialized_ = false;
};

} // namespace garadget
