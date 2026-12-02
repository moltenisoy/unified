#include "AutoModeController.h"
#include "GraphicsDevice.h"
#include "common/Win32Util.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>
#include <windows.h>

namespace stage {

namespace {
constexpr double kMinRatio = 0.55;
constexpr double kMaxRatio = 1.80;
constexpr int kMinPx = 16;


struct PropSize { int w; int h; };

PropSize constrained_thumb_size(double width, double height) {
    if (!std::isfinite(width) || !std::isfinite(height) ||
        width <= 0.0 || height <= 0.0) {
        return {kMinPx, kMinPx};
    }

    const double smallest = (std::min)(width, height);
    if (smallest < static_cast<double>(kMinPx)) {
        const double fit =
            static_cast<double>(kMinPx) / smallest;
        width *= fit;
        height *= fit;
    }

    const double largest = (std::max)(width, height);
    if (largest > static_cast<double>(kThumbnailSizeMax)) {
        const double fit =
            static_cast<double>(kThumbnailSizeMax) / largest;
        width *= fit;
        height *= fit;
    }

    if (!std::isfinite(width) || !std::isfinite(height)) {
        return {kMinPx, kMinPx};
    }

    return {
        (std::clamp)(static_cast<int>(std::lround(width)),
                     kMinPx, kThumbnailSizeMax),
        (std::clamp)(static_cast<int>(std::lround(height)),
                     kMinPx, kThumbnailSizeMax)
    };
}

PropSize proportional_thumb_size(SIZE src_size_i, double s_ref,
                                 int nominal_size) {
    double s_i;
    if (src_size_i.cx > 0 && src_size_i.cy > 0) {
        s_i = std::sqrt((double)src_size_i.cx * (double)src_size_i.cy);
    } else {
        s_i = s_ref;
    }
    if (s_ref < 1.0) s_ref = 1.0;

    double ratio = s_i / s_ref;
    if (ratio < kMinRatio) ratio = kMinRatio;
    if (ratio > kMaxRatio) ratio = kMaxRatio;

    double src_ar = (src_size_i.cx > 0 && src_size_i.cy > 0)
        ? (double)src_size_i.cx / (double)src_size_i.cy
        : (16.0 / 9.0);
    if (src_ar < 0.1) src_ar = 0.1;
    if (src_ar > 10.0) src_ar = 10.0;


    nominal_size = (std::clamp)(
        nominal_size, kThumbnailSizeMin, kThumbnailSizeMax);
    double a_obj = (double)nominal_size * (double)nominal_size *
                   (9.0 / 16.0) * ratio;
    double h = std::sqrt(a_obj / src_ar);
    double w = h * src_ar;
    return constrained_thumb_size(w, h);
}

inline double linear_size(SIZE s) {
    if (s.cx <= 0 || s.cy <= 0) return 0.0;
    return std::sqrt((double)s.cx * (double)s.cy);
}

double median_of(std::vector<double> v) {
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](double x) {
                               return !std::isfinite(x) || x <= 0.0;
                           }),
            v.end());
    if (v.empty()) return 1.0;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return (n % 2) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) * 0.5;
}


inline double wrap_delta(double x, int n) {
    if (n <= 0 || !std::isfinite(x)) return 0.0;
    double nf = (double)n;
    x = std::fmod(x, nf);
    if (x < -nf * 0.5)  x += nf;
    if (x >=  nf * 0.5) x -= nf;
    return x;
}


inline double normalize_circular_position(double x, int n) {
    if (n <= 0 || !std::isfinite(x)) return 0.0;
    const double nf = static_cast<double>(n);
    x = std::fmod(x, nf);
    if (x < 0.0) x += nf;
    return x;
}

int bounded_layout_coordinate(double value, int extent) {
    if (!std::isfinite(value)) return 0;
    const double low = static_cast<double>(std::numeric_limits<int>::min()) +
                       static_cast<double>(extent);
    const double high = static_cast<double>(std::numeric_limits<int>::max()) -
                        static_cast<double>(extent);
    return static_cast<int>(std::lround((std::clamp)(value, low, high)));
}

double smoothstep01(double value) {
    const double phase = std::clamp(value, 0.0, 1.0);
    return phase * phase * (3.0 - 2.0 * phase);
}

