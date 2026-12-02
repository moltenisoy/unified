#include "ThumbnailWindow.h"

#include "GraphicsDevice.h"
#include "ThumbnailRenderer.h"
#include "WgcCaptureSession.h"
#include "common/Win32Util.h"
#include "resource.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <new>
#include <utility>

namespace stage {

namespace {

const wchar_t* kThumbClass = L"StageThumbnailWnd";
std::atomic_uint64_t g_next_capture_owner_id{1};

LONG bounded_long(UINT value) {
    constexpr LONG kLongMaximum = (std::numeric_limits<LONG>::max)();
    return value > static_cast<UINT>(kLongMaximum)
        ? kLongMaximum
        : static_cast<LONG>(value);
}

LONG bounded_coordinate(long long value) {
    constexpr LONG kLongMinimum = (std::numeric_limits<LONG>::min)();
    constexpr LONG kLongMaximum = (std::numeric_limits<LONG>::max)();
    if (value < static_cast<long long>(kLongMinimum)) return kLongMinimum;
    if (value > static_cast<long long>(kLongMaximum)) return kLongMaximum;
    return static_cast<LONG>(value);
}

LONG positive_extent(LONG first, LONG last) {
    const long long extent =
        static_cast<long long>(last) - static_cast<long long>(first);
    if (extent <= 0) return 0;
    return extent > static_cast<long long>((std::numeric_limits<LONG>::max)())
        ? (std::numeric_limits<LONG>::max)()
        : static_cast<LONG>(extent);
}

enum : uintptr_t {
    TID_RAM = 4,
    TID_PRESENT_RETRY = 5,
    TID_FRAME_RETRY = 6,
    TID_CAPTURE_RETRY = 7,
    TID_CAPTURE_WATCHDOG = 8,
    // Pulso de neón de la miniatura seleccionada (edición Vice): repinta
    // cada 50 ms para animar el halo del marco; se apaga al deseleccionar
    // u ocultar la ventana.
    TID_SELECTION_GLOW = 9,
};
constexpr uint32_t kHiddenPreloadIntervalMs = 250;

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

HICON load_stage_icon(HINSTANCE inst) {
    HICON icon = reinterpret_cast<HICON>(LoadImageW(
        inst,
        MAKEINTRESOURCEW(IDI_STAGEAPP),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (!icon) icon = LoadIcon(nullptr, IDI_APPLICATION);
    return icon;
}

void register_class(HINSTANCE inst) {
    static std::atomic_bool done{false};
    if (done.load(std::memory_order_acquire)) return;

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_DBLCLKS;
    window_class.lpfnWndProc = &ThumbnailWindow::wnd_proc;
    window_class.hInstance = inst;
    window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
    window_class.hIcon = load_stage_icon(inst);
    window_class.hIconSm = window_class.hIcon;
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = kThumbClass;
    const ATOM atom = RegisterClassExW(&window_class);
    if (!atom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return;
    }
    done.store(true, std::memory_order_release);
}

void exclude_from_capture(HWND hwnd) {
    if (SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) return;
    SetWindowDisplayAffinity(hwnd, WDA_MONITOR);
}

bool post_device_lost_notification(
    HWND notify_window,
    const std::shared_ptr<GraphicsDevice>& graphics) {
    if (!notify_window || !graphics) return false;
    if (PostMessageW(
            notify_window,
            WM_STAGE_DEVICE_LOST,
            static_cast<WPARAM>(graphics->generation()),
            static_cast<LPARAM>(graphics->device_removed_reason()))) {
        return true;
    }
    return false;
}

void stop_capture_async(
    std::shared_ptr<WgcCaptureSession> session,
    const std::shared_ptr<CaptureStopCoordinator>& coordinator) {
    if (!session) return;
    if (!coordinator) {
        session->stop();
        return;
    }
    struct StopWork {
        std::shared_ptr<WgcCaptureSession> session;
        std::shared_ptr<CaptureStopCoordinator> coordinator;
    };
    coordinator->begin();
    std::unique_ptr<StopWork> work;
    try {
        work = std::make_unique<StopWork>(StopWork{session, coordinator});
    } catch (const std::bad_alloc&) {
    }
    if (!work) {
        session->stop();
        coordinator->complete();
        return;
    }
    if (!TrySubmitThreadpoolCallback(
            [](PTP_CALLBACK_INSTANCE instance, void* context) {
                auto* raw_work = static_cast<StopWork*>(context);
                if (!raw_work) return;
                std::unique_ptr<StopWork> owned(raw_work);
                if (!owned->session || !owned->coordinator) {
                    // El emisor garantiza ambos no nulos, pero si se relajara,
                    // el complete() debe correr igual para no colgar wait().
                    if (owned->coordinator) owned->coordinator->complete();
                    return;
                }
                CallbackMayRunLong(instance);
                bool apartment_initialized = false;
                try {
                    winrt::init_apartment(
                        winrt::apartment_type::multi_threaded);
                    apartment_initialized = true;
                } catch (...) {
                }
                try {
                    owned->session->stop();
                } catch (...) {
                }
                if (apartment_initialized) {
                    winrt::uninit_apartment();
                }
                owned->coordinator->complete();
            },
            work.get(),
            nullptr)) {
        work->session->stop();
        work->coordinator->complete();
    } else {
        work.release();
    }
}

}

void CaptureStopCoordinator::begin() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++pending_;
}

void CaptureStopCoordinator::complete() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_ == 0) return;
    --pending_;
    if (pending_ == 0) idle_.notify_all();
}

