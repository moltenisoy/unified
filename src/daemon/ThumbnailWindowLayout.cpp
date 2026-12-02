#include "ThumbnailWindow.h"

#include "ThumbnailRenderer.h"
#include <algorithm>
#include <initializer_list>
#include <limits>

namespace stage {

namespace {

constexpr int kOverlayGap = 4;
constexpr int kCloseSize = 18;
constexpr int kClosePad = 24;
constexpr int kNameBandPad = 26;
constexpr int kNameThickness = 22;
constexpr int kRamWidth = 92;
constexpr int kRamHeight = 18;
constexpr int kRamSidePad = kRamWidth + kOverlayGap;
constexpr int kRamTopBottomPad = kRamHeight + kOverlayGap;
constexpr int kGeometryMargin = 256;
constexpr int kScreenCoordinateMinimum =
    (std::numeric_limits<int>::min)() + kGeometryMargin;
constexpr int kScreenCoordinateMaximum =
    (std::numeric_limits<int>::max)() - kGeometryMargin;
constexpr int kScreenOriginMaximum = kScreenCoordinateMaximum - 1;

struct LayoutRect {
    int x = 0;
    int y = 0;
    int width = 1;
    int height = 1;
};

int bounded_screen_coordinate(long long value) {
    if (value < static_cast<long long>(kScreenCoordinateMinimum)) {
        return kScreenCoordinateMinimum;
    }
    if (value > static_cast<long long>(kScreenOriginMaximum)) {
        return kScreenOriginMaximum;
    }
    return static_cast<int>(value);
}

int bounded_dimension(long long value) {
    if (value <= 1) return 1;
    constexpr long long maximum =
        static_cast<long long>((std::numeric_limits<int>::max)());
    return value > maximum
        ? (std::numeric_limits<int>::max)()
        : static_cast<int>(value);
}

int positive_span(int first, int last) {
    const long long span =
        static_cast<long long>(last) - static_cast<long long>(first);
    if (span <= 0) return 0;
    return span > static_cast<long long>((std::numeric_limits<int>::max)())
        ? (std::numeric_limits<int>::max)()
        : static_cast<int>(span);
}

LayoutRect bounded_layout_rect(int x, int y, int width, int height) {
    LayoutRect result{};
    result.x = bounded_screen_coordinate(x);
    result.y = bounded_screen_coordinate(y);
    const long long max_width =
        static_cast<long long>(kScreenCoordinateMaximum) - result.x;
    const long long max_height =
        static_cast<long long>(kScreenCoordinateMaximum) - result.y;
    result.width = static_cast<int>((std::min)(
        static_cast<long long>(bounded_dimension(width)), max_width));
    result.height = static_cast<int>((std::min)(
        static_cast<long long>(bounded_dimension(height)), max_height));
    return result;
}

int bounded_client_coordinate(long long value) {
    constexpr int kClientMaximum =
        (std::numeric_limits<int>::max)() - kGeometryMargin;
    if (value <= 0) return 0;
    return value > static_cast<long long>(kClientMaximum)
        ? kClientMaximum
        : static_cast<int>(value);
}

}

void ThumbnailWindow::compute_overlay_padding(
    int content_width,
    int content_height,
    int& pad_left,
    int& pad_top,
    int& pad_right,
    int& pad_bottom) const {
    content_width = (std::max)(1, content_width);
    content_height = (std::max)(1, content_height);
    pad_left = pad_top = pad_right = pad_bottom = 0;
    if (cfg_.show_close_btn) {
        switch (cfg_.close_btn_position) {
            case CloseBtnPosition::OutsideLeft:
                pad_left += kClosePad;
                break;
            case CloseBtnPosition::OutsideRight:
                pad_right += kClosePad;
                break;
            case CloseBtnPosition::OutsideTop:
                pad_top += kClosePad;
                break;
            case CloseBtnPosition::OutsideBottom:
                pad_bottom += kClosePad;
                break;
            default:
                break;
        }
    }
    if (cfg_.show_name) {
        switch (cfg_.name_position) {
            case NameLabelPosition::OutsideLeft:
                pad_left += kNameBandPad;
                break;
            case NameLabelPosition::OutsideRight:
                pad_right += kNameBandPad;
                break;
            case NameLabelPosition::OutsideTop:
                pad_top += kNameBandPad;
                break;
            case NameLabelPosition::OutsideBottom:
                pad_bottom += kNameBandPad;
                break;
            default:
                break;
        }
    }
    if (cfg_.show_ram_counter) {
        switch (cfg_.ram_position) {
            case RamCounterPosition::OutsideLeft:
                pad_left += kRamSidePad;
                break;
            case RamCounterPosition::OutsideRight:
                pad_right += kRamSidePad;
                break;
            case RamCounterPosition::OutsideTop:
                pad_top += kRamTopBottomPad;
                break;
            case RamCounterPosition::OutsideBottom:
                pad_bottom += kRamTopBottomPad;
                break;
            default:
                break;
        }
    }


    if (cfg_.show_close_btn && cfg_.show_ram_counter) {
        if (cfg_.close_btn_position == CloseBtnPosition::OutsideLeft &&
            cfg_.ram_position == RamCounterPosition::OutsideLeft) {
            pad_left -= kClosePad;
        } else if (
            cfg_.close_btn_position == CloseBtnPosition::OutsideRight &&
            cfg_.ram_position == RamCounterPosition::OutsideRight) {
            pad_right -= kClosePad;
        }
    }


    int required_side_height = 0;
    for (const bool left_side : {true, false}) {
        const bool close_on_side =
            cfg_.show_close_btn &&
            cfg_.close_btn_position ==
                (left_side
                    ? CloseBtnPosition::OutsideLeft
                    : CloseBtnPosition::OutsideRight);
        const bool ram_on_side =
            cfg_.show_ram_counter &&
            cfg_.ram_position ==
                (left_side
                    ? RamCounterPosition::OutsideLeft
                    : RamCounterPosition::OutsideRight);
        const int side_height = close_on_side && ram_on_side
            ? kCloseSize + kOverlayGap + kRamHeight
            : (close_on_side
                ? kCloseSize
                : (ram_on_side ? kRamHeight : 0));
        required_side_height =
            (std::max)(required_side_height, side_height);
    }
    const int vertical_overflow =
        (std::max)(0, required_side_height - content_height);
    pad_top += (vertical_overflow + 1) / 2;
    pad_bottom += vertical_overflow / 2;

    int required_top_bottom_width = 0;
    const bool close_on_top_or_bottom =
        cfg_.show_close_btn &&
        (cfg_.close_btn_position == CloseBtnPosition::OutsideTop ||
         cfg_.close_btn_position == CloseBtnPosition::OutsideBottom);
    const bool ram_on_top_or_bottom =
        cfg_.show_ram_counter &&
        (cfg_.ram_position == RamCounterPosition::OutsideTop ||
         cfg_.ram_position == RamCounterPosition::OutsideBottom);
    if (close_on_top_or_bottom) {
        required_top_bottom_width = kCloseSize;
    }
    if (ram_on_top_or_bottom) {
        required_top_bottom_width =
            (std::max)(required_top_bottom_width, kRamWidth);
    }
    const int horizontal_overflow =
        (std::max)(0, required_top_bottom_width - content_width);
    pad_left += (horizontal_overflow + 1) / 2;
    pad_right += horizontal_overflow / 2;
}

RECT ThumbnailWindow::content_rect_client() const {
    int content_width = std::clamp(
        cfg_.size, kThumbnailSizeMin, kThumbnailSizeMax);
    int content_height = (std::max)(
        1, static_cast<int>(content_width * (9.0 / 16.0) + 0.5));
    if (content_valid_) {
        content_width = (std::max)(
            1, positive_span(content_screen_.left, content_screen_.right));
        content_height = (std::max)(
            1, positive_span(content_screen_.top, content_screen_.bottom));
    }
    int pad_left = 0;
    int pad_top = 0;
    int pad_right = 0;
    int pad_bottom = 0;
    compute_overlay_padding(
        content_width, content_height,
        pad_left, pad_top, pad_right, pad_bottom);

    if (staging_batched_move_) {
        return {
            pad_left,
            pad_top,
            pad_left + content_width,
            pad_top + content_height,
        };
    }

    RECT client{};
    if (!hwnd_) return {};
    if (!GetClientRect(hwnd_, &client)) {
        return {};
    }
    RECT content{
        bounded_client_coordinate(
            static_cast<long long>(client.left) + pad_left),
        bounded_client_coordinate(
            static_cast<long long>(client.top) + pad_top),
        bounded_client_coordinate(
            static_cast<long long>(client.right) - pad_right),
        bounded_client_coordinate(
            static_cast<long long>(client.bottom) - pad_bottom)
    };
    content.right = (std::max)(content.left, content.right);
    content.bottom = (std::max)(content.top, content.bottom);
    return content;
}

bool ThumbnailWindow::content_rect_matches(const RECT& rect) const {
    return content_valid_ && EqualRect(&content_screen_, &rect) != FALSE;
}

void ThumbnailWindow::set_rect(
    int x,
    int y,
    int width,
    int height,
    bool animate,
    bool repaint_after) {
    if (!hwnd_) return;
    const LayoutRect safe = bounded_layout_rect(x, y, width, height);

    const RECT target{
        safe.x,
        safe.y,
        safe.x + safe.width,
        safe.y + safe.height
    };
    if (animate && visible_ && content_valid_ &&
        !EqualRect(&content_screen_, &target)) {
        layout_start_ = content_screen_;
        layout_target_ = target;
        layout_animation_.start(
            {
                static_cast<double>(layout_start_.left),
                static_cast<double>(layout_start_.top),
                static_cast<double>(layout_start_.right),
                static_cast<double>(layout_start_.bottom),
            },
            {
                static_cast<double>(layout_target_.left),
                static_cast<double>(layout_target_.top),
                static_cast<double>(layout_target_.right),
                static_cast<double>(layout_target_.bottom),
            },
            GetTickCount64(),
            180,
            AnimationEasing::SmoothStep);
        layout_animating_ = true;
        if (events_) events_->on_thumb_animation_requested();
        return;
    }

    layout_animating_ = false;
    layout_animation_.cancel({
        static_cast<double>(target.left),
        static_cast<double>(target.top),
        static_cast<double>(target.right),
        static_cast<double>(target.bottom),
    });
    apply_content_rect(
        safe.x, safe.y, safe.width, safe.height, repaint_after);
}

void ThumbnailWindow::begin_focus_activation() {
    if (!hwnd_ || !visible_ || !content_valid_ ||
        focus_activation_pending_) {
        return;
    }
    HMONITOR monitor = MonitorFromRect(
        &content_screen_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return;

    const int work_width = (std::max)(
        1L, info.rcWork.right - info.rcWork.left);
    const int work_height = (std::max)(
        1L, info.rcWork.bottom - info.rcWork.top);
    const int source_width = (std::max)(
        1L, content_screen_.right - content_screen_.left);
    const int source_height = (std::max)(
        1L, content_screen_.bottom - content_screen_.top);
    const double aspect = static_cast<double>(source_width) /
                          static_cast<double>(source_height);
    int target_width = (std::min)(
        static_cast<int>(work_width * 0.72), 1120);
    int target_height = static_cast<int>(
        std::lround(target_width / aspect));
    const int max_height = (std::min)(
        static_cast<int>(work_height * 0.72), 720);
    if (target_height > max_height) {
        target_height = max_height;
        target_width = static_cast<int>(
            std::lround(target_height * aspect));
    }
    target_width = (std::max)(source_width, target_width);
    target_height = (std::max)(source_height, target_height);
    const int target_x = info.rcWork.left +
        (work_width - target_width) / 2;
    const int target_y = info.rcWork.top +
        (work_height - target_height) / 2;

    layout_start_ = content_screen_;
    layout_target_ = {
        target_x, target_y,
        target_x + target_width,
        target_y + target_height
    };
    layout_animation_.start(
        {static_cast<double>(layout_start_.left),
         static_cast<double>(layout_start_.top),
         static_cast<double>(layout_start_.right),
         static_cast<double>(layout_start_.bottom)},
        {static_cast<double>(layout_target_.left),
         static_cast<double>(layout_target_.top),
         static_cast<double>(layout_target_.right),
         static_cast<double>(layout_target_.bottom)},
        GetTickCount64(), 280, AnimationEasing::EaseOutQuad);
    layout_animating_ = true;
    focus_activation_pending_ = true;
    if (events_) events_->on_thumb_animation_requested();
}

void ThumbnailWindow::apply_content_rect(
    int x,
    int y,
    int width,
    int height,
    bool repaint_after) {
    const LayoutRect safe = bounded_layout_rect(x, y, width, height);
    x = safe.x;
    y = safe.y;
    width = safe.width;
    height = safe.height;
    const RECT previous_content = content_screen_;
    const bool previous_content_valid = content_valid_;
    content_screen_ = {x, y, x + width, y + height};
    content_valid_ = true;

    int pad_left = 0;
    int pad_top = 0;
    int pad_right = 0;
    int pad_bottom = 0;
    compute_overlay_padding(
        width, height,
        pad_left, pad_top, pad_right, pad_bottom);

    UINT flags = SWP_NOACTIVATE | SWP_NOZORDER;
    if (visible_) flags |= SWP_SHOWWINDOW;
    const int outer_x = bounded_screen_coordinate(
        static_cast<long long>(x) - pad_left);
    const int outer_y = bounded_screen_coordinate(
        static_cast<long long>(y) - pad_top);
    const int outer_width = bounded_dimension(
        static_cast<long long>(width) + pad_left + pad_right);
    const int outer_height = bounded_dimension(
        static_cast<long long>(height) + pad_top + pad_bottom);
    staged_outer_rect_ = {
        outer_x,
        outer_y,
        outer_x + outer_width,
        outer_y + outer_height,
    };
    if (!staging_batched_move_ && !SetWindowPos(
            hwnd_,
            nullptr,
            outer_x,
            outer_y,
            outer_width,
            outer_height,
            flags)) {
        content_screen_ = previous_content;
        content_valid_ = previous_content_valid;
        layout_animating_ = false;
        return;
    }

    const RECT content = content_rect_client();
    const int content_width = positive_span(content.left, content.right);
    const int content_height = positive_span(content.top, content.bottom);
    switch (cfg_.close_btn_position) {
        case CloseBtnPosition::OutsideLeft:
            rc_close_ = {
                content.left - kCloseSize - kOverlayGap,
                content.top + (content_height - kCloseSize) / 2,
                content.left - kOverlayGap,
                content.top + (content_height - kCloseSize) / 2 +
                    kCloseSize
            };
            break;
        case CloseBtnPosition::OutsideRight:
            rc_close_ = {
                content.right + kOverlayGap,
                content.top + (content_height - kCloseSize) / 2,
                content.right + kOverlayGap + kCloseSize,
                content.top + (content_height - kCloseSize) / 2 +
                    kCloseSize
            };
            break;
        case CloseBtnPosition::OutsideTop:
            rc_close_ = {
                content.left + (content_width - kCloseSize) / 2,
                content.top - kCloseSize - kOverlayGap,
                content.left + (content_width - kCloseSize) / 2 +
                    kCloseSize,
                content.top - kOverlayGap
            };
            break;
        case CloseBtnPosition::OutsideBottom:
            rc_close_ = {
                content.left + (content_width - kCloseSize) / 2,
                content.bottom + kOverlayGap,
                content.left + (content_width - kCloseSize) / 2 +
                    kCloseSize,
                content.bottom + kOverlayGap + kCloseSize
            };
            break;
        default:
            rc_close_ = {
                content.right - kCloseSize - kOverlayGap,
                content.top + 4,
                content.right - 4,
                content.top + 4 + kCloseSize
            };
            break;
    }

    {
        int close_left = 0;
        int close_top = 0;
        int close_right = 0;
        int close_bottom = 0;
        if (cfg_.show_close_btn) {
            switch (cfg_.close_btn_position) {
                case CloseBtnPosition::OutsideLeft:
                    close_left = kClosePad;
                    break;
                case CloseBtnPosition::OutsideRight:
                    close_right = kClosePad;
                    break;
                case CloseBtnPosition::OutsideTop:
                    close_top = kClosePad;
                    break;
                case CloseBtnPosition::OutsideBottom:
                    close_bottom = kClosePad;
                    break;
                default:
                    break;
            }
        }
        switch (cfg_.name_position) {
            case NameLabelPosition::OutsideLeft:
                rc_namebar_ = {
                    content.left - close_left - kNameThickness - kOverlayGap,
                    content.top,
                    content.left - close_left - kOverlayGap,
                    content.bottom
                };
                break;
            case NameLabelPosition::OutsideRight:
                rc_namebar_ = {
                    content.right + close_right + kOverlayGap,
                    content.top,
                    content.right + close_right + kOverlayGap + kNameThickness,
                    content.bottom
                };
                break;
            case NameLabelPosition::OutsideTop:
                rc_namebar_ = {
                    content.left,
                    content.top - close_top - kNameThickness - kOverlayGap,
                    content.right,
                    content.top - close_top - kOverlayGap
                };
                break;
            case NameLabelPosition::OutsideBottom:
                rc_namebar_ = {
                    content.left,
                    content.bottom + close_bottom + kOverlayGap,
                    content.right,
                    content.bottom + close_bottom + kOverlayGap +
                        kNameThickness
                };
                break;
            default:
                rc_namebar_ = {
                    content.left + 2,
                    content.bottom - kNameThickness - 2,
                    content.right - 2,
                    content.bottom - 2
                };
                break;
        }
    }

    {
        const int inside_ram_width =
            (std::min)(kRamWidth, (std::max)(1, content_width));
        int offset_left = 0;
        int offset_top = 0;
        int offset_right = 0;
        int offset_bottom = 0;
        if (cfg_.show_close_btn) {
            switch (cfg_.close_btn_position) {
                case CloseBtnPosition::OutsideLeft:
                    offset_left += kClosePad;
                    break;
                case CloseBtnPosition::OutsideRight:
                    offset_right += kClosePad;
                    break;
                case CloseBtnPosition::OutsideTop:
                    offset_top += kClosePad;
                    break;
                case CloseBtnPosition::OutsideBottom:
                    offset_bottom += kClosePad;
                    break;
                default:
                    break;
            }
        }
        if (cfg_.show_name) {
            switch (cfg_.name_position) {
                case NameLabelPosition::OutsideLeft:
                    offset_left += kNameBandPad;
                    break;
                case NameLabelPosition::OutsideRight:
                    offset_right += kNameBandPad;
                    break;
                case NameLabelPosition::OutsideTop:
                    offset_top += kNameBandPad;
                    break;
                case NameLabelPosition::OutsideBottom:
                    offset_bottom += kNameBandPad;
                    break;
                default:
                    break;
            }
        }
        switch (cfg_.ram_position) {
            case RamCounterPosition::OutsideLeft:
                rc_ram_ = {
                    content.left - offset_left - kRamWidth - kOverlayGap,
                    content.top + (content_height - kRamHeight) / 2,
                    content.left - offset_left - kOverlayGap,
                    content.top + (content_height - kRamHeight) / 2 +
                        kRamHeight
                };
                break;
            case RamCounterPosition::OutsideRight:
                rc_ram_ = {
                    content.right + offset_right + kOverlayGap,
                    content.top + (content_height - kRamHeight) / 2,
                    content.right + offset_right + kOverlayGap + kRamWidth,
                    content.top + (content_height - kRamHeight) / 2 +
                        kRamHeight
                };
                break;
            case RamCounterPosition::OutsideTop:
                rc_ram_ = {
                    content.left +
                        (content_width - kRamWidth) / 2,
                    content.top - offset_top - kRamHeight - kOverlayGap,
                    content.left +
                        (content_width - kRamWidth) / 2 + kRamWidth,
                    content.top - offset_top - kOverlayGap
                };
                break;
            case RamCounterPosition::OutsideBottom:
                rc_ram_ = {
                    content.left +
                        (content_width - kRamWidth) / 2,
                    content.bottom + offset_bottom + kOverlayGap,
                    content.left +
                        (content_width - kRamWidth) / 2 + kRamWidth,
                    content.bottom + offset_bottom + kOverlayGap +
                        kRamHeight
                };
                break;
            default:
                rc_ram_ = {
                    content.left + 4,
                    content.bottom - kRamHeight - 4,
                    (std::min)(
                        content.right - 4,
                        content.left + 4 + inside_ram_width),
                    content.bottom - 4
                };
                break;
        }
    }


    if (cfg_.show_close_btn && cfg_.show_ram_counter) {
        const bool same_left =
            cfg_.close_btn_position == CloseBtnPosition::OutsideLeft &&
            cfg_.ram_position == RamCounterPosition::OutsideLeft;
        const bool same_right =
            cfg_.close_btn_position == CloseBtnPosition::OutsideRight &&
            cfg_.ram_position == RamCounterPosition::OutsideRight;
        const bool same_top =
            cfg_.close_btn_position == CloseBtnPosition::OutsideTop &&
            cfg_.ram_position == RamCounterPosition::OutsideTop;
        const bool same_bottom =
            cfg_.close_btn_position == CloseBtnPosition::OutsideBottom &&
            cfg_.ram_position == RamCounterPosition::OutsideBottom;
        if (same_left || same_right || same_top || same_bottom) {
            constexpr int pair_height =
                kCloseSize + kOverlayGap + kRamHeight;

            if (same_left || same_right) {
                const bool name_in_same_sector =
                    cfg_.show_name &&
                    ((same_left &&
                      cfg_.name_position == NameLabelPosition::OutsideLeft) ||
                     (same_right &&
                       cfg_.name_position == NameLabelPosition::OutsideRight));
                const int name_offset =
                    name_in_same_sector ? kNameBandPad : 0;
                const int band_left = same_left
                    ? content.left - name_offset - kOverlayGap - kRamWidth
                    : content.right + name_offset + kOverlayGap;
                const int pair_top =
                    content.top + (content_height - pair_height) / 2;
                rc_close_ = {
                    band_left + (kRamWidth - kCloseSize) / 2,
                    pair_top,
                    band_left + (kRamWidth + kCloseSize) / 2,
                    pair_top + kCloseSize
                };
                rc_ram_ = {
                    band_left,
                    pair_top + kCloseSize + kOverlayGap,
                    band_left + kRamWidth,
                    pair_top + pair_height
                };
                if (name_in_same_sector) {
                    rc_namebar_ = same_left
                        ? RECT{
                            content.left - kOverlayGap - kNameThickness,
                            content.top,
                            content.left - kOverlayGap,
                            content.bottom}
                        : RECT{
                            content.right + kOverlayGap,
                            content.top,
                            content.right + kOverlayGap + kNameThickness,
                            content.bottom};
                }
            } else {
                const int pair_top = same_top
                    ? content.top - kOverlayGap - pair_height
                    : content.bottom + kOverlayGap;
                const int close_left =
                    content.left + (content_width - kCloseSize) / 2;
                const int ram_left =
                    content.left +
                    (content_width - kRamWidth) / 2;
                rc_close_ = {
                    close_left,
                    pair_top,
                    close_left + kCloseSize,
                    pair_top + kCloseSize
                };
                rc_ram_ = {
                    ram_left,
                    pair_top + kCloseSize + kOverlayGap,
                    ram_left + kRamWidth,
                    pair_top + pair_height
                };

                const bool name_in_same_sector =
                    cfg_.show_name &&
                    ((same_top &&
                      cfg_.name_position == NameLabelPosition::OutsideTop) ||
                     (same_bottom &&
                      cfg_.name_position == NameLabelPosition::OutsideBottom));
                if (name_in_same_sector) {
                    const int name_top = same_top
                        ? pair_top - kOverlayGap - kNameThickness
                        : pair_top + pair_height + kOverlayGap;
                    rc_namebar_ = {
                        content.left,
                        name_top,
                        content.right,
                        name_top + kNameThickness
                    };
                }
            }
        }
    }

    if (repaint_after) request_render(DirtyReason::Geometry);
}

bool ThumbnailWindow::stage_direct_content_rect(
    const RECT& content_rect,
    bool managed_animation,
    WindowMove& move) {
    if (!hwnd_) return false;
    if (staged_geometry_pending_) cancel_staged_move();
    const int width = (std::max)(
        1, positive_span(content_rect.left, content_rect.right));
    const int height = (std::max)(
        1, positive_span(content_rect.top, content_rect.bottom));
    staged_previous_content_ = content_screen_;
    staged_previous_content_valid_ = content_valid_;
    staged_previous_outer_rect_ = staged_outer_rect_;
    staged_previous_close_ = rc_close_;
    staged_previous_namebar_ = rc_namebar_;
    staged_previous_ram_ = rc_ram_;
    staged_previous_managed_geometry_ = managed_geometry_update_;
    staged_previous_deferred_resize_ = deferred_resize_;
    staged_geometry_pending_ = true;
    staging_batched_move_ = true;
    if (managed_animation &&
        !deferred_resize_.transition_active()) {
        deferred_resize_.begin_transition();
    }
    managed_geometry_update_ = true;
    apply_content_rect(
        content_rect.left,
        content_rect.top,
        width,
        height,
        false);
    staging_batched_move_ = false;

    move.hwnd = hwnd_;
    move.insert_after = nullptr;
    move.rect = staged_outer_rect_;
    move.flags = SWP_NOACTIVATE | SWP_NOZORDER;
    if (visible_) move.flags |= SWP_SHOWWINDOW;
    const bool valid =
        move.rect.right > move.rect.left &&
        move.rect.bottom > move.rect.top;
    if (!valid) cancel_staged_move();
    return valid;
}

bool ThumbnailWindow::complete_staged_move(
    bool finalize_resize,
    bool repaint_after) {
    managed_geometry_update_ = false;
    staged_geometry_pending_ = false;
    bool composition_changed =
        composition_geometry_changed_;
    composition_geometry_changed_ = false;
    if (finalize_resize &&
        deferred_resize_.transition_active()) {
        deferred_resize_.cancel();
    }
    if (repaint_after) {
        request_render(
            finalize_resize
                ? DirtyReason::Geometry
                : DirtyReason::Animation);
    }
    return composition_changed;
}

void ThumbnailWindow::cancel_staged_move() {
    if (!staged_geometry_pending_) return;
    content_screen_ = staged_previous_content_;
    content_valid_ = staged_previous_content_valid_;
    staged_outer_rect_ = staged_previous_outer_rect_;
    rc_close_ = staged_previous_close_;
    rc_namebar_ = staged_previous_namebar_;
    rc_ram_ = staged_previous_ram_;
    managed_geometry_update_ = staged_previous_managed_geometry_;
    deferred_resize_ = staged_previous_deferred_resize_;
    staging_batched_move_ = false;
    staged_geometry_pending_ = false;
}

bool ThumbnailWindow::reserve_render_size(
    int content_width,
    int content_height) {
    if (!renderer_ || !renderer_->valid()) return false;
    content_width = (std::max)(1, content_width);
    content_height = (std::max)(1, content_height);
    int pad_left = 0;
    int pad_top = 0;
    int pad_right = 0;
    int pad_bottom = 0;
    compute_overlay_padding(
        content_width,
        content_height,
        pad_left,
        pad_top,
        pad_right,
        pad_bottom);
    const UINT width = static_cast<UINT>((std::max)(
        1, content_width + pad_left + pad_right));
    const UINT height = static_cast<UINT>((std::max)(
        1, content_height + pad_top + pad_bottom));
    const bool changed =
        width > reserved_render_width_ ||
        height > reserved_render_height_;
    if (!changed) return false;
    const UINT reserved_width =
        (std::max)(width, reserved_render_width_);
    const UINT reserved_height =
        (std::max)(height, reserved_render_height_);
    if (!renderer_->reserve_backbuffer(
            reserved_width, reserved_height, false)) {
        return false;
    }
    reserved_render_width_ = reserved_width;
    reserved_render_height_ = reserved_height;
    deferred_resize_.set_resource_size(
        reserved_width, reserved_height);
    composition_geometry_changed_ = true;
    request_render(DirtyReason::Geometry);
    return true;
}

bool ThumbnailWindow::set_carousel_perspective(float position) {
    if (!renderer_ || !renderer_->valid()) return false;
    bool changed = false;
    if (!renderer_->set_carousel_perspective(
            position, false, &changed)) {
        return false;
    }
    return changed;
}

}