double classic_zoom_scale(
    ClassicZoomMode mode,
    double signed_distance,
    double zoom_factor) {
    const double distance = std::abs(signed_distance);
    const double zoom_in = (std::max)(1.0, zoom_factor);
    switch (mode) {
    case ClassicZoomMode::None:
        return 1.0;
    case ClassicZoomMode::CenterOnly:
        // At rest only the selected card is enlarged.  During a scroll the
        // smooth transfer avoids a one-frame jump between adjacent cards.
        return 1.0 + (zoom_in - 1.0) * smoothstep01(1.0 - distance);
    case ClassicZoomMode::Spherical: {
        // Orthographic projection of an invisible hemisphere whose pole is
        // the selected card.  Every visible slot gets a proportional scale:
        // the middle moves forward (zoom in) while the flanks recede (zoom
        // out), instead of applying one flat scale to the entire column.
        constexpr double kSphereRadiusInSlots = 4.0;
        const double radial = std::clamp(
            distance / kSphereRadiusInSlots, 0.0, 1.0);
        const double hemisphere_depth = std::sqrt(
            (std::max)(0.0, 1.0 - radial * radial));
        const double zoom_out = std::clamp(
            1.0 / std::sqrt(zoom_in), 0.55, 1.0);
        return zoom_out + (zoom_in - zoom_out) * hemisphere_depth;
    }
    }
    return 1.0;
}

}

void AutoModeController::scroll(int wheel_delta) {
    if (immersive_mode()) {
        if (immersive_ && wheel_delta != 0) {
            immersive_->navigate(wheel_delta > 0 ? -1 : 1);
        }
        return;
    }
    const std::vector<ThumbnailWindow*> ordered = ordered_thumbs();
    const int n = static_cast<int>(ordered.size());
    if (n <= 1 || wheel_delta == 0) return;

    const double notches = static_cast<double>(wheel_delta) / WHEEL_DELTA;
    const double step = static_cast<double>(cfg_.carousel.scroll_steps) /
                        WHEEL_DELTA;
    const double advance = notches * step;
    if (!std::isfinite(advance) || advance == 0.0) return;

    if (cfg_.carousel.scroll_animation == ScrollAnimationStyle::Direct ||
        cfg_.carousel.smoothness <= 0.0 || !notify_wnd_) {
        stop_scroll_animation();
        scroll_pos_ = normalize_circular_position(scroll_pos_ + advance, n);
        scroll_target_ = scroll_pos_;
        relayout_carousel();
        return;
    }

    const bool start_animation = !scroll_animating_;
    if (start_animation) {
        for (ThumbnailWindow* thumb : ordered) {
            if (thumb) thumb->cancel_layout_animation();
        }
        scroll_target_ = scroll_pos_;
        scroll_last_animation_ms_ = GetTickCount64();
        scroll_animating_ = true;
    }
    const double pending = scroll_target_ - scroll_pos_;
    // Camino más corto circular: fmod solo devolvía el delta largo (o 0,
    // que perdía la entrada de rueda).
    const double bounded_delta = wrap_delta(pending + advance, n);
    scroll_target_ = scroll_pos_ + bounded_delta;
    if (start_animation) {
        // El scroll animado mueve las tarjetas: la zona de rueda cacheada
        // deja de ser valida (se reinvalida tambien al completar, con las
        // posiciones finales).
        invalidate_scroll_zone_cache();
        ensure_animation_scheduler();
    }
}

double AutoModeController::scroll_cards_per_second() const {
    const double smoothness =
        (std::clamp)(
            cfg_.carousel.smoothness,
            kCarouselSmoothnessMin,
            kCarouselSmoothnessMax);
    if (cfg_.carousel.scroll_animation ==
        ScrollAnimationStyle::Cinematic) {
        return 7.0 / (1.0 + 2.5 * smoothness);
    }
    return 12.0 / (1.0 + 2.0 * smoothness);
}

void AutoModeController::stop_scroll_animation() {
    scroll_animating_ = false;
    scroll_last_animation_ms_ = 0;

    const int n = static_cast<int>(ordered_thumbs().size());
    if (n > 0) scroll_pos_ = normalize_circular_position(scroll_pos_, n);
    else scroll_pos_ = 0.0;
    scroll_target_ = scroll_pos_;
    stop_animation_scheduler_if_idle();
}

void AutoModeController::schedule_layout_retry() {
    layout_retry_pending_ = true;
    const UINT shift = (std::min)(layout_retry_attempts_, 3u);
    const ULONGLONG delay = (std::min)(
        500ULL,
        50ULL << shift);
    layout_retry_after_ms_ = GetTickCount64() + delay;
    ensure_animation_scheduler();
}

void AutoModeController::clear_layout_retry() {
    layout_retry_pending_ = false;
    layout_retry_attempts_ = 0;
    layout_retry_after_ms_ = 0;
}

