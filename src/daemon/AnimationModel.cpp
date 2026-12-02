#include "AnimationModel.h"

#include <algorithm>
#include <cmath>

namespace stage {

namespace {

double finite_or(double value, double fallback) {
    return std::isfinite(value) ? value : fallback;
}

double apply_easing(double progress, AnimationEasing easing) {
    progress = std::clamp(progress, 0.0, 1.0);
    switch (easing) {
    case AnimationEasing::SmoothStep:
        return progress * progress * (3.0 - 2.0 * progress);
    case AnimationEasing::EaseOutQuad: {
        const double remaining = 1.0 - progress;
        return 1.0 - remaining * remaining;
    }
    case AnimationEasing::Linear:
    default:
        return progress;
    }
}

double interpolate(double from, double to, double progress) {
    return from + (to - from) * progress;
}

}

double advance_towards_elapsed(
    double current,
    double target,
    double units_per_second,
    uint64_t elapsed_ms) {
    current = finite_or(current, 0.0);
    target = finite_or(target, current);
    units_per_second = finite_or(units_per_second, 0.0);
    if (units_per_second <= 0.0 || elapsed_ms == 0) return current;

    const double remaining = target - current;
    const double maximum_advance =
        units_per_second * static_cast<double>(elapsed_ms) / 1000.0;
    if (!std::isfinite(maximum_advance) ||
        std::abs(remaining) <= maximum_advance) {
        return target;
    }
    return current + std::copysign(maximum_advance, remaining);
}

void ScalarAnimation::start(
    double from,
    double to,
    uint64_t start_ms,
    uint64_t duration_ms,
    AnimationEasing easing) {
    from_ = finite_or(from, 0.0);
    to_ = finite_or(to, from_);
    start_ms_ = start_ms;
    duration_ms_ = duration_ms;
    easing_ = easing;
    active_ = from_ != to_ && duration_ms_ != 0;
}

void ScalarAnimation::cancel(double value) {
    from_ = to_ = finite_or(value, 0.0);
    duration_ms_ = 0;
    active_ = false;
}

AnimationSample ScalarAnimation::sample(uint64_t now_ms) const {
    if (!active_) return {to_, 1.0, true};

    const uint64_t elapsed =
        now_ms >= start_ms_ ? now_ms - start_ms_ : 0;
    const double raw = duration_ms_ == 0
        ? 1.0
        : static_cast<double>(elapsed) /
              static_cast<double>(duration_ms_);
    const double progress = std::clamp(raw, 0.0, 1.0);
    const double eased = apply_easing(progress, easing_);
    return {
        interpolate(from_, to_, eased),
        progress,
        progress >= 1.0,
    };
}

void RectAnimation::start(
    const AnimationRect& from,
    const AnimationRect& to,
    uint64_t start_ms,
    uint64_t duration_ms,
    AnimationEasing easing) {
    from_ = from;
    to_ = to;
    progress_.start(0.0, 1.0, start_ms, duration_ms, easing);
}

void RectAnimation::cancel(const AnimationRect& value) {
    from_ = to_ = value;
    progress_.cancel(1.0);
}

RectAnimationSample RectAnimation::sample(uint64_t now_ms) const {
    const AnimationSample progress = progress_.sample(now_ms);
    return {
        {
            interpolate(from_.left, to_.left, progress.value),
            interpolate(from_.top, to_.top, progress.value),
            interpolate(from_.right, to_.right, progress.value),
            interpolate(from_.bottom, to_.bottom, progress.value),
        },
        progress.progress,
        progress.complete,
    };
}

void DeferredResizeState::set_resource_size(
    uint32_t width, uint32_t height) {
    resource_width_ = std::max(1u, width);
    resource_height_ = std::max(1u, height);
    if (!transition_active_) {
        pending_width_ = resource_width_;
        pending_height_ = resource_height_;
    }
}

void DeferredResizeState::begin_transition() {
    transition_active_ = true;
    pending_width_ = std::max(1u, resource_width_);
    pending_height_ = std::max(1u, resource_height_);
}

void DeferredResizeState::observe_visual_size(
    uint32_t width, uint32_t height) {
    pending_width_ = std::max(1u, width);
    pending_height_ = std::max(1u, height);
}

ResizeDecision DeferredResizeState::settle() {
    const uint32_t final_width = std::max(1u, pending_width_);
    const uint32_t final_height = std::max(1u, pending_height_);
    const bool changed =
        final_width != resource_width_ ||
        final_height != resource_height_;
    transition_active_ = false;
    if (changed) {
        resource_width_ = final_width;
        resource_height_ = final_height;
    }
    return {changed, final_width, final_height};
}

void DeferredResizeState::cancel() {
    transition_active_ = false;
    pending_width_ = resource_width_;
    pending_height_ = resource_height_;
}

}
