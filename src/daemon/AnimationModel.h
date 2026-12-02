#pragma once

#include <cstdint>

namespace stage {

enum class AnimationEasing {
    Linear,
    SmoothStep,
    EaseOutQuad,
};

struct AnimationSample {
    double value = 0.0;
    double progress = 1.0;
    bool complete = true;
};

double advance_towards_elapsed(
    double current,
    double target,
    double units_per_second,
    uint64_t elapsed_ms);

class ScalarAnimation {
public:
    void start(double from,
               double to,
               uint64_t start_ms,
               uint64_t duration_ms,
               AnimationEasing easing);
    void cancel(double value);

    AnimationSample sample(uint64_t now_ms) const;
    bool active() const { return active_; }
    double target() const { return to_; }

private:
    double from_ = 0.0;
    double to_ = 0.0;
    uint64_t start_ms_ = 0;
    uint64_t duration_ms_ = 0;
    AnimationEasing easing_ = AnimationEasing::Linear;
    bool active_ = false;
};

struct AnimationRect {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
};

struct RectAnimationSample {
    AnimationRect rect{};
    double progress = 1.0;
    bool complete = true;
};

class RectAnimation {
public:
    void start(const AnimationRect& from,
               const AnimationRect& to,
               uint64_t start_ms,
               uint64_t duration_ms,
               AnimationEasing easing);
    void cancel(const AnimationRect& value);

    RectAnimationSample sample(uint64_t now_ms) const;
    bool active() const { return progress_.active(); }
    const AnimationRect& target() const { return to_; }

private:
    AnimationRect from_{};
    AnimationRect to_{};
    ScalarAnimation progress_{};
};

struct ResizeDecision {
    bool resize_required = false;
    uint32_t width = 0;
    uint32_t height = 0;
};


class DeferredResizeState {
public:
    void set_resource_size(uint32_t width, uint32_t height);
    void begin_transition();
    void observe_visual_size(uint32_t width, uint32_t height);
    ResizeDecision settle();
    void cancel();

    bool transition_active() const { return transition_active_; }
    uint32_t resource_width() const { return resource_width_; }
    uint32_t resource_height() const { return resource_height_; }

private:
    uint32_t resource_width_ = 0;
    uint32_t resource_height_ = 0;
    uint32_t pending_width_ = 0;
    uint32_t pending_height_ = 0;
    bool transition_active_ = false;
};

}