void AutoModeController::invalidate_scroll_zone_cache() {
    scroll_zone_cache_valid_ = false;
}

bool AutoModeController::point_in_scroll_zone(POINT pt) const {
    if (!visible_) return false;
    if (immersive_mode()) {
        return immersive_ && immersive_->point_in_overlay(pt);
    }

    // El hook LL de raton consulta esta funcion por cada WM_MOUSEWHEEL del
    // sistema: la zona se cachea y solo se recalcula cuando un relayout o un
    // cambio de configuracion la invalidan.
    if (!scroll_zone_cache_valid_) {
        const int sw = (std::max)(1, GetSystemMetrics(SM_CXSCREEN));
        const int sh = (std::max)(1, GetSystemMetrics(SM_CYSCREEN));
        const RECT screen{0, 0, sw, sh};
        RECT occupied{};
        bool have_occupied = false;
        for (ThumbnailWindow* thumb : ordered_thumbs()) {
            if (!thumb || !thumb->is_visible() || !thumb->hwnd()) continue;
            RECT wr{}, clipped{};
            if (!GetWindowRect(thumb->hwnd(), &wr) ||
                !IntersectRect(&clipped, &wr, &screen)) {
                continue;
            }
            if (!have_occupied) {
                occupied = clipped;
                have_occupied = true;
            } else {
                RECT united{};
                UnionRect(&united, &occupied, &clipped);
                occupied = united;
            }
        }

        const int depth = (std::max)(1, cfg_.carousel.scroll_zone_depth_px);
        const int margin = (std::max)(0, cfg_.thumb.margin);
        const int axis_pad = (std::max)(16, cfg_.thumb.spacing);
        auto clamp_x = [sw](LONG value) {
            return (std::clamp)(static_cast<int>(value), 0, sw);
        };
        auto clamp_y = [sh](LONG value) {
            return (std::clamp)(static_cast<int>(value), 0, sh);
        };
        RECT zone{};
        switch (cfg_.carousel.edge) {
            case ScreenEdge::Left: {
                const int anchor = have_occupied
                    ? occupied.left : (std::clamp)(margin, 0, sw);
                zone = {
                    clamp_x(anchor),
                    have_occupied
                        ? clamp_y(occupied.top - axis_pad) : 0,
                    clamp_x(have_occupied
                        ? (std::max)(occupied.right,
                                     static_cast<LONG>(anchor + depth))
                        : anchor + depth),
                    have_occupied
                        ? clamp_y(occupied.bottom + axis_pad) : sh
                };
                break;
            }
            case ScreenEdge::Right: {
                const int anchor = have_occupied
                    ? occupied.right : (std::clamp)(sw - margin, 0, sw);
                zone = {
                    clamp_x(have_occupied
                        ? (std::min)(occupied.left,
                                     static_cast<LONG>(anchor - depth))
                        : anchor - depth),
                    have_occupied
                        ? clamp_y(occupied.top - axis_pad) : 0,
                    clamp_x(anchor),
                    have_occupied
                        ? clamp_y(occupied.bottom + axis_pad) : sh
                };
                break;
            }
            case ScreenEdge::Top: {
                const int anchor = have_occupied
                    ? occupied.top : (std::clamp)(margin, 0, sh);
                zone = {
                    have_occupied
                        ? clamp_x(occupied.left - axis_pad) : 0,
                    clamp_y(anchor),
                    have_occupied
                        ? clamp_x(occupied.right + axis_pad) : sw,
                    clamp_y(have_occupied
                        ? (std::max)(occupied.bottom,
                                     static_cast<LONG>(anchor + depth))
                        : anchor + depth)
                };
                break;
            }
            case ScreenEdge::Bottom:
            default: {
                const int anchor = have_occupied
                    ? occupied.bottom : (std::clamp)(sh - margin, 0, sh);
                zone = {
                    have_occupied
                        ? clamp_x(occupied.left - axis_pad) : 0,
                    clamp_y(have_occupied
                        ? (std::min)(occupied.top,
                                     static_cast<LONG>(anchor - depth))
                        : anchor - depth),
                    have_occupied
                        ? clamp_x(occupied.right + axis_pad) : sw,
                    clamp_y(anchor)
                };
                break;
            }
        }
        scroll_zone_cache_ = zone;
        scroll_zone_cache_valid_ = true;
    }
    return scroll_zone_cache_.right > scroll_zone_cache_.left &&
           scroll_zone_cache_.bottom > scroll_zone_cache_.top &&
           PtInRect(&scroll_zone_cache_, pt) != 0;
}

bool AutoModeController::relayout(bool animate) {
    return relayout_carousel(animate);
}