void CaptureStopCoordinator::wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_.wait(lock, [this] { return pending_ == 0; });
}

bool CaptureStopCoordinator::wait_for(
    std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_.wait_for(
        lock, timeout, [this] { return pending_ == 0; });
}

ThumbnailWindow::ThumbnailWindow(
    HINSTANCE inst,
    ThumbnailEvents* events,
    std::shared_ptr<GraphicsDevice> graphics,
    HWND controller_notify_wnd,
    std::shared_ptr<CaptureStopCoordinator>
        capture_stop_coordinator)
    : inst_(inst),
      events_(events),
      graphics_(std::move(graphics)),
      capture_stop_coordinator_(std::move(capture_stop_coordinator)),
      controller_notify_wnd_(controller_notify_wnd),
      capture_owner_id_(g_next_capture_owner_id.fetch_add(
          1, std::memory_order_relaxed)) {
    register_class(inst_);
}

ThumbnailWindow::~ThumbnailWindow() {
    destroy();
}

bool ThumbnailWindow::create(
    const WindowInfo& source, const ThumbnailCfg& config) {
    if (hwnd_) {
        return false;
    }
    if (source.pid == GetCurrentProcessId() ||
        is_stage_process_name(source.process) ||
        is_system_infrastructure_process_name(source.process) ||
        is_forbidden_thumbnail_source(source.hwnd)) {
        return false;
    }
    source_ = source;
    recognized_source_size_ = {
        positive_extent(source_.rect.left, source_.rect.right),
        positive_extent(source_.rect.top, source_.rect.bottom),
    };
    cfg_ = config;
    cfg_.size = std::clamp(
        cfg_.size, kThumbnailSizeMin, kThumbnailSizeMax);

    const int width = cfg_.size;
    const int height = (std::max)(
        1, static_cast<int>(cfg_.size * (9.0 / 16.0) + 0.5));
    int pad_left = 0;
    int pad_top = 0;
    int pad_right = 0;
    int pad_bottom = 0;
    compute_overlay_padding(
        width, height,
        pad_left, pad_top, pad_right, pad_bottom);

    const DWORD ex_style =
        WS_EX_TOOLWINDOW |
        WS_EX_TOPMOST |
        WS_EX_NOPARENTNOTIFY |
        WS_EX_NOACTIVATE |
        WS_EX_NOREDIRECTIONBITMAP;

    hwnd_ = CreateWindowExW(
        ex_style,
        kThumbClass,
        L"StageThumb",
        WS_POPUP,
        0,
        0,
        width + pad_left + pad_right,
        height + pad_top + pad_bottom,
        nullptr,
        nullptr,
        inst_,
        this);
    if (!hwnd_) {
        return false;
    }

    exclude_from_capture(hwnd_);
    if (!initialize_renderer()) {
        if (controller_notify_wnd_ && graphics_ &&
            graphics_->device_lost() && !device_lost_notified_) {
            device_lost_notified_ = post_device_lost_notification(
                controller_notify_wnd_, graphics_);
        }
        if (!graphics_ || !graphics_->device_lost()) {
            // Fallo del pipeline distinto de device-lost: no hay ruta de
            // recuperación (nadie re-dispara el reinicio). Destruir la
            // ventana vacía para no dejar un popup invisible tragaclicks,
            // igual que ensure_window() en el carrusel inmersivo.
            shutdown_renderer();
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
            return false;
        }
    }

    lifecycle_state_ = ThumbnailLifecycleState::AttachedSuspended;
    if (cfg_.keep_preloaded_when_hidden) schedule_capture_resume();
    return true;
}

void ThumbnailWindow::destroy() {
    stop_capture();
    frozen_frame_.reset();
    visible_ = false;
    animating_in_ = false;
    animating_out_ = false;
    visibility_animation_.cancel(anim_progress_);
    cancel_layout_animation();
    cancel_staged_move();
    lifecycle_state_ = ThumbnailLifecycleState::Destroyed;
    dirty_reasons_.store(0, std::memory_order_release);
    render_message_pending_.store(
        false, std::memory_order_release);
    if (hwnd_) {
        KillTimer(hwnd_, TID_RAM);
        KillTimer(hwnd_, TID_PRESENT_RETRY);
        KillTimer(hwnd_, TID_FRAME_RETRY);
        KillTimer(hwnd_, TID_CAPTURE_RETRY);
        KillTimer(hwnd_, TID_CAPTURE_WATCHDOG);
        KillTimer(hwnd_, TID_SELECTION_GLOW);
    }
    shutdown_renderer();
    if (hwnd_) {
        const HWND window = hwnd_;
        if (DestroyWindow(window) && hwnd_ == window) {


            hwnd_ = nullptr;
        }
    }
}

