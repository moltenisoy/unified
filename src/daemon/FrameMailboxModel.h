#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace stage {

struct FrameIdentity {
    uint64_t session_id = 0;
    uint64_t capture_epoch = 0;
    uint64_t graphics_generation = 0;
    uint64_t frame_generation = 0;
    size_t slot_index = 0;
};

class FrameMailboxState {
public:
    explicit FrameMailboxState(size_t slot_count = 3);

    // Locking contract: the mailbox state is always guarded by the epoch
    // mutex (WgcMailboxEpoch).  Callers (WgcCaptureSession) hold that mutex
    // for the whole read-modify-write sequence; these methods are not
    // thread-safe on their own.
    std::optional<size_t> try_begin_write();
    void cancel_write(size_t slot);
    bool publish(size_t slot, uint64_t generation);
    std::optional<size_t> acquire_latest(uint64_t after_generation);
    void release_read(size_t slot, bool gpu_in_flight);
    void mark_gpu_complete(size_t slot);
    void retire();

    uint64_t latest_generation() const { return latest_generation_; }
    size_t slot_count() const { return slots_.size(); }
    bool slot_leased(size_t slot) const;
    // Consulta de estado de slot: la consume el ciclo de vida del epoch en
    // WgcCaptureSession y Plan1CoreTests la ejercita de forma directa; la
    // ruta de frames del daemon la usa a traves de acquire_latest_frame.
    bool slot_in_flight(size_t slot) const;

private:
    struct Slot {
        bool writing = false;
        bool gpu_in_flight = false;
        uint32_t leases = 0;
        uint64_t generation = 0;
    };

    std::vector<Slot> slots_;
    size_t latest_slot_ = static_cast<size_t>(-1);
    uint64_t latest_generation_ = 0;
    bool accepting_writes_ = true;
};

class CoalescedSignal {
public:
    bool request();
    void acknowledge();
    bool pending() const {
        return pending_.load(std::memory_order_acquire);
    }

private:
    std::atomic_bool pending_{false};
};

class LiveFrameGate {
public:
    void activate(
        uint64_t session_id,
        uint64_t graphics_generation);
    void reset();
    bool accepts(const FrameIdentity& identity) const;
    bool matches_current(const FrameIdentity& identity) const;
    void mark_consumed(const FrameIdentity& identity);
    uint64_t consumed_generation() const {
        return consumed_generation_;
    }

private:
    uint64_t session_id_ = 0;
    uint64_t capture_epoch_ = 0;
    uint64_t graphics_generation_ = 0;
    uint64_t consumed_generation_ = 0;
};

class CaptureRecoveryState {
public:
    static constexpr uint32_t kBaseRetryDelayMs = 250;
    static constexpr uint32_t kMaximumRetryDelayMs = 4000;
    static constexpr uint32_t kFirstFrameTimeoutMs = 2000;
    static constexpr uint32_t kRenderRetryDelayMs = 500;

    uint32_t next_retry_delay_ms();
    void mark_capture_started(uint64_t now_ms);
    void mark_capture_stopped();
    void mark_frame_ready();
    void reset();

    bool waiting_for_first_frame() const {
        return waiting_for_first_frame_;
    }
    bool first_frame_expired(uint64_t now_ms) const;
    uint32_t retry_attempts() const { return retry_attempts_; }

private:
    uint32_t retry_attempts_ = 0;
    uint64_t capture_started_ms_ = 0;
    bool waiting_for_first_frame_ = false;
};


class WriterGate {
public:
    bool try_enter();
    void leave();
    // Closes the gate and waits until every active writer has gone.  With a
    // zero timeout this is a single poll instead of a blocking wait; callers
    // use it between stop bookkeeping phases where writers can never be
    // in-flight.
    bool close_and_wait(std::chrono::milliseconds timeout);
    void close_and_wait();
    void reopen();
    size_t active_writers() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable idle_;
    size_t active_writers_ = 0;
    bool accepting_ = true;
};

}
