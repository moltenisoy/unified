#include "FrameMailboxModel.h"

#include <algorithm>

namespace stage {

FrameMailboxState::FrameMailboxState(size_t slot_count)
    : slots_(std::clamp<size_t>(slot_count, 2, 3)) {}

std::optional<size_t> FrameMailboxState::try_begin_write() {
    if (!accepting_writes_) return std::nullopt;
    for (size_t index = 0; index < slots_.size(); ++index) {
        Slot& slot = slots_[index];
        if (index == latest_slot_ ||
            slot.writing ||
            slot.gpu_in_flight ||
            slot.leases != 0) {
            continue;
        }
        slot.writing = true;
        return index;
    }
    return std::nullopt;
}

void FrameMailboxState::cancel_write(size_t slot) {
    if (slot < slots_.size()) slots_[slot].writing = false;
}

bool FrameMailboxState::publish(size_t slot, uint64_t generation) {
    if (!accepting_writes_ ||
        slot >= slots_.size() ||
        !slots_[slot].writing ||
        generation <= latest_generation_) {
        if (slot < slots_.size()) slots_[slot].writing = false;
        return false;
    }
    Slot& target = slots_[slot];
    target.writing = false;
    target.generation = generation;
    latest_slot_ = slot;
    latest_generation_ = generation;
    return true;
}

std::optional<size_t> FrameMailboxState::acquire_latest(
    uint64_t after_generation) {
    if (latest_slot_ >= slots_.size() ||
        latest_generation_ <= after_generation) {
        return std::nullopt;
    }
    Slot& slot = slots_[latest_slot_];
    if (slot.writing || slot.generation != latest_generation_) {
        return std::nullopt;
    }
    ++slot.leases;
    return latest_slot_;
}

void FrameMailboxState::release_read(
    size_t slot, bool gpu_in_flight) {
    if (slot >= slots_.size()) return;
    Slot& target = slots_[slot];
    if (target.leases != 0) --target.leases;
    if (gpu_in_flight) target.gpu_in_flight = true;
}

void FrameMailboxState::mark_gpu_complete(size_t slot) {
    if (slot < slots_.size()) slots_[slot].gpu_in_flight = false;
}

void FrameMailboxState::retire() {
    accepting_writes_ = false;
    for (Slot& slot : slots_) slot.writing = false;
}

bool FrameMailboxState::slot_leased(size_t slot) const {
    return slot < slots_.size() && slots_[slot].leases != 0;
}

bool FrameMailboxState::slot_in_flight(size_t slot) const {
    return slot < slots_.size() && slots_[slot].gpu_in_flight;
}

bool CoalescedSignal::request() {
    bool expected = false;
    return pending_.compare_exchange_strong(
        expected, true, std::memory_order_acq_rel);
}

void CoalescedSignal::acknowledge() {
    pending_.store(false, std::memory_order_release);
}

void LiveFrameGate::activate(
    uint64_t session_id,
    uint64_t graphics_generation) {
    session_id_ = session_id;
    capture_epoch_ = 0;
    graphics_generation_ = graphics_generation;
    consumed_generation_ = 0;
}

void LiveFrameGate::reset() {
    session_id_ = 0;
    capture_epoch_ = 0;
    graphics_generation_ = 0;
    consumed_generation_ = 0;
}

bool LiveFrameGate::accepts(
    const FrameIdentity& identity) const {
    if (session_id_ == 0 ||
        identity.session_id != session_id_ ||
        identity.graphics_generation !=
            graphics_generation_ ||
        identity.frame_generation <=
            consumed_generation_) {
        return false;
    }
    return capture_epoch_ == 0 ||
           identity.capture_epoch >= capture_epoch_;
}

bool LiveFrameGate::matches_current(
    const FrameIdentity& identity) const {
    return session_id_ != 0 &&
           capture_epoch_ != 0 &&
           consumed_generation_ != 0 &&
           identity.session_id == session_id_ &&
           identity.capture_epoch == capture_epoch_ &&
           identity.graphics_generation == graphics_generation_ &&
           identity.frame_generation == consumed_generation_;
}

void LiveFrameGate::mark_consumed(
    const FrameIdentity& identity) {
    if (!accepts(identity)) return;
    capture_epoch_ = identity.capture_epoch;
    consumed_generation_ = identity.frame_generation;
}

uint32_t CaptureRecoveryState::next_retry_delay_ms() {
    const uint32_t shift = (std::min)(retry_attempts_, 4u);
    const uint32_t delay = (std::min)(
        kMaximumRetryDelayMs,
        kBaseRetryDelayMs << shift);
    if (retry_attempts_ < 5) ++retry_attempts_;
    waiting_for_first_frame_ = false;
    capture_started_ms_ = 0;
    return delay;
}

void CaptureRecoveryState::mark_capture_started(uint64_t now_ms) {
    capture_started_ms_ = now_ms;
    waiting_for_first_frame_ = true;
}

void CaptureRecoveryState::mark_capture_stopped() {
    capture_started_ms_ = 0;
    waiting_for_first_frame_ = false;
}

void CaptureRecoveryState::mark_frame_ready() {
    reset();
}

void CaptureRecoveryState::reset() {
    retry_attempts_ = 0;
    capture_started_ms_ = 0;
    waiting_for_first_frame_ = false;
}

bool CaptureRecoveryState::first_frame_expired(
    uint64_t now_ms) const {
    return waiting_for_first_frame_ &&
           now_ms >= capture_started_ms_ &&
           now_ms - capture_started_ms_ >= kFirstFrameTimeoutMs;
}

bool WriterGate::try_enter() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!accepting_) return false;
    ++active_writers_;
    return true;
}

void WriterGate::leave() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_writers_ == 0) return;
    --active_writers_;
    if (active_writers_ == 0) idle_.notify_all();
}

bool WriterGate::close_and_wait(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    accepting_ = false;
    return idle_.wait_for(
        lock, timeout, [this] { return active_writers_ == 0; });
}

void WriterGate::close_and_wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    accepting_ = false;
    idle_.wait(lock, [this] { return active_writers_ == 0; });
}

void WriterGate::reopen() {
    std::lock_guard<std::mutex> lock(mutex_);
    accepting_ = true;
}

size_t WriterGate::active_writers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_writers_;
}

}