std::vector<AutoModeController::LayoutTarget>
AutoModeController::calculate_carousel_layout(
    bool refresh_metrics) {
    const ScreenEdge edge = cfg_.carousel.edge;
    const bool vertical =
        (edge == ScreenEdge::Left || edge == ScreenEdge::Right);
    const int sw = (std::max)(1, GetSystemMetrics(SM_CXSCREEN));
    const int sh = (std::max)(1, GetSystemMetrics(SM_CYSCREEN));

    const int base_w = cfg_.thumb.size;
    const int base_h = (std::max)(
        1, static_cast<int>(cfg_.thumb.size * (9.0 / 16.0) + 0.5));
    const int spacing = cfg_.thumb.spacing;
    const int cross_axis_length = vertical ? sw : sh;
    const int margin = (std::clamp)(
        cfg_.thumb.margin, 0,
        (std::max)(0, cross_axis_length - kMinPx));

    std::vector<ThumbnailWindow*> ordered = ordered_thumbs();
    int n = (int)ordered.size();
    if (n == 0) return {};


    const double sp = normalize_circular_position(scroll_pos_, n);

    std::vector<PropSize> base_size(n);
    bool use_cache =
        !refresh_metrics &&
        carousel_base_sizes_.size() == ordered.size();
    if (use_cache) {
        for (ThumbnailWindow* thumb : ordered) {
            if (!thumb ||
                carousel_base_sizes_.find(thumb->source_hwnd()) ==
                    carousel_base_sizes_.end()) {
                use_cache = false;
                break;
            }
        }
    }
    std::vector<SIZE> src_sizes(n);
    if (!use_cache) {
        std::vector<double> lin_sizes(n, 0.0);
        for (int i = 0; i < n; ++i) {
            src_sizes[i] = ordered[i]->source_size_px();
            lin_sizes[i] = linear_size(src_sizes[i]);
        }
        double s_ref = median_of(lin_sizes);
        if (s_ref < 1.0) s_ref = static_cast<double>(base_w);
        carousel_base_sizes_.clear();
        for (int i = 0; i < n; ++i) {
            const PropSize size = proportional_thumb_size(
                src_sizes[i], s_ref, cfg_.thumb.size);
            carousel_base_sizes_[ordered[i]->source_hwnd()] =
                {size.w, size.h};
        }
    } else {
        for (int i = 0; i < n; ++i) {
            src_sizes[i] =
                ordered[i]->recognized_source_size_px();
        }
    }
    for (int i = 0; i < n; ++i) {
        const SIZE cached =
            carousel_base_sizes_[ordered[i]->source_hwnd()];
        base_size[i] = {
            (std::max)(kMinPx, static_cast<int>(cached.cx)),
            (std::max)(kMinPx, static_cast<int>(cached.cy)),
        };
    }

    const int axis_length =
        vertical ? sh : sw;
    const int base_axis =
        vertical ? base_h : base_w;
    const int axis_center = axis_length / 2;


    int max_axis_extent = base_axis;
    int max_cross_axis_extent = 1;
    const double max_scale = cfg_.carousel.zoom_mode ==
            ClassicZoomMode::None
        ? 1.0
        : (std::max)(1.0, cfg_.carousel.zoom_factor);
    std::vector<PropSize> reserved_size(n);
    for (int i = 0; i < n; ++i) {
        reserved_size[i] = constrained_thumb_size(
            static_cast<double>(base_size[i].w) * max_scale,
            static_cast<double>(base_size[i].h) * max_scale);
        const PropSize& displayed = reserved_size[i];
        const int axis_extent = vertical ? displayed.h : displayed.w;
        max_axis_extent = (std::max)(
            max_axis_extent, axis_extent);
        const int cross_axis_extent = vertical ? displayed.w : displayed.h;
        max_cross_axis_extent = (std::max)(
            max_cross_axis_extent, cross_axis_extent);
    }
    const int seam_guard = (std::max)(32, spacing);
    int carousel_pitch = (std::max)(1, base_axis + spacing);
    if (n > 1) {
        const int seam_safe_pitch = static_cast<int>(std::ceil(
            (static_cast<double>(axis_length) + max_axis_extent +
             2.0 * seam_guard) / static_cast<double>(n)));
        carousel_pitch = (std::max)(carousel_pitch, seam_safe_pitch);
    }
    std::vector<double> dist_idx(n);
    for (int i = 0; i < n; ++i) {
        dist_idx[i] = wrap_delta((double)i - sp, n);
    }


    std::vector<std::pair<double, ThumbnailWindow*>> byDist;
    for (int i = 0; i < n; ++i) {
        byDist.emplace_back(std::abs(dist_idx[i]), ordered[i]);
    }
    std::stable_sort(byDist.begin(), byDist.end(),
        [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<HWND> desired_z_order;
    desired_z_order.reserve(byDist.size());
    for (const auto& item : byDist) {
        if (item.second && item.second->hwnd()) {
            desired_z_order.push_back(item.second->hwnd());
        }
    }
    desired_z_order_ = std::move(desired_z_order);

    std::vector<LayoutTarget> targets;
    targets.reserve(ordered.size());
    for (int i = 0; i < n; ++i) {
        double pos = dist_idx[i];

        double dist = std::abs(pos);
        const double scale = classic_zoom_scale(
            cfg_.carousel.zoom_mode, pos, cfg_.carousel.zoom_factor);

        const PropSize displayed = constrained_thumb_size(
            static_cast<double>(base_size[i].w) * scale,
            static_cast<double>(base_size[i].h) * scale);
        const int w = displayed.w;
        const int h = displayed.h;

        // The configured side remains the placement side.  The cards are
        // centred relative to each other on that side, like centre-aligned
        // text, even when their source windows have different dimensions.
        const int cross_axis_start =
            (edge == ScreenEdge::Left || edge == ScreenEdge::Top)
                ? margin
                : cross_axis_length - margin - max_cross_axis_extent;
        const double cross_axis_center =
            static_cast<double>(cross_axis_start) +
            static_cast<double>(max_cross_axis_extent) / 2.0;

        const double axis_offset =
            pos * static_cast<double>(carousel_pitch);
        int x, y;
        if (vertical) {
            x = bounded_layout_coordinate(
                cross_axis_center - static_cast<double>(w) / 2.0,
                w);
            y = bounded_layout_coordinate(
                static_cast<double>(axis_center) + axis_offset -
                    static_cast<double>(h) / 2.0,
                h);
        } else {
            y = bounded_layout_coordinate(
                cross_axis_center - static_cast<double>(h) / 2.0,
                h);
            x = bounded_layout_coordinate(
                static_cast<double>(axis_center) + axis_offset -
                    static_cast<double>(w) / 2.0,
                w);
        }
        ordered[i]->set_selected(i == selected_index_, false);
        targets.push_back({
            ordered[i],
            {x, y, x + w, y + h},
            {reserved_size[i].w, reserved_size[i].h},
            src_sizes[i],
            0.0f,
        });
    }
    return targets;
}

bool AutoModeController::apply_layout_targets(
    const std::vector<LayoutTarget>& targets,
    bool managed_animation,
    bool finalize_resize,
    bool repaint) {
    std::vector<WindowMove> moves;
    std::vector<const LayoutTarget*> staged;
    moves.reserve(targets.size());
    staged.reserve(targets.size());
    bool composition_changed = false;
    for (const LayoutTarget& target : targets) {
        if (!target.thumb) continue;
        composition_changed =
            target.thumb->set_carousel_perspective(
                target.perspective) || composition_changed;
        composition_changed =
            target.thumb->reserve_render_size(
            target.reserved_content_size.cx,
            target.reserved_content_size.cy) ||
            composition_changed;
    }
    for (const LayoutTarget& target : targets) {
        if (!target.thumb) continue;
        if (target.thumb->content_rect_matches(
                target.content_rect)) {
            target.thumb->recognize_layout_source_size(
                target.source_size);
            composition_changed =
                target.thumb->complete_staged_move(
                    false, false) ||
                composition_changed;
            continue;
        }
        WindowMove move{};
        if (target.thumb->stage_direct_content_rect(
                target.content_rect,
                managed_animation,
                move)) {
            moves.push_back(move);
            staged.push_back(&target);
        }
    }
    const bool z_order_changed = stage_window_z_order(
        desired_z_order_, last_z_order_, moves);
    const WindowBatchResult result =
        execute_window_batch(moves, win32_window_batch_api());
    if (result.success && z_order_changed) {
        last_z_order_ = desired_z_order_;
    }
    bool geometry_applied =
        !z_order_changed || result.success;
    for (size_t index = 0; index < staged.size(); ++index) {
        const LayoutTarget* target = staged[index];
        ThumbnailWindow* thumb = target ? target->thumb : nullptr;
        if (!thumb) continue;
        bool applied = result.success;
        if (!applied && index < moves.size()) {
            RECT actual{};
            applied = GetWindowRect(thumb->hwnd(), &actual) &&
                      EqualRect(&actual, &moves[index].rect);
        }
        if (applied) {
            thumb->recognize_layout_source_size(
                target->source_size);
            composition_changed =
                thumb->complete_staged_move(
                    finalize_resize,
                    repaint && thumb->is_visible()) ||
                composition_changed;
        } else {
            geometry_applied = false;
            thumb->cancel_staged_move();
            composition_changed =
                thumb->complete_staged_move(false, false) ||
                composition_changed;
        }
    }
    if (composition_changed && graphics_device_) {
        if (!commit_composition_now()) {
            geometry_applied = false;
        }
    }
    if (geometry_applied) {
        clear_layout_retry();
    } else {
        schedule_layout_retry();
    }
    return geometry_applied;
}

bool AutoModeController::relayout_carousel(
    bool animate,
    bool repaint) {
    // La geometria del carrusel cambia: la zona de rueda cacheada deja de
    // ser valida (consulta caliente del hook LL de raton).
    invalidate_scroll_zone_cache();
    const std::vector<LayoutTarget> targets =
        calculate_carousel_layout();
    if (animate) {
        for (const LayoutTarget& target : targets) {
            if (!target.thumb) continue;
            target.thumb->set_carousel_perspective(
                target.perspective);
            target.thumb->reserve_render_size(
                target.reserved_content_size.cx,
                target.reserved_content_size.cy);
            target.thumb->set_rect(
                target.content_rect.left,
                target.content_rect.top,
                target.content_rect.right -
                    target.content_rect.left,
                target.content_rect.bottom -
                    target.content_rect.top,
                true,
                false);
        }
        ensure_animation_scheduler();
        return true;
    }
    for (const LayoutTarget& target : targets) {
        if (target.thumb) target.thumb->cancel_layout_animation();
    }
    return apply_layout_targets(
        targets, false, true, repaint);
}

std::vector<ThumbnailWindow*>
AutoModeController::animation_snapshot() const {
    std::vector<ThumbnailWindow*> snapshot;
    snapshot.reserve(thumbs_.size() + retiring_thumbs_.size());
    for (const auto& item : thumbs_) {
        if (item.second) snapshot.push_back(item.second.get());
    }
    for (const auto& item : retiring_thumbs_) {
        if (item.second) snapshot.push_back(item.second.get());
    }
    return snapshot;
}

bool AutoModeController::any_animation_pending() const {
    // OJO: graphics_recovery_retry_pending_ no esta aqui a proposito. Su
    // espera puede durar hasta 60 s (backoff 5 s -> 60 s, potencialmente
    // indefinida) y contarla como "animacion pendiente" mantendria vivo el
    // planificador de 16 ms durante toda la espera (~62 despertares/s). El
    // reintento lo sirve on_refresh_tick (timer de 250 ms, siempre activo).
    if (scroll_animating_ ||
        source_metrics_signal_.pending() ||
        composition_commit_retry_pending_ ||
        layout_retry_pending_ ||
        capture_stop_retry_pending_ ||
        !visibility_retry_targets_.empty() ||
        capture_resume_signal_.pending()) {
        return true;
    }
    for (ThumbnailWindow* thumb : animation_snapshot()) {
        if (thumb && thumb->has_active_animation()) return true;
    }
    return false;
}

VOID CALLBACK AutoModeController::animation_cb(PVOID context, BOOLEAN) {
    auto* self = static_cast<AutoModeController*>(context);
    if (self && self->notify_wnd_ &&
        self->animation_signal_.request() &&
        !PostMessageW(
            self->notify_wnd_, kMsgAnimationFrame, 0, 0)) {
        self->animation_signal_.acknowledge();
    }
}

void AutoModeController::ensure_animation_scheduler() {
    if (animation_timer_ ||
        animation_fallback_timer_active_ ||
        !notify_wnd_) {
        return;
    }
    if (!CreateTimerQueueTimer(
            &animation_timer_,
            nullptr,
            &animation_cb,
            this,
            0,
            16,
            WT_EXECUTEDEFAULT)) {
        animation_timer_ = nullptr;
        animation_fallback_timer_active_ =
            SetTimer(
                notify_wnd_,
                kAnimationFallbackTimerId,
                16,
                nullptr) != 0;
    }
}

void AutoModeController::stop_animation_scheduler_if_idle() {
    if (any_animation_pending()) return;
    if (animation_timer_) {
        cancel_timer_queue_timer_safe(animation_timer_);
    }
    if (animation_fallback_timer_active_ && notify_wnd_) {
        KillTimer(notify_wnd_, kAnimationFallbackTimerId);
        animation_fallback_timer_active_ = false;
    }
    animation_signal_.acknowledge();
}

void AutoModeController::on_thumb_animation_requested() {
    ensure_animation_scheduler();
}

void AutoModeController::handle_animation_message() {
    animation_signal_.acknowledge();
    const ULONGLONG now = GetTickCount64();
    if (composition_commit_retry_pending_ &&
        (composition_retry_after_ms_ == 0 ||
         now >= composition_retry_after_ms_)) {
        commit_composition_now();
    }
    bool visibility_animation_active = false;
    for (ThumbnailWindow* thumb : animation_snapshot()) {
        if (thumb && thumb->has_active_visibility_animation()) {
            visibility_animation_active = true;
            break;
        }
    }
    if (layout_retry_pending_ &&
        (layout_retry_after_ms_ == 0 ||
         now >= layout_retry_after_ms_) &&
        !composition_commit_retry_pending_ &&
        !visibility_animation_active) {
        if (layout_retry_attempts_ >= 8) {
            clear_layout_retry();
            last_window_sync_ms_ = 0;
        } else {
            layout_retry_pending_ = false;
            layout_retry_after_ms_ = 0;
            ++layout_retry_attempts_;
            relayout();
        }
    }
    if (!composition_commit_retry_pending_ &&
        !layout_retry_pending_ &&
        source_metrics_signal_.pending() &&
        (source_metrics_retry_after_ms_ == 0 ||
         GetTickCount64() >= source_metrics_retry_after_ms_)) {
        handle_source_metrics_message();
    }
    on_animation_tick();
    retry_visibility_updates();
    if (capture_stop_retry_pending_ &&
        (capture_stop_retry_after_ms_ == 0 ||
         GetTickCount64() >= capture_stop_retry_after_ms_)) {
        capture_stop_retry_pending_ = false;
        capture_stop_retry_after_ms_ = 0;
        // Se consume el flag aquí: clear_classic_mode ya no lo resetea en su
        // rama de timeout (pisaría un recovery pendiente) y un true residual
        // desviaría reintentos futuros hacia recover_graphics_device.
        const bool resume_recovery = capture_stop_retry_recovery_;
        capture_stop_retry_recovery_ = false;
        if (resume_recovery) {
            recover_graphics_device();
        } else if (immersive_mode()) {
            // Sigue en inmersivo: completa el desmontaje clasico diferido.
            clear_classic_mode();
        } else {
            // Volvio a Classic con los stops ya servidos: reactiva las
            // capturas en lugar de vaciar el carrusel activo.
            for (auto& kv : thumbs_) {
                if (kv.second) queue_capture_resume(kv.second.get());
            }
        }
    }
    if (capture_resume_signal_.pending() &&
        (capture_resume_due_ms_ == 0 ||
         GetTickCount64() >= capture_resume_due_ms_)) {
        handle_capture_resume_message();
    }
    // El reintento de graphics recovery ya no se sirve aqui: vivio en este
    // planificador de 16 ms y mantenia el timer despierto durante toda la
    // espera del backoff (5 s -> 60 s). Ahora lo sirve on_refresh_tick.
}

void AutoModeController::on_animation_tick() {
    const ULONGLONG now = GetTickCount64();
    bool scroll_frame = false;
    bool scroll_complete = false;
    std::vector<LayoutTarget> scroll_targets;

    if (scroll_animating_) {
        if (!visible_) {
            scroll_animating_ = false;
        } else {
            const int count =
                static_cast<int>(ordered_thumbs().size());
            if (count <= 0) {
                scroll_animating_ = false;
            } else {
                const ULONGLONG elapsed_ms =
                    now >= scroll_last_animation_ms_
                        ? now - scroll_last_animation_ms_
                        : 0;
                scroll_last_animation_ms_ = now;
                const double remaining =
                    scroll_target_ - scroll_pos_;
                scroll_pos_ = advance_towards_elapsed(
                    scroll_pos_,
                    scroll_target_,
                    scroll_cards_per_second(),
                    elapsed_ms);
                scroll_complete =
                    std::abs(scroll_target_ - scroll_pos_) < 0.000001 ||
                    std::abs(remaining) < 0.000001;
                if (scroll_complete) {
                    scroll_pos_ =
                        normalize_circular_position(
                            scroll_pos_, count);
                    scroll_target_ = scroll_pos_;
                    scroll_animating_ = false;
                    // Posiciones finales distintas de las cacheadas al
                    // iniciar el scroll: invalidar la zona de rueda.
                    invalidate_scroll_zone_cache();
                }
                scroll_targets = calculate_carousel_layout(false);
                scroll_frame = true;
            }
        }
    }

    struct StagedMove {
        ThumbnailWindow* thumb = nullptr;
        WindowMove move{};
        bool finalize_resize = false;
        bool hide_after = false;
        bool needs_render = false;
        bool visibility_frame = false;
        bool activate_after = false;
    };
    std::vector<StagedMove> staged;
    staged.reserve(
        scroll_targets.size() +
        thumbs_.size() +
        retiring_thumbs_.size());

    auto upsert = [&staged](const StagedMove& value) {
        const auto existing = std::find_if(
            staged.begin(),
            staged.end(),
            [&value](const StagedMove& candidate) {
                return candidate.thumb == value.thumb;
            });
        if (existing == staged.end()) {
            staged.push_back(value);
            return;
        }
        existing->move = value.move;
        existing->finalize_resize =
            existing->finalize_resize ||
            value.finalize_resize;
        existing->hide_after =
            existing->hide_after ||
            value.hide_after;
        existing->needs_render =
            existing->needs_render ||
            value.needs_render;
        existing->visibility_frame =
            existing->visibility_frame ||
            value.visibility_frame;
        existing->activate_after =
            existing->activate_after || value.activate_after;
    };

    if (scroll_frame) {
        for (const LayoutTarget& target : scroll_targets) {
            if (!target.thumb) continue;
            WindowMove move{};
            if (target.thumb->stage_direct_content_rect(
                    target.content_rect,
                    true,
                    move)) {
                upsert({
                    target.thumb,
                    move,
                    scroll_complete,
                    false,
                    scroll_complete,
                    false,
                    false,
                });
            }
        }
    }

    const std::vector<ThumbnailWindow*> snapshot =
        animation_snapshot();
    for (ThumbnailWindow* thumb : snapshot) {
        if (!thumb || !thumb->has_active_animation()) continue;
        const bool visibility_frame =
            thumb->has_active_visibility_animation();
        ThumbnailAnimationUpdate update{};
        if (thumb->stage_animation_frame(now, update) &&
            update.has_move) {
            upsert({
                thumb,
                update.move,
                update.finalize_resize,
                update.hide_after,
                update.needs_render,
                visibility_frame,
                update.activate_after,
            });
        }
    }

    std::vector<WindowMove> moves;
    moves.reserve(staged.size());
    for (const StagedMove& item : staged) {
        moves.push_back(item.move);
    }
    const bool z_order_changed = stage_window_z_order(
        desired_z_order_, last_z_order_, moves);
    const WindowBatchResult result =
        execute_window_batch(moves, win32_window_batch_api());
    if (result.success && z_order_changed) {
        last_z_order_ = desired_z_order_;
    }

    bool composition_changed = false;
    for (size_t index = 0; index < staged.size(); ++index) {
        StagedMove& item = staged[index];
        if (!item.thumb) continue;
        bool applied = result.success;
        if (!applied && index < moves.size()) {
            RECT actual{};
            applied =
                GetWindowRect(item.thumb->hwnd(), &actual) &&
                EqualRect(&actual, &moves[index].rect);
        }
        if (applied) {
            composition_changed =
                item.thumb->complete_staged_move(
                    item.finalize_resize,
                    item.needs_render && !item.hide_after) ||
                composition_changed;
        } else {
            item.thumb->cancel_staged_move();
            composition_changed =
                item.thumb->complete_staged_move(false, false) ||
                composition_changed;
            if (item.finalize_resize) {
                schedule_layout_retry();
            }
            if (item.visibility_frame &&
                !item.hide_after &&
                !item.thumb->has_active_visibility_animation()) {
                item.thumb->animate_in(cfg_.carousel.edge);
            }
        }
    }
    if (z_order_changed && !result.success) {
        schedule_layout_retry();
    }
    if (composition_changed && graphics_device_) {
        commit_composition_now();
    }
    std::vector<ThumbnailWindow*> hide_after;
    std::vector<ThumbnailWindow*> activate_after;
    for (StagedMove& item : staged) {
        if (item.thumb && item.hide_after) {
            hide_after.push_back(item.thumb);
        }
        if (item.thumb && item.activate_after) {
            activate_after.push_back(item.thumb);
        }
    }
    set_visibility_batch(hide_after, false);
    for (ThumbnailWindow* thumb : activate_after) {
        if (thumb) on_thumb_bring_to_front(thumb);
    }

    if (!capture_resume_queue_.empty()) {
        schedule_capture_resume(0);
    }

    prune_retiring();
    stop_animation_scheduler_if_idle();
}


}