LRESULT CALLBACK ThumbnailWindow::wnd_proc(
    HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    ThumbnailWindow* self = nullptr;
    if (message == WM_NCCREATE) {
        const auto* create =
            reinterpret_cast<const CREATESTRUCTW*>(lparam);
        if (!create || !create->lpCreateParams) return FALSE;
        self = reinterpret_cast<ThumbnailWindow*>(
            create->lpCreateParams);
        self->hwnd_ = hwnd;
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR previous = SetWindowLongPtrW(
            hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (previous == 0 && GetLastError() != ERROR_SUCCESS) {
            self->hwnd_ = nullptr;
            return FALSE;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    self = reinterpret_cast<ThumbnailWindow*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);

    LRESULT result = 0;
    try {
        result = self->handle(message, wparam, lparam);
    } catch (...) {
        result = DefWindowProcW(hwnd, message, wparam, lparam);
    }
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->hwnd_ = nullptr;
    }
    return result;
}

SIZE ThumbnailWindow::source_size_px() const {
    const LONG enumerated_width =
        positive_extent(source_.rect.left, source_.rect.right);
    const LONG enumerated_height =
        positive_extent(source_.rect.top, source_.rect.bottom);
    if (source_metrics_layout_pending_ &&
        pending_source_size_.cx > 0 &&
        pending_source_size_.cy > 0) {
        return pending_source_size_;
    }
    if (wgc_capture_) {
        const SIZE latest = wgc_capture_->latest_size();
        if (latest.cx > 0 && latest.cy > 0) return latest;
    }
    if (enumerated_size_dirty_ &&
        enumerated_width > 0 && enumerated_height > 0) {
        return {enumerated_width, enumerated_height};
    }
    if (frozen_frame_ && *frozen_frame_) {
        const SIZE frozen_size = frozen_frame_->size();
        if (frozen_size.cx > 0 && frozen_size.cy > 0) {
            return frozen_size;
        }
    }
    if (renderer_ && renderer_->source_width() > 0 &&
        renderer_->source_height() > 0) {
        return {
            bounded_long(renderer_->source_width()),
            bounded_long(renderer_->source_height())
        };
    }
    if (recognized_source_size_.cx > 0 &&
        recognized_source_size_.cy > 0) {
        return recognized_source_size_;
    }
    if (enumerated_width > 0 && enumerated_height > 0) {
        return {enumerated_width, enumerated_height};
    }
    return {0, 0};
}

bool ThumbnailWindow::update_source_info(const WindowInfo& source) {
    if (!matches_source_identity(source)) return false;
    const SIZE previous_enumerated{
        positive_extent(source_.rect.left, source_.rect.right),
        positive_extent(source_.rect.top, source_.rect.bottom),
    };
    const SIZE current_enumerated{
        positive_extent(source.rect.left, source.rect.right),
        positive_extent(source.rect.top, source.rect.bottom),
    };
    const bool enumerated_size_changed =
        current_enumerated.cx > 0 &&
        current_enumerated.cy > 0 &&
        (previous_enumerated.cx <= 0 ||
         previous_enumerated.cy <= 0 ||
         current_enumerated.cx != previous_enumerated.cx ||
         current_enumerated.cy != previous_enumerated.cy);
    const SIZE previous_size = source_size_px();
    const bool overlay_changed =
        source_.title != source.title ||
        source_.process != source.process;
    source_ = source;
    SIZE live_size{};
    if (wgc_capture_) {
        live_size = wgc_capture_->latest_size();
    }
    const bool have_live_size =
        live_size.cx > 0 && live_size.cy > 0;
    if (enumerated_size_changed) {
        enumerated_size_dirty_ = true;
        if (!have_live_size) {
            frozen_frame_.reset();
            if (renderer_) renderer_->clear_source_cache();
        }
    }
    const SIZE current_size = source_size_px();
    const bool metrics_changed =
        current_size.cx > 0 && current_size.cy > 0 &&
        (current_size.cx != previous_size.cx ||
         current_size.cy != previous_size.cy);
    if (overlay_changed) request_render(DirtyReason::Overlay);
    return metrics_changed ||
           (enumerated_size_changed && !have_live_size);
}

void ThumbnailWindow::recognize_layout_source_size(SIZE size) {
    if (size.cx > 0 && size.cy > 0) {
        recognized_source_size_ = size;
    }
}

void ThumbnailWindow::acknowledge_source_metrics_layout() {
    if (!source_metrics_layout_pending_) return;
    if (recognized_source_size_.cx != pending_source_size_.cx ||
        recognized_source_size_.cy != pending_source_size_.cy) {
        return;
    }
    source_metrics_layout_pending_ = false;
    pending_source_size_ = {};
    request_render(DirtyReason::Frame | DirtyReason::Geometry);
}

bool ThumbnailWindow::matches_capture_owner(uint64_t owner_id) const {
    return owner_id != 0 && capture_owner_id_ == owner_id;
}

void ThumbnailWindow::set_selected(bool selected, bool repaint_after) {
    selected_ = selected;
    // Edición Vice: mientras está seleccionada, un temporizador propio pide
    // repintados Overlay para que el halo del marco respire (el pulso lo
    // mide el renderer con GetTickCount64).
    if (hwnd_) {
        if (selected_ && visible_) {
            SetTimer(hwnd_, TID_SELECTION_GLOW, 50, nullptr);
        } else {
            KillTimer(hwnd_, TID_SELECTION_GLOW);
        }
    }
    if (repaint_after) repaint();
}

void ThumbnailWindow::apply_config(const ThumbnailCfg& config) {
    const int previous_render_scale = cfg_.render_scale_percent;
    RECT current{};
    if (content_valid_) {
        current = content_screen_;
    } else {
        const int old_width =
            std::clamp(cfg_.size, kThumbnailSizeMin, kThumbnailSizeMax);
        const int old_height = (std::max)(
            1, static_cast<int>(old_width * (9.0 / 16.0) + 0.5));
        int old_pad_left = 0;
        int old_pad_top = 0;
        int old_pad_right = 0;
        int old_pad_bottom = 0;
        compute_overlay_padding(
            old_width, old_height,
            old_pad_left, old_pad_top, old_pad_right, old_pad_bottom);
        RECT outer{};
        if (hwnd_ && GetWindowRect(hwnd_, &outer)) {
            current = {
                bounded_coordinate(
                    static_cast<long long>(outer.left) + old_pad_left),
                bounded_coordinate(
                    static_cast<long long>(outer.top) + old_pad_top),
                bounded_coordinate(
                    static_cast<long long>(outer.right) - old_pad_right),
                bounded_coordinate(
                    static_cast<long long>(outer.bottom) - old_pad_bottom)
            };
        } else {
            current = {0, 0, old_width, old_height};
        }
    }

    cfg_ = config;
    cfg_.size = std::clamp(
        cfg_.size, kThumbnailSizeMin, kThumbnailSizeMax);
    if (renderer_ && renderer_->valid()) {
        if (renderer_->set_render_scale(
                cfg_.render_scale_percent) &&
            previous_render_scale !=
                cfg_.render_scale_percent) {
            reserved_render_width_ = 0;
            reserved_render_height_ = 0;
        }
    }

    const int width = static_cast<int>(
        (std::max)(1L, positive_extent(current.left, current.right)));
    const int height = static_cast<int>(
        (std::max)(1L, positive_extent(current.top, current.bottom)));
    set_rect(current.left, current.top, width, height, false, true);
    if (!visible_) {
        if (cfg_.keep_preloaded_when_hidden) {
            schedule_capture_resume();
        } else {
            suspend_wgc_capture(true);
        }
    }
    if (hwnd_) update_ram_timer(true);
}

bool ThumbnailWindow::stage_visibility(
    bool visible,
    WindowMove& move) {
    if (lifecycle_state_ == ThumbnailLifecycleState::Destroyed) return false;
    if (!hwnd_) return false;
    animating_in_ = false;
    animating_out_ = false;
    anim_progress_ = visible ? 1.0 : 0.0;
    visibility_animation_.cancel(anim_progress_);
    if (!visible) cancel_layout_animation();
    visible_ = visible;
    if (visible) {
        // Respetar Retiring: si una miniatura en retirada se mostrara, el
        // flujo de stop/reintentos depende de ese estado.
        if (lifecycle_state_ != ThumbnailLifecycleState::Retiring)
            lifecycle_state_ = ThumbnailLifecycleState::AttachedVisible;
        bool opacity_changed = false;
        if (renderer_ &&
            renderer_->set_opacity(
                1.0f, false, &opacity_changed) &&
            opacity_changed) {
            composition_geometry_changed_ = true;
        }
    } else {
        if (lifecycle_state_ != ThumbnailLifecycleState::Retiring) {
            lifecycle_state_ = ThumbnailLifecycleState::AttachedSuspended;
        }
    }
    move = {
        hwnd_,
        nullptr,
        {},
        static_cast<UINT>(
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE |
            (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW)),
    };
    return true;
}

void ThumbnailWindow::complete_visibility(bool visible) {
    if (!hwnd_ ||
        lifecycle_state_ == ThumbnailLifecycleState::Destroyed) {
        return;
    }
    update_ram_timer(visible);
    if (visible) {
        if (!renderer_ ||
            !renderer_->has_presented_content() ||
            dirty_reasons_.load(std::memory_order_acquire) != 0) {
            request_render(DirtyReason::Visibility);
        }
        schedule_capture_resume();
    } else {
        KillTimer(hwnd_, TID_PRESENT_RETRY);
        KillTimer(hwnd_, TID_FRAME_RETRY);
        suspend_wgc_capture(true);
    }
}

void ThumbnailWindow::set_visible(bool visible) {
    WindowMove move{};
    if (!stage_visibility(visible, move)) return;
    const WindowBatchApi api = win32_window_batch_api();
    bool applied = api.single && api.single(move);
    if (!applied) {
        ShowWindow(hwnd_, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
        applied = (IsWindowVisible(hwnd_) != FALSE) == visible;
    }
    if (applied) {
        complete_visibility(visible);
    } else {
        const bool actual = IsWindowVisible(hwnd_) != FALSE;
        WindowMove ignored{};
        stage_visibility(actual, ignored);
        complete_visibility(actual);
    }
}

void ThumbnailWindow::mark_retiring() {
    lifecycle_state_ = ThumbnailLifecycleState::Retiring;
    cancel_capture_recovery();
}

void ThumbnailWindow::repaint() {
    request_render(DirtyReason::Overlay);
}

void ThumbnailWindow::refresh_now() {
    request_render(
        DirtyReason::Frame | DirtyReason::Overlay);
}

void ThumbnailWindow::request_render(DirtyReason reason) {
    if (reason == DirtyReason::None ||
        !hwnd_ ||
        lifecycle_state_ ==
            ThumbnailLifecycleState::Destroyed) {
        return;
    }
    dirty_reasons_.fetch_or(
        static_cast<uint32_t>(reason),
        std::memory_order_acq_rel);
    if (!visible_ &&
        reason != DirtyReason::Visibility) {
        return;
    }

    bool expected = false;
    if (!render_message_pending_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
        return;
    }
    if (!PostMessageW(hwnd_, WM_STAGE_RENDER, 0, 0)) {
        render_message_pending_.store(
            false, std::memory_order_release);
    }
}

void ThumbnailWindow::process_render_request() {
    render_message_pending_.store(
        false, std::memory_order_release);
    if (animating_out_) return;
    const uint32_t dirty = dirty_reasons_.exchange(
        0, std::memory_order_acq_rel);
    if (!visible_ || dirty == 0) return;

    const bool wants_frame =
        (dirty &
         static_cast<uint32_t>(DirtyReason::Frame)) != 0;
    bool rendered = false;
    bool retry_needed = false;
    if (wants_frame) {
        rendered = consume_wgc_frame(false, &retry_needed);
    }
    if (!rendered && wgc_capture_ &&
        !source_metrics_layout_pending_ &&
        !retry_needed) {
        rendered = consume_wgc_frame(true, &retry_needed);
    }
    if (source_metrics_layout_pending_) return;
    if (retry_needed) {
        SetTimer(hwnd_, TID_FRAME_RETRY, 16, nullptr);
        return;
    }
    if (!rendered && !source_metrics_layout_pending_) {
        rendered = render_frozen_frame();
    }
    if (source_metrics_layout_pending_) return;
    if (!rendered) {
        render_gpu();
    }

    if (dirty_reasons_.load(std::memory_order_acquire) != 0) {
        request_render(DirtyReason::Overlay);
    }
}

bool ThumbnailWindow::initialize_renderer() {
    if (!hwnd_ || !graphics_ || !graphics_->valid()) return false;
    if (!renderer_) renderer_ = std::make_unique<ThumbnailRenderer>();
    const bool initialized = renderer_->initialize(
        hwnd_, graphics_, cfg_.render_scale_percent);
    if (initialized) {
        RECT client{};
        if (GetClientRect(hwnd_, &client)) {
            deferred_resize_.set_resource_size(
                static_cast<uint32_t>((std::max)(
                    1L, client.right - client.left)),
                static_cast<uint32_t>((std::max)(
                    1L, client.bottom - client.top)));
        }
    }
    return initialized;
}

void ThumbnailWindow::shutdown_renderer() {
    if (renderer_) renderer_->shutdown();
}

void ThumbnailWindow::release_graphics_resources() {
    frozen_frame_.reset();
    if (renderer_) renderer_->clear_source_cache();
    deferred_resize_.cancel();
    composition_geometry_changed_ = false;
    shutdown_renderer();
}

bool ThumbnailWindow::restart_graphics_resources() {
    device_lost_notified_ = false;
    if (!initialize_renderer()) return false;
    if (reserved_render_width_ > 0 &&
        reserved_render_height_ > 0) {
        if (!renderer_->reserve_backbuffer(
                reserved_render_width_,
                reserved_render_height_,
                false)) {
            reserved_render_width_ = 0;
            reserved_render_height_ = 0;
            return false;
        }
        composition_geometry_changed_ = true;
    }
    return true;
}

bool ThumbnailWindow::render_gpu(
    ID3D11Texture2D* source,
    const FrameIdentity* frame_identity,
    ID3D11Query* completion_query,
    bool* query_submitted) {
    if (!renderer_ || !renderer_->valid()) return false;

    ThumbnailRenderParams params{};
    params.content_rect_client = content_rect_client();
    params.close_rect = rc_close_;
    params.name_rect = rc_namebar_;
    params.ram_rect = rc_ram_;
    params.show_border = cfg_.show_border;
    params.border_thickness = cfg_.border_thickness;
    params.border_color = cfg_.border_color;
    params.show_frame = cfg_.show_frame;
    params.frame_thickness = cfg_.frame_thickness;
    params.frame_color = cfg_.frame_color;
    params.frame_style = cfg_.frame_style;
    params.name =
        source_.title.empty() ? source_.process : source_.title;
    params.fallback_name =
        source_.process.empty() ? params.name : source_.process;
    params.fallback_image_path = cfg_.fallback_image_path;
    params.show_name = cfg_.show_name;
    params.show_ram = cfg_.show_ram_counter;
    params.ram = ram_text_;
    params.show_close = cfg_.show_close_btn;
    params.selected = selected_;

    const bool rendered = renderer_->render(
        source,
        params,
        frame_identity,
        completion_query,
        query_submitted);
    if (rendered && hwnd_) {
        if (renderer_->present_deferred() &&
            visible_) {
            SetTimer(hwnd_, TID_PRESENT_RETRY, 16, nullptr);
        } else if (!renderer_->present_deferred()) {
            KillTimer(hwnd_, TID_PRESENT_RETRY);
        }
    }
    if (!rendered && controller_notify_wnd_ &&
        graphics_ && graphics_->device_lost() &&
        !device_lost_notified_) {
        device_lost_notified_ = post_device_lost_notification(
            controller_notify_wnd_, graphics_);
    }
    return rendered;
}

void ThumbnailWindow::start_wgc_capture() {
    if ((!visible_ && !cfg_.keep_preloaded_when_hidden) ||
        lifecycle_state_ == ThumbnailLifecycleState::Retiring ||
        lifecycle_state_ == ThumbnailLifecycleState::Destroyed) {
        cancel_capture_recovery();
        return;
    }
    if (capture_retry_due_ms_ != 0) {
        const ULONGLONG now = GetTickCount64();
        if (now < capture_retry_due_ms_) {
            const ULONGLONG remaining = capture_retry_due_ms_ - now;
            schedule_capture_resume(static_cast<UINT>((std::min)(
                remaining,
                static_cast<ULONGLONG>(
                    (std::numeric_limits<UINT>::max)()))));
            return;
        }
        capture_retry_due_ms_ = 0;
    }
    if (wgc_capture_ && wgc_capture_->running()) {
        wgc_capture_->set_frame_copy_enabled(
            visible_ || cfg_.keep_preloaded_when_hidden,
            visible_ ? 0 : kHiddenPreloadIntervalMs);
        wgc_capture_->set_frame_notifications_enabled(visible_);
        if ((!visible_ && wgc_capture_->has_unconsumed_frame(0)) ||
            live_frame_gate_.consumed_generation() != 0) {
            cancel_capture_recovery();
        } else if (!capture_recovery_.waiting_for_first_frame()) {
            arm_capture_watchdog();
        }
        return;
    }
    // Retiro asincrono (mismo patron que suspend_wgc_capture y el watchdog):
    // el stop sincrono puede bloquear el hilo UI en el writer gate de la
    // sesion vieja aunque ya no este corriendo (close_and_wait sin timeout).
    retire_wgc_capture(false, true);
    consumed_generation_ = 0;
    if (!graphics_ || !graphics_->valid()) {
        schedule_capture_retry();
        return;
    }
    if (!hwnd_ || !IsWindow(hwnd_) || !IsWindow(source_.hwnd)) {
        cancel_capture_recovery();
        return;
    }
    DWORD source_pid = 0;
    GetWindowThreadProcessId(source_.hwnd, &source_pid);
    if (source_pid == 0 || source_pid != source_.pid) {
        cancel_capture_recovery();
        return;
    }

    auto session = std::make_shared<WgcCaptureSession>(
        source_.hwnd,
        source_.pid,
        capture_owner_id_,
        graphics_,
        hwnd_,
        controller_notify_wnd_);
    session->set_frame_copy_enabled(
        visible_ || cfg_.keep_preloaded_when_hidden,
        visible_ ? 0 : kHiddenPreloadIntervalMs);
    session->set_frame_notifications_enabled(visible_);
    if (session->start()) {
        wgc_capture_ = std::move(session);
        live_frame_gate_.activate(
            wgc_capture_->session_id(),
            graphics_->generation());
        capture_render_retry_attempted_ = false;
        arm_capture_watchdog();
    } else {
        schedule_capture_retry();
    }
}

void ThumbnailWindow::retire_wgc_capture(
    bool keep_frozen_frame,
    bool asynchronous) {
    if (!wgc_capture_) {
        consumed_generation_ = 0;
        live_frame_gate_.reset();
        return;
    }
    wgc_capture_->set_frame_notifications_enabled(false);
    wgc_capture_->set_frame_copy_enabled(false);
    if (keep_frozen_frame && graphics_ &&
        graphics_->valid()) {
        WgcFrameLease frozen =
            wgc_capture_->acquire_frozen_frame();
        if (frozen &&
            frozen.identity().graphics_generation ==
                graphics_->generation()) {
            frozen_frame_ =
                std::make_unique<WgcFrameLease>(
                    std::move(frozen));
        }
    }
    auto retiring_capture = std::move(wgc_capture_);
    consumed_generation_ = 0;
    live_frame_gate_.reset();
    if (asynchronous) {
        stop_capture_async(
            std::move(retiring_capture),
            capture_stop_coordinator_);
    } else {
        retiring_capture->stop();
    }
}

void ThumbnailWindow::suspend_wgc_capture(
    bool keep_frozen_frame) {
    if (!wgc_capture_) {
        if (!cfg_.keep_preloaded_when_hidden) {
            cancel_capture_recovery();
        } else {
            schedule_capture_retry();
        }
        return;
    }
    wgc_capture_->set_frame_notifications_enabled(false);
    if (cfg_.keep_preloaded_when_hidden &&
        lifecycle_state_ != ThumbnailLifecycleState::Retiring &&
        lifecycle_state_ != ThumbnailLifecycleState::Destroyed) {
        wgc_capture_->set_frame_copy_enabled(
            true, kHiddenPreloadIntervalMs);
        if (wgc_capture_->has_unconsumed_frame(0)) {
            cancel_capture_recovery();
        } else if (!capture_recovery_.waiting_for_first_frame()) {
            arm_capture_watchdog();
        }
        return;
    }
    cancel_capture_recovery();
    retire_wgc_capture(keep_frozen_frame, true);
}

void ThumbnailWindow::resume_wgc_capture() {
    if (!visible_ &&
        !cfg_.keep_preloaded_when_hidden) {
        return;
    }
    if (frozen_frame_ && graphics_ &&
        frozen_frame_->identity().graphics_generation !=
            graphics_->generation()) {
        frozen_frame_.reset();
        if (renderer_) renderer_->clear_source_cache();
    }
    start_wgc_capture();
}

void ThumbnailWindow::schedule_capture_resume(UINT delay_ms) {
    if (hwnd_ && events_) {
        events_->on_thumb_capture_resume_requested(this, delay_ms);
    }
}

void ThumbnailWindow::schedule_capture_retry() {
    if (!hwnd_ ||
        (!visible_ && !cfg_.keep_preloaded_when_hidden) ||
        lifecycle_state_ == ThumbnailLifecycleState::Retiring ||
        lifecycle_state_ == ThumbnailLifecycleState::Destroyed) {
        cancel_capture_recovery();
        return;
    }
    KillTimer(hwnd_, TID_CAPTURE_WATCHDOG);
    KillTimer(hwnd_, TID_CAPTURE_RETRY);
    capture_watchdog_session_id_ = 0;
    capture_watchdog_due_ms_ = 0;
    capture_render_retry_attempted_ = false;
    const UINT delay = capture_recovery_.next_retry_delay_ms();
    capture_retry_due_ms_ = GetTickCount64() + delay;
    if (!SetTimer(hwnd_, TID_CAPTURE_RETRY, delay, nullptr)) {
        schedule_capture_resume(delay);
    }
}

void ThumbnailWindow::arm_capture_watchdog() {
    if (!hwnd_ || !wgc_capture_ || !wgc_capture_->running()) return;
    KillTimer(hwnd_, TID_CAPTURE_RETRY);
    KillTimer(hwnd_, TID_CAPTURE_WATCHDOG);
    capture_retry_due_ms_ = 0;
    capture_watchdog_session_id_ = wgc_capture_->session_id();
    const ULONGLONG now = GetTickCount64();
    capture_recovery_.mark_capture_started(now);
    capture_watchdog_due_ms_ =
        now + CaptureRecoveryState::kFirstFrameTimeoutMs;
    if (!SetTimer(
            hwnd_,
            TID_CAPTURE_WATCHDOG,
            CaptureRecoveryState::kFirstFrameTimeoutMs,
            nullptr)) {
        capture_watchdog_due_ms_ = 0;
        // Retiro asincrono, como el resto de caminos de watchdog
        // (ThumbnailWindowInteraction): el stop sincrono puede bloquear el
        // hilo de la ventana en el writer gate de la sesion.
        retire_wgc_capture(true, true);
        schedule_capture_retry();
    }
}

void ThumbnailWindow::cancel_capture_recovery() {
    if (hwnd_) {
        KillTimer(hwnd_, TID_CAPTURE_RETRY);
        KillTimer(hwnd_, TID_CAPTURE_WATCHDOG);
    }
    capture_recovery_.reset();
    capture_render_retry_attempted_ = false;
    capture_watchdog_session_id_ = 0;
    capture_retry_due_ms_ = 0;
    capture_watchdog_due_ms_ = 0;
}

void ThumbnailWindow::observe_source_size(SIZE size) {
    if (size.cx <= 0 || size.cy <= 0) return;
    if (source_metrics_layout_pending_ &&
        pending_source_size_.cx == size.cx &&
        pending_source_size_.cy == size.cy) {
        return;
    }
    if (!source_metrics_layout_pending_ &&
        recognized_source_size_.cx == size.cx &&
        recognized_source_size_.cy == size.cy) {
        return;
    }
    pending_source_size_ = size;
    source_metrics_layout_pending_ = true;
    if (events_) events_->on_thumb_source_metrics_changed(this);
}

bool ThumbnailWindow::render_frozen_frame() {
    if (!visible_ ||
        !frozen_frame_ ||
        !*frozen_frame_ ||
        !graphics_ ||
        frozen_frame_->identity().graphics_generation !=
            graphics_->generation()) {
        return false;
    }
    const SIZE size = frozen_frame_->size();
    if (size.cx > 0 && size.cy > 0 &&
        (recognized_source_size_.cx != size.cx ||
         recognized_source_size_.cy != size.cy)) {
        frozen_frame_.reset();
        if (renderer_) renderer_->clear_source_cache();
        return false;
    }
    const bool rendered = render_gpu(
        frozen_frame_->texture(),
        &frozen_frame_->identity(),
        nullptr,
        nullptr);
    if (rendered) observe_source_size(size);
    return rendered;
}

void ThumbnailWindow::stop_capture() {
    cancel_capture_recovery();
    if (!wgc_capture_) {
        consumed_generation_ = 0;
        live_frame_gate_.reset();
        return;
    }
    // Ruta usada por destroy()/WM_DESTROY: el stop síncrono bloquearía al
    // hilo UI en el writer gate (ver nota en ImmersiveCarousel), así que se
    // difiere al pool con el coordinador; stop_all_captures_bounded() y
    // shutdown() ya esperan al coordinador tras llamar aquí.
    stop_capture_async(
        std::move(wgc_capture_),
        capture_stop_coordinator_);
    consumed_generation_ = 0;
    live_frame_gate_.reset();
}

void ThumbnailWindow::restart_capture() {
    if (visible_ || cfg_.keep_preloaded_when_hidden) {
        resume_wgc_capture();
    }
}

bool ThumbnailWindow::consume_wgc_frame(
    bool force_latest,
    bool* retry_needed) {
    if (retry_needed) *retry_needed = false;
    if (!wgc_capture_ || !renderer_ || !renderer_->valid()) return false;

    wgc_capture_->acknowledge_frame_notification();
    bool gpu_busy = false;
    WgcFrameLease lease = wgc_capture_->acquire_latest_frame(
        consumed_generation_,
        !force_latest,
        &gpu_busy);
    if (!lease) {
        if (retry_needed) *retry_needed = gpu_busy;
        return false;
    }

    const FrameIdentity identity = lease.identity();
    const SIZE source_size = lease.size();
    const bool is_new_frame =
        live_frame_gate_.accepts(identity);
    const bool is_current_frame =
        force_latest &&
        live_frame_gate_.matches_current(identity);
    if (!is_new_frame && !is_current_frame) {
        lease.complete_gpu_read(false);
        return false;
    }
    if (source_size.cx > 0 && source_size.cy > 0) {
        enumerated_size_dirty_ = false;
    }
    if (source_size.cx > 0 && source_size.cy > 0 &&
        (recognized_source_size_.cx != source_size.cx ||
         recognized_source_size_.cy != source_size.cy)) {
        observe_source_size(source_size);
        lease.complete_gpu_read(false);
        return false;
    }
    bool query_submitted = false;
    const bool frame_consumed = render_gpu(
        lease.texture(),
        &identity,
        lease.completion_query(),
        &query_submitted);
    lease.complete_gpu_read(query_submitted);
    const bool source_drawn = frame_consumed && query_submitted;
    if (!source_drawn) {
        if (retry_needed) *retry_needed = true;
        return false;
    }
    cancel_capture_recovery();
    if (is_new_frame) {
        consumed_generation_ = identity.frame_generation;
        live_frame_gate_.mark_consumed(identity);
        frozen_frame_.reset();
        observe_source_size(source_size);
    }
    if (is_new_frame &&
        wgc_capture_->has_unconsumed_frame(consumed_generation_)) {
        wgc_capture_->post_frame_notification_if_needed();
    }
    return true;
}

}
