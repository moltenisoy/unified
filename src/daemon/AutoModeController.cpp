#include "AutoModeController.h"
#include "GraphicsDevice.h"
#include "WgcCaptureSession.h"
#include "common/Win32Util.h"
#include "common/WindowEnumerator.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>
#include <windows.h>

namespace stage {

namespace {

// Plazo maximo de espera de stops asincronos fuera del apagado final; si
// expira, la operacion se difiere en lugar de bloquear el hilo de UI.
constexpr DWORD kCaptureStopWaitMs = 2000;
constexpr ULONGLONG kCaptureStopRetryDelayMs = 50;
// Plazo maximo de espera de stops asincronos durante el apagado final;
// expirado el plazo se abandona la espera (memory-safe) y se continua.
constexpr DWORD kCaptureStopShutdownWaitMs = 5000;
// Backoff del reintento de recovery del dispositivo grafico cuando
// initialize() falla tras shutdown(): 5 s duplicando hasta 60 s.
constexpr ULONGLONG kGraphicsRecoveryRetryBaseMs = 5000;
constexpr ULONGLONG kGraphicsRecoveryRetryMaxMs = 60000;

// SetForegroundWindow falla en silencio cuando el foreground lock del shell
// retiene el cambio para un proceso de fondo; el fallback clasico conecta
// temporalmente la cola de input con el hilo del objetivo.
bool bring_window_to_foreground(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    if (SetForegroundWindow(hwnd) ||
        GetForegroundWindow() == hwnd) {
        return true;
    }
    const DWORD target_thread_id =
        GetWindowThreadProcessId(hwnd, nullptr);
    const HWND current_fg = GetForegroundWindow();
    const DWORD fg_thread_id =
        current_fg ? GetWindowThreadProcessId(current_fg, nullptr) : 0;
    const DWORD own_thread_id = GetCurrentThreadId();
    const bool attach_fg =
        fg_thread_id != 0 &&
        fg_thread_id != own_thread_id &&
        AttachThreadInput(own_thread_id, fg_thread_id, TRUE) != 0;
    const bool attach_target =
        target_thread_id != 0 &&
        target_thread_id != own_thread_id &&
        AttachThreadInput(own_thread_id, target_thread_id, TRUE) != 0;
    const bool ok = SetForegroundWindow(hwnd) ||
                    GetForegroundWindow() == hwnd;
    if (attach_target) {
        AttachThreadInput(own_thread_id, target_thread_id, FALSE);
    }
    if (attach_fg) {
        AttachThreadInput(own_thread_id, fg_thread_id, FALSE);
    }
    return ok;
}

}

AutoModeController::AutoModeController(HINSTANCE inst, HWND notify_wnd)
    : inst_(inst), notify_wnd_(notify_wnd),
      graphics_device_(std::make_shared<GraphicsDevice>()),
      capture_stop_coordinator_(
          std::make_shared<CaptureStopCoordinator>()) {
    graphics_device_->initialize();
    immersive_ = std::make_unique<ImmersiveCarousel>(
        inst_, notify_wnd_, graphics_device_, this);
}

AutoModeController::~AutoModeController() {
    shutdown();
}

bool AutoModeController::stop_all_captures_bounded() {
    for (auto& kv : thumbs_) {
        if (kv.second) {
            kv.second->stop_capture();
        }
    }
    for (auto& kv : retiring_thumbs_) {
        if (kv.second) {
            kv.second->stop_capture();
        }
    }
    if (!capture_stop_coordinator_ ||
        capture_stop_coordinator_->wait_for(
            std::chrono::milliseconds(kCaptureStopWaitMs))) {
        return true;
    }
    // Stops aun en vuelo tras el plazo: reintento diferido con el patron
    // habitual del controller (flag pendiente + planificador que re-postea
    // al hilo de la ventana de notificacion).
    capture_stop_retry_pending_ = true;
    capture_stop_retry_after_ms_ =
        GetTickCount64() + kCaptureStopRetryDelayMs;
    ensure_animation_scheduler();
    return false;
}

void AutoModeController::shutdown() {
    if (shutting_down_) return;
    shutting_down_ = true;
    if (immersive_) immersive_->shutdown();
    stop_scroll_animation();
    cancel_timer_queue_timer_safe(animation_timer_);
    if (animation_fallback_timer_active_ && notify_wnd_) {
        KillTimer(notify_wnd_, kAnimationFallbackTimerId);
        animation_fallback_timer_active_ = false;
    }
    animation_signal_.acknowledge();
    cancel_timer_queue_timer_safe(refresh_timer_);
    if (refresh_fallback_timer_active_ && notify_wnd_) {
        KillTimer(notify_wnd_, kRefreshFallbackTimerId);
        refresh_fallback_timer_active_ = false;
    }
    refresh_signal_.acknowledge();
    capture_resume_signal_.acknowledge();
    capture_resume_queue_.clear();
    capture_resume_source_due_ms_.clear();
    capture_resume_due_ms_ = 0;
    capture_resume_not_before_ms_ = 0;
    source_metrics_signal_.acknowledge();
    composition_commit_retry_pending_ = false;
    layout_retry_pending_ = false;
    force_graphics_recovery_pending_ = false;
    capture_stop_retry_pending_ = false;
    capture_stop_retry_after_ms_ = 0;
    graphics_recovery_retry_pending_ = false;
    graphics_recovery_retry_after_ms_ = 0;
    graphics_recovery_retry_backoff_ms_ = 0;
    composition_retry_attempts_ = 0;
    layout_retry_attempts_ = 0;
    composition_retry_after_ms_ = 0;
    layout_retry_after_ms_ = 0;
    visibility_retry_targets_.clear();
    visibility_retry_after_ms_ = 0;
    visibility_retry_attempts_ = 0;
    visible_ = false;
    for (auto& kv : thumbs_) {
        if (kv.second) {
            kv.second->stop_capture();
        }
    }
    for (auto& kv : retiring_thumbs_) {
        if (kv.second) {
            kv.second->stop_capture();
        }
    }
    if (capture_stop_coordinator_) {
        // Espera acotada: el stop de una sesion puede quedar clavado en el
        // writer gate y shutdown() no debe colgar indefinidamente el hilo.
        // Abandonar la espera es memory-safe: los trabajos del pool solo
        // retienen shared_ptr de la sesion y del coordinador, que se liberan
        // solos al terminar el callback.
        if (!capture_stop_coordinator_->wait_for(
                std::chrono::milliseconds(kCaptureStopShutdownWaitMs))) {
            OutputDebugStringW(
                L"Stage: shutdown abandona la espera de stops de captura "
                L"tras el plazo\n");
        }
    }
    for (auto& kv : thumbs_) {
        if (kv.second) {
            kv.second->set_visible(false);
            kv.second->release_graphics_resources();
        }
    }
    for (auto& kv : retiring_thumbs_) {
        if (kv.second) {
            kv.second->set_visible(false);
            kv.second->release_graphics_resources();
        }
    }
    if (graphics_device_) graphics_device_->shutdown();
}

void AutoModeController::clear_classic_mode() {
    stop_scroll_animation();
    capture_resume_signal_.acknowledge();
    capture_resume_queue_.clear();
    capture_resume_source_due_ms_.clear();
    capture_resume_due_ms_ = 0;
    capture_resume_not_before_ms_ = 0;
    visibility_retry_targets_.clear();
    fresh_thumbs_.clear();

    if (!stop_all_captures_bounded()) {
        // Stops en vuelo tras el plazo: se difiere el desmontaje al
        // planificador de animacion en lugar de bloquear el hilo de UI.
        // No se pisa capture_stop_retry_recovery_: si un recovery armado
        // por recover_graphics_device() sigue pendiente, el reintento
        // diferido debe servir la reconstruccion del dispositivo (que
        // subsume este desmontaje), no repetirlo y perder el recovery. El
        // flag se limpia al consumir el reintento (handle_animation_message).
        return;
    }
    for (auto& entry : thumbs_) {
        if (!entry.second) continue;
        entry.second->set_visible(false);
        entry.second->release_graphics_resources();
    }
    for (auto& entry : retiring_thumbs_) {
        if (!entry.second) continue;
        entry.second->set_visible(false);
        entry.second->release_graphics_resources();
    }
    thumbs_.clear();
    retiring_thumbs_.clear();
    thumb_order_.clear();
    last_z_order_.clear();
    desired_z_order_.clear();
    carousel_base_sizes_.clear();
    selected_index_ = -1;
    alttab_active_ = false;
}

std::vector<ThumbnailWindow*> AutoModeController::ordered_thumbs() const {
    std::vector<ThumbnailWindow*> v;
    v.reserve(thumbs_.size());
    for (HWND source : thumb_order_) {
        auto it = thumbs_.find(source);
        if (it != thumbs_.end() && it->second) {
            v.push_back(it->second.get());
        }
    }
    return v;
}

void AutoModeController::set_visibility_batch(
    const std::vector<ThumbnailWindow*>& thumbs,
    bool visible) {
    std::vector<WindowMove> moves;
    std::vector<ThumbnailWindow*> staged;
    moves.reserve(thumbs.size());
    staged.reserve(thumbs.size());
    for (ThumbnailWindow* thumb : thumbs) {
        if (!thumb) continue;
        WindowMove move{};
        if (thumb->stage_visibility(visible, move)) {
            moves.push_back(move);
            staged.push_back(thumb);
        }
    }
    const WindowBatchResult result =
        execute_window_batch(moves, win32_window_batch_api());
    const bool retry_was_empty =
        visibility_retry_targets_.empty();
    for (ThumbnailWindow* thumb : staged) {
        if (!thumb) continue;
        bool applied = result.success ||
                       (IsWindowVisible(thumb->hwnd()) != FALSE) ==
                           visible;
        if (!applied) {
            ShowWindow(
                thumb->hwnd(),
                visible ? SW_SHOWNOACTIVATE : SW_HIDE);
            applied =
                (IsWindowVisible(thumb->hwnd()) != FALSE) == visible;
        }
        if (applied) {
            thumb->complete_visibility(visible);
            visibility_retry_targets_.erase(thumb->hwnd());
        } else {
            const bool actual =
                IsWindowVisible(thumb->hwnd()) != FALSE;
            WindowMove ignored{};
            thumb->stage_visibility(actual, ignored);
            thumb->complete_visibility(actual);
            visibility_retry_targets_[thumb->hwnd()] = visible;
        }
    }
    if (!staged.empty()) {
        // Mostrar/ocultar miniaturas cambia el rect ocupado que alimenta la
        // zona de rueda cacheada: invalidar (igual que relayout_carousel).
        invalidate_scroll_zone_cache();
    }
    if (!visibility_retry_targets_.empty()) {
        if (retry_was_empty) visibility_retry_attempts_ = 0;
        visibility_retry_after_ms_ = GetTickCount64() + 50;
        ensure_animation_scheduler();
    } else {
        visibility_retry_after_ms_ = 0;
        visibility_retry_attempts_ = 0;
    }
}

void AutoModeController::retry_visibility_updates() {
    if (visibility_retry_targets_.empty()) return;
    if (visibility_retry_after_ms_ != 0 &&
        GetTickCount64() < visibility_retry_after_ms_) {
        return;
    }

    std::vector<ThumbnailWindow*> show_targets;
    std::vector<ThumbnailWindow*> hide_targets;
    const std::vector<ThumbnailWindow*> snapshot =
        animation_snapshot();
    bool waiting_for_animation = false;
    for (auto it = visibility_retry_targets_.begin();
         it != visibility_retry_targets_.end();) {
        const auto found = std::find_if(
            snapshot.begin(),
            snapshot.end(),
            [it](ThumbnailWindow* thumb) {
                return thumb && thumb->hwnd() == it->first;
            });
        if (found == snapshot.end()) {
            it = visibility_retry_targets_.erase(it);
            continue;
        }
        ThumbnailWindow* thumb = *found;
        if (thumb->has_active_visibility_animation()) {
            waiting_for_animation = true;
        } else if (it->second) {
            show_targets.push_back(thumb);
        } else {
            hide_targets.push_back(thumb);
        }
        ++it;
    }
    if (show_targets.empty() && hide_targets.empty()) {
        visibility_retry_after_ms_ =
            waiting_for_animation ? GetTickCount64() + 16 : 0;
        return;
    }

    ++visibility_retry_attempts_;
    set_visibility_batch(show_targets, true);
    set_visibility_batch(hide_targets, false);
    if (!visibility_retry_targets_.empty() &&
        visibility_retry_attempts_ >= 8) {
        visibility_retry_targets_.clear();
        visibility_retry_after_ms_ = 0;
        visibility_retry_attempts_ = 0;
        last_window_sync_ms_ = 0;
    }
}

bool AutoModeController::commit_composition_now() {
    if (!graphics_device_) {
        composition_commit_retry_pending_ = false;
        return false;
    }
    const ULONGLONG now = GetTickCount64();
    if (composition_commit_retry_pending_ &&
        composition_retry_after_ms_ != 0 &&
        now < composition_retry_after_ms_) {
        return false;
    }
    if (graphics_device_->commit_composition()) {
        composition_commit_retry_pending_ = false;
        composition_retry_attempts_ = 0;
        composition_retry_after_ms_ = 0;
        return true;
    }
    composition_commit_retry_pending_ = true;
    ++composition_retry_attempts_;
    const UINT shift = (std::min)(composition_retry_attempts_ - 1, 5u);
    const ULONGLONG delay = (std::min)(
        500ULL,
        16ULL << shift);
    composition_retry_after_ms_ = now + delay;
    ensure_animation_scheduler();
    if ((graphics_device_->device_lost() ||
         composition_retry_attempts_ >= 8) &&
        notify_wnd_) {
        force_graphics_recovery_pending_ = true;
        PostMessageW(
            notify_wnd_,
            WM_STAGE_DEVICE_LOST,
            static_cast<WPARAM>(graphics_device_->generation()),
            static_cast<LPARAM>(
                graphics_device_->device_removed_reason()));
    }
    return false;
}

void AutoModeController::queue_capture_resume(
    ThumbnailWindow* thumb,
    UINT delay_ms) {
    if (!thumb || shutting_down_) return;
    const HWND source = thumb->source_hwnd();
    if (!source) return;
    const ULONGLONG requested_due =
        GetTickCount64() + static_cast<ULONGLONG>(delay_ms);
    const auto inserted = capture_resume_source_due_ms_.emplace(
        source,
        requested_due);
    if (!inserted.second && delay_ms != 0) {
        inserted.first->second = (std::max)(
            inserted.first->second,
            requested_due);
    }
    if (std::find(
            capture_resume_queue_.begin(),
            capture_resume_queue_.end(),
            source) == capture_resume_queue_.end()) {
        capture_resume_queue_.push_back(source);
    }
    if (!recovering_graphics_device_) {
        schedule_capture_resume(0);
    }
}

void AutoModeController::schedule_capture_resume(UINT delay_ms) {
    if (capture_resume_queue_.empty() ||
        !notify_wnd_ ||
        shutting_down_ ||
        recovering_graphics_device_) {
        return;
    }
    const ULONGLONG requested_due =
        GetTickCount64() + static_cast<ULONGLONG>(delay_ms);
    ULONGLONG due = 0;
    for (HWND source : capture_resume_queue_) {
        const auto source_due =
            capture_resume_source_due_ms_.find(source);
        const ULONGLONG candidate = (std::max)(
            source_due != capture_resume_source_due_ms_.end()
                ? source_due->second
                : requested_due,
            capture_resume_not_before_ms_);
        if (due == 0 || candidate < due) due = candidate;
    }
    if (due == 0) due = requested_due;
    capture_resume_due_ms_ = (std::max)(due, requested_due);
    capture_resume_signal_.request();
    ensure_animation_scheduler();
}

void AutoModeController::handle_capture_resume_message() {
    if (!capture_resume_signal_.pending()) return;
    if (shutting_down_ || recovering_graphics_device_) return;
    const ULONGLONG now = GetTickCount64();
    if (capture_resume_due_ms_ != 0 &&
        now < capture_resume_due_ms_) {
        ensure_animation_scheduler();
        return;
    }

    capture_resume_signal_.acknowledge();
    capture_resume_due_ms_ = 0;
    ThumbnailWindow* next = nullptr;
    for (auto request = capture_resume_queue_.begin();
         request != capture_resume_queue_.end();) {
        const HWND source = *request;
        const auto current = thumbs_.find(source);
        if (current == thumbs_.end() || !current->second) {
            capture_resume_source_due_ms_.erase(source);
            request = capture_resume_queue_.erase(request);
            continue;
        }
        const auto source_due =
            capture_resume_source_due_ms_.find(source);
        const ULONGLONG effective_due = (std::max)(
            source_due != capture_resume_source_due_ms_.end()
                ? source_due->second
                : 0,
            capture_resume_not_before_ms_);
        if (now < effective_due) {
            ++request;
            continue;
        }
        next = current->second.get();
        capture_resume_source_due_ms_.erase(source);
        capture_resume_queue_.erase(request);
        break;
    }
    if (next) next->restart_capture();
    if (!capture_resume_queue_.empty()) {
        schedule_capture_resume(next ? 16 : 0);
    } else {
        capture_resume_source_due_ms_.clear();
    }
}

void AutoModeController::set_config(const Config& cfg) {
    const bool was_visible = visible_;
    stop_scroll_animation();
    cfg_ = cfg;
    // Los parametros de la zona de rueda (borde/profundidad/margen/separacion)
    // pueden haber cambiado: invalida la cache que consulta el hook LL.
    invalidate_scroll_zone_cache();
    cfg_.carousel.edge = static_cast<ScreenEdge>((std::clamp)(
        static_cast<int>(cfg_.carousel.edge), 0, 3));
    cfg_.carousel.scroll_steps =
        (std::clamp)(cfg_.carousel.scroll_steps, 1, 10000);
    cfg_.carousel.scroll_zone_depth_px =
        (std::clamp)(cfg_.carousel.scroll_zone_depth_px, 1, 10000);
    cfg_.thumb.size = (std::clamp)(
        cfg_.thumb.size, kThumbnailSizeMin, kThumbnailSizeMax);
    cfg_.thumb.spacing = (std::clamp)(cfg_.thumb.spacing, 0, 10000);
    cfg_.thumb.margin = (std::clamp)(cfg_.thumb.margin, 0, 10000);
    cfg_.carousel.smoothness = std::isfinite(cfg_.carousel.smoothness)
        ? (std::clamp)(cfg_.carousel.smoothness,
                       kCarouselSmoothnessMin, kCarouselSmoothnessMax)
        : 0.30;
    cfg_.carousel.zoom_factor = std::isfinite(cfg_.carousel.zoom_factor)
        ? (std::clamp)(cfg_.carousel.zoom_factor, 1.0, 10.0)
        : 1.6;

    if (immersive_) immersive_->set_config(cfg_);
    if (immersive_mode()) {
        clear_classic_mode();
        visible_ = was_visible && immersive_ && immersive_->show();
    } else {
        if (immersive_) immersive_->hide();
        visible_ = was_visible;

        apply_config_to_all();
        if (visible_) {
            resync_light();
            last_window_sync_ms_ = GetTickCount64();
            relayout();
            animate_entry_for(fresh_thumbs_);
            fresh_thumbs_.clear();
        } else {
            fresh_thumbs_.clear();
            if (resync_light()) relayout();
            last_window_sync_ms_ = GetTickCount64();
            fresh_thumbs_.clear();
        }
    }

    cancel_timer_queue_timer_safe(refresh_timer_);
    refresh_signal_.acknowledge();
    if (refresh_fallback_timer_active_ && notify_wnd_) {
        KillTimer(notify_wnd_, kRefreshFallbackTimerId);
        refresh_fallback_timer_active_ = false;
    }
    constexpr UINT interval = 250;
    if (!CreateTimerQueueTimer(&refresh_timer_, nullptr, &refresh_cb, this,
                               interval, interval, WT_EXECUTEDEFAULT)) {
        refresh_timer_ = nullptr;
        // Sin tick de refresco, on_refresh_tick deja de existir: ni el
        // resync de ventanas ni el reintento de recovery de R4 volverían a
        // dispararse. Fallback a SetTimer de la ventana de notificación
        // (mismo patrón que ensure_animation_scheduler con
        // kAnimationFallbackTimerId).
        refresh_fallback_timer_active_ =
            notify_wnd_ &&
            SetTimer(notify_wnd_, kRefreshFallbackTimerId, interval, nullptr);
    }
}

VOID CALLBACK AutoModeController::refresh_cb(PVOID p, BOOLEAN) {
    auto* self = reinterpret_cast<AutoModeController*>(p);
    if (self && self->notify_wnd_ &&
        self->refresh_signal_.request() &&
        !PostMessageW(self->notify_wnd_, kMsgRefresh, 0, 0)) {
        self->refresh_signal_.acknowledge();
    }
}

void AutoModeController::on_refresh_tick() {
    // Reintento de recovery tras un initialize() fallido, servido desde el
    // tick de refresco (250 ms, siempre activo, visible u oculto) para que
    // el planificador de animacion de 16 ms pueda dormirse durante la
    // espera del backoff (5 s -> 60 s). Si vuelve a fallar,
    // recover_graphics_device() re-arma el flag con el siguiente escalon.
    if (graphics_recovery_retry_pending_) {
        if (graphics_recovery_retry_after_ms_ == 0 ||
            GetTickCount64() >= graphics_recovery_retry_after_ms_) {
            graphics_recovery_retry_pending_ = false;
            graphics_recovery_retry_after_ms_ = 0;
            recover_graphics_device();
            // recover_graphics_device() reconstruye thumbs_/immersive_ y el
            // pipeline: dejar el resto del tick para la siguiente pasada.
        }
        // Mientras el recovery queda pendiente el pipeline esta muerto:
        // no refrescar ni resincronizar sobre un immersive_/thumbs_ ya
        // desmontado.
        return;
    }
    if (immersive_mode()) {
        if (visible_ && immersive_) immersive_->refresh_windows();
        return;
    }
    bool visual_transition = scroll_animating_;
    for (ThumbnailWindow* thumb : animation_snapshot()) {
        if (thumb && thumb->has_active_animation()) {
            visual_transition = true;
            break;
        }
    }
    if (visual_transition) {
        prune_retiring();
        return;
    }

    const ULONGLONG now = GetTickCount64();
    const ULONGLONG sync_interval = visible_ ? 1000 : 2000;
    if (now - last_window_sync_ms_ >= sync_interval) {
        last_window_sync_ms_ = now;
        fresh_thumbs_.clear();
        if (resync_light()) {
            stop_scroll_animation();
            relayout(visible_);
            if (visible_) animate_entry_for(fresh_thumbs_);
        }
        fresh_thumbs_.clear();
    }
    prune_retiring();
}

void AutoModeController::handle_refresh_message() {
    refresh_signal_.acknowledge();
    on_refresh_tick();
}

void AutoModeController::recover_graphics_device() {
    if (shutting_down_ ||
        recovering_graphics_device_ ||
        !graphics_device_) {
        return;
    }

    if (graphics_device_->valid() &&
        !graphics_device_->device_lost() &&
        !force_graphics_recovery_pending_) {
        return;
    }

    recovering_graphics_device_ = true;
    const bool restore_immersive =
        immersive_mode() && visible_ && immersive_ && immersive_->visible();
    // Some sources call shutdown() again through the destructor of the old
    // object right below; it is idempotent by design (shutting_down_ guard).
    if (immersive_) immersive_->shutdown();
    force_graphics_recovery_pending_ = false;
    composition_commit_retry_pending_ = false;
    composition_retry_attempts_ = 0;
    composition_retry_after_ms_ = 0;
    clear_layout_retry();
    capture_resume_signal_.acknowledge();
    capture_resume_queue_.clear();
    capture_resume_source_due_ms_.clear();
    capture_resume_due_ms_ = 0;

    if (!stop_all_captures_bounded()) {
        // Stops en vuelo tras el plazo: reintento diferido via el
        // planificador de animacion. Se restaura el motivo de forzado y se
        // libera el guard para que la reentrada no descarte el recovery.
        capture_stop_retry_recovery_ = true;
        force_graphics_recovery_pending_ = true;
        recovering_graphics_device_ = false;
        return;
    }
    for (auto& kv : thumbs_) {
        if (kv.second) {
            kv.second->release_graphics_resources();
        }
    }
    for (auto& kv : retiring_thumbs_) {
        if (kv.second) {
            kv.second->release_graphics_resources();
        }
    }

    graphics_device_->shutdown();
    if (!graphics_device_->initialize()) {
        composition_commit_retry_pending_ = false;
        composition_retry_attempts_ = 0;
        composition_retry_after_ms_ = 0;
        // Con el dispositivo desmontado nadie vuelve a reportar un
        // device-lost: sin reintento diferido los thumbs quedarian en
        // negro hasta un toggle o un cambio de ventanas. Se fuerza el
        // estado de recovery pendiente y el tick de refresco
        // (on_refresh_tick) re-intenta initialize() con backoff 5 s -> 60 s
        // (mismo patron que el reintento de stops). No se toca el
        // planificador de animacion: mantenerlo vivo durante la espera
        // desperdiciaria ~62 despertares/s.
        force_graphics_recovery_pending_ = true;
        if (graphics_recovery_retry_backoff_ms_ == 0) {
            graphics_recovery_retry_backoff_ms_ =
                kGraphicsRecoveryRetryBaseMs;
        }
        graphics_recovery_retry_after_ms_ =
            GetTickCount64() + graphics_recovery_retry_backoff_ms_;
        graphics_recovery_retry_backoff_ms_ = (std::min)(
            graphics_recovery_retry_backoff_ms_ * 2,
            kGraphicsRecoveryRetryMaxMs);
        graphics_recovery_retry_pending_ = true;
        // El modo no puede seguir activo sobre un pipeline muerto: show()
        // re-lanza el recovery cuando el usuario lo vuelva a pedir.
        visible_ = false;
        recovering_graphics_device_ = false;
        return;
    }
    graphics_recovery_retry_pending_ = false;
    graphics_recovery_retry_after_ms_ = 0;
    graphics_recovery_retry_backoff_ms_ = 0;

    immersive_ = std::make_unique<ImmersiveCarousel>(
        inst_, notify_wnd_, graphics_device_, this);
    immersive_->set_config(cfg_);
    if (immersive_mode()) {
        visible_ = restore_immersive && immersive_->show();
        recovering_graphics_device_ = false;
        return;
    }


    for (auto& kv : thumbs_) {
        if (kv.second && IsWindow(kv.second->source_hwnd())) {
            if (kv.second->restart_graphics_resources()) {
                kv.second->repaint();
            }
        }
    }
    for (auto& kv : retiring_thumbs_) {
        if (kv.second) {
            kv.second->restart_graphics_resources();
            kv.second->repaint();
        }
    }
    commit_composition_now();
    recovering_graphics_device_ = false;
    for (auto& kv : thumbs_) {
        if (kv.second) queue_capture_resume(kv.second.get());
    }
}

void AutoModeController::remove_source_deferred(
    HWND source, DWORD source_pid) {
    // Revalidacion (HWND, PID) al estilo de las sesiones WGC: un handle
    // destruido y reciclado por otra ventana no debe retirar la miniatura
    // equivocada. El mensaje interno transporta el PID junto al HWND.
    if (!source || source_pid == 0) return;
    DWORD live_pid = 0;
    if (GetWindowThreadProcessId(source, &live_pid) != 0) {
        if (live_pid != source_pid) return;
    } else {
        // Ventana ya destruida: el par solo es de confianza si coincide con
        // el (HWND, PID) registrado en la miniatura propia.
        bool identity_known = false;
        const auto known = thumbs_.find(source);
        if (known != thumbs_.end() && known->second &&
            known->second->source_pid() == source_pid) {
            identity_known = true;
        }
        if (!identity_known) {
            const auto retiring = retiring_thumbs_.find(source);
            identity_known = retiring != retiring_thumbs_.end() &&
                             retiring->second &&
                             retiring->second->source_pid() == source_pid;
        }
        if (!identity_known) return;
    }
    if (immersive_mode()) {
        if (immersive_) immersive_->remove_source(source);
        return;
    }
    stop_scroll_animation();
    remove_thumb(source);
    if (visible_) relayout(true);
}

void AutoModeController::remove_source_capture_owner_deferred(
    HWND source, uint64_t owner_id) {
    const auto current = thumbs_.find(source);
    if (current == thumbs_.end() || !current->second ||
        !current->second->matches_capture_owner(owner_id)) {
        return;
    }
    remove_source_deferred(source, current->second->source_pid());
}

void AutoModeController::show() {
    // El carrusel inmersivo se puede auto-ocultar (sin tarjetas) sin avisar:
    // re-sincronizar antes del guard, si no el primer show consumía un hide().
    if (immersive_mode() && immersive_ && visible_ && !immersive_->visible())
        visible_ = false;
    if (visible_) return;
    if (!graphics_device_ || !graphics_device_->valid()) {
        recover_graphics_device();
    }
    if (!graphics_device_ || !graphics_device_->valid()) {
        return;
    }
    if (immersive_mode()) {
        clear_classic_mode();
        if (immersive_) {
            immersive_->set_config(cfg_);
            visible_ = immersive_->show();
        }
        last_window_sync_ms_ = GetTickCount64();
        return;
    }
    if (immersive_) immersive_->hide();
    capture_resume_not_before_ms_ = GetTickCount64() + 40;
    visible_ = true;
    if (thumbs_.empty()) {
        rebuild_all();
    } else {
        relayout();
        std::vector<ThumbnailWindow*> immediate;
        for (auto& kv : thumbs_) {
            if (!kv.second) continue;
            if (kv.second->cfg().animate_entry) {
                kv.second->animate_in(cfg_.carousel.edge);
            } else {
                immediate.push_back(kv.second.get());
            }
        }
        set_visibility_batch(immediate, true);
        commit_composition_now();
    }
    last_window_sync_ms_ = GetTickCount64();
}

void AutoModeController::hide() {
    if (!immersive_mode()) {
        // Deben ejecutarse siempre que se llama hide() clasico, tambien con
        // visible_ == false: si show() fallo con alttab ya activo y el modo
        // se deshabilita despues, el estado quedaria sucio y la activacion
        // por doble clic de las miniaturas muerta tras re-habilitar (el
        // DBLCLK se descarta mientras events_->alttab_active()).
        selected_index_ = -1;
        alttab_active_ = false;
    }
    if (!visible_) return;
    if (immersive_mode()) {
        if (immersive_) immersive_->hide();
        visible_ = false;
        selected_index_ = -1;
        alttab_active_ = false;
        return;
    }
    stop_scroll_animation();
    visible_ = false;
    capture_resume_queue_.erase(
        std::remove_if(
            capture_resume_queue_.begin(),
            capture_resume_queue_.end(),
            [this](HWND source) {
                const auto found = thumbs_.find(source);
                const bool remove =
                    found == thumbs_.end() ||
                    !found->second ||
                    !found->second->cfg()
                         .keep_preloaded_when_hidden;
                if (remove) {
                    capture_resume_source_due_ms_.erase(source);
                }
                return remove;
            }),
        capture_resume_queue_.end());
    if (capture_resume_queue_.empty()) {
        capture_resume_signal_.acknowledge();
        capture_resume_due_ms_ = 0;
    }

    ScreenEdge edge = cfg_.carousel.edge;
    std::vector<ThumbnailWindow*> immediate;
    for (auto& kv : thumbs_) {
        if (!kv.second) continue;
        if (kv.second->cfg().animate_entry && kv.second->is_visible()) {
            kv.second->animate_out(edge);
        } else if (kv.second->is_visible()) {
            immediate.push_back(kv.second.get());
        }
    }
    set_visibility_batch(immediate, false);
}

void AutoModeController::toggle() {
    // Misma re-sincronización que show()/alttab_advance(): el carrusel
    // inmersivo puede auto-ocultarse sin avisar dejando visible_ obsoleto;
    // sin esto el toggle consumiría un hide() fantasma en lugar de reabrir.
    if (immersive_mode() && immersive_ && visible_ && !immersive_->visible())
        visible_ = false;
    visible_ ? hide() : show();
}

void AutoModeController::rebuild_all() {
    stop_scroll_animation();
    HWND fg_excluded =
        cfg_.hide_foreground_thumbnail ? GetForegroundWindow() : nullptr;
    auto wins =
        WindowEnumerator::enumerate(fg_excluded, cfg_.processes.ignored);
    // M3: an empty list is indistinguishable from a broken EnumWindows; keep
    // the current thumbnails instead of blanking the carousel.
    if (wins.empty()) return;
    std::vector<HWND> to_remove;
    for (auto& kv : thumbs_) {
        const auto source = std::find_if(
            wins.begin(), wins.end(),
            [&kv](const WindowInfo& candidate) {
                return candidate.hwnd == kv.first;
            });
        if (source == wins.end() ||
            !kv.second ||
            !IsWindow(kv.second->hwnd()) ||
            !kv.second->matches_source_identity(*source)) {
            to_remove.push_back(kv.first);
        }
    }
    for (HWND h : to_remove) remove_thumb(h);

    for (auto& w : wins) {
        auto current = thumbs_.find(w.hwnd);
        if (current != thumbs_.end() && current->second) {
            current->second->update_source_info(w);
        } else if (!retiring_same_source(w.hwnd, w.pid)) {
            auto t = std::make_unique<ThumbnailWindow>(
                inst_, this, graphics_device_, notify_wnd_,
                capture_stop_coordinator_);
            if (t->create(w, cfg_.thumb)) {
                thumbs_[w.hwnd] = std::move(t);
                thumb_order_.push_back(w.hwnd);
            }
        }
    }
    relayout();
    std::vector<ThumbnailWindow*> immediate;
    for (auto& kv : thumbs_) {
        if (!kv.second) continue;
        if (kv.second->cfg().animate_entry) {
            kv.second->animate_in(cfg_.carousel.edge);
        } else {
            immediate.push_back(kv.second.get());
        }
    }
    set_visibility_batch(immediate, true);
    commit_composition_now();
}

void AutoModeController::apply_config_to_all() {
    for (auto& kv : thumbs_) {
        if (kv.second) {
            kv.second->apply_config(cfg_.thumb);
        }
    }
}

bool AutoModeController::resync_light() {
    HWND fg_excluded =
        cfg_.hide_foreground_thumbnail ? GetForegroundWindow() : nullptr;
    auto wins =
        WindowEnumerator::enumerate(fg_excluded, cfg_.processes.ignored);
    // M3: preserve the current thumbnails when the enumeration hiccups.
    if (wins.empty()) return false;
    std::vector<HWND> to_remove;
    for (auto& kv : thumbs_) {
        const auto source = std::find_if(
            wins.begin(), wins.end(),
            [&kv](const WindowInfo& candidate) {
                return candidate.hwnd == kv.first;
            });
        if (source == wins.end() ||
            !kv.second ||
            !IsWindow(kv.second->hwnd()) ||
            !kv.second->matches_source_identity(*source)) {
            to_remove.push_back(kv.first);
        }
    }
    for (HWND h : to_remove) remove_thumb(h);
    bool changed = !to_remove.empty();

    for (auto& w : wins) {
        auto current = thumbs_.find(w.hwnd);
        if (current != thumbs_.end() && current->second) {
            changed =
                current->second->update_source_info(w) || changed;
        } else if (!retiring_same_source(w.hwnd, w.pid)) {
            auto t = std::make_unique<ThumbnailWindow>(
                inst_, this, graphics_device_, notify_wnd_,
                capture_stop_coordinator_);
            if (t->create(w, cfg_.thumb)) {
                thumbs_[w.hwnd] = std::move(t);
                thumb_order_.push_back(w.hwnd);
                fresh_thumbs_.push_back(w.hwnd);
                changed = true;
            }
        }
    }
    return changed;
}

void AutoModeController::animate_entry_for(const std::vector<HWND>& fresh) {
    if (fresh.empty()) return;
    ScreenEdge edge = cfg_.carousel.edge;
    std::vector<ThumbnailWindow*> immediate;
    for (HWND h : fresh) {
        auto it = thumbs_.find(h);
        if (it == thumbs_.end() || !it->second) continue;
        if (it->second->cfg().animate_entry) {
            it->second->animate_in(edge);
        } else {
            immediate.push_back(it->second.get());
        }
    }
    set_visibility_batch(immediate, true);
    commit_composition_now();
}

void AutoModeController::remove_thumb(HWND source) {
    capture_resume_queue_.erase(
        std::remove(
            capture_resume_queue_.begin(),
            capture_resume_queue_.end(),
            source),
        capture_resume_queue_.end());
    capture_resume_source_due_ms_.erase(source);
    if (capture_resume_queue_.empty()) {
        capture_resume_signal_.acknowledge();
        capture_resume_due_ms_ = 0;
    } else {
        schedule_capture_resume(0);
    }
    auto it = thumbs_.find(source);
    if (it != thumbs_.end()) {
        auto order_it = std::find(thumb_order_.begin(), thumb_order_.end(), source);
        if (order_it != thumb_order_.end()) {
            thumb_order_.erase(order_it);
            selected_index_ = -1;
        }
        ThumbnailPtr retiring = std::move(it->second);
        thumbs_.erase(it);
        if (retiring) retiring->mark_retiring();
        if (retiring && IsWindow(retiring->hwnd()) &&
            retiring->is_visible() &&
            retiring->cfg().animate_entry) {
            retiring->animate_out(cfg_.carousel.edge);
            retiring_thumbs_[source] = std::move(retiring);
        } else if (retiring) {
            retiring->set_visible(false);
        }
    }
}

void AutoModeController::prune_retiring() {
    for (auto it = retiring_thumbs_.begin();
         it != retiring_thumbs_.end();) {
        if (!it->second || !it->second->is_visible()) {
            it = retiring_thumbs_.erase(it);
        } else {
            ++it;
        }
    }
}

bool AutoModeController::retiring_same_source(
    HWND source,
    DWORD pid) const {
    const auto retiring = retiring_thumbs_.find(source);
    return retiring != retiring_thumbs_.end() && retiring->second &&
           retiring->second->source_pid() == pid;
}

void AutoModeController::on_foreground_changed(HWND newFg, HWND oldFg) {
    (void)oldFg;
    // The immersive overlay owns the entire screen while it is open; the
    // classic carousel must not rebuild thumbnails under it (A4: strict
    // mode exclusion between classic and immersive layouts).
    if (immersive_mode()) return;

    bool visual_transition = scroll_animating_;
    for (ThumbnailWindow* thumb : animation_snapshot()) {
        if (thumb && thumb->has_active_animation()) {
            visual_transition = true;
            break;
        }
    }

    if (visible_ && cfg_.hide_foreground_thumbnail) {
        if (visual_transition) {
            last_window_sync_ms_ = 0;
        } else {
            fresh_thumbs_.clear();
            if (resync_light()) {
                stop_scroll_animation();
                relayout(true);
                animate_entry_for(fresh_thumbs_);
            }
            fresh_thumbs_.clear();
        }
    }

    auto current = thumbs_.find(newFg);
    if (!visual_transition &&
        current != thumbs_.end() && current->second) {
        current->second->refresh_now();
    }
}

void AutoModeController::alttab_advance(int direction) {
    if (immersive_mode()) {
        // Mismo re-sincronizado que show(): el carrusel puede haberse
        // auto-ocultado dejando visible_ obsoleto.
        if (immersive_ && visible_ && !immersive_->visible()) visible_ = false;
        if (!visible_) show();
        alttab_active_ = true;
        if (immersive_) immersive_->navigate(direction < 0 ? -1 : 1);
        return;
    }
    int n = static_cast<int>(ordered_thumbs().size());
    if (n == 0) return;
    stop_scroll_animation();
    alttab_active_ = true;
    direction = direction < 0 ? -1 : 1;
    if (selected_index_ < 0) {
        selected_index_ = direction > 0 ? 0 : n - 1;
    } else {
        selected_index_ = (selected_index_ + direction + n) % n;
    }

    scroll_pos_ = (double)selected_index_;
    scroll_target_ = scroll_pos_;
    relayout_carousel();
}

ThumbnailWindow* AutoModeController::selected_thumb() const {
    const auto ordered = ordered_thumbs();
    if (selected_index_ < 0) return nullptr;
    if (selected_index_ >= static_cast<int>(ordered.size())) return nullptr;
    return ordered[static_cast<size_t>(selected_index_)];
}

void AutoModeController::alttab_confirm() {
    if (immersive_mode()) {
        if (immersive_) immersive_->activate_selected();
        alttab_active_ = false;
        return;
    }
    auto* t = selected_thumb();
    if (t) {
        HWND src = t->source_hwnd();
        if (src) {
            if (IsIconic(src)) ShowWindow(src, SW_RESTORE);
            if (!bring_window_to_foreground(src)) {
                OutputDebugStringW(
                    L"Stage: SetForegroundWindow rechazado al confirmar "
                    L"Alt+Tab\n");
            }
        }
    }
    selected_index_ = -1;
    alttab_active_ = false;
    hide();
}

void AutoModeController::on_thumb_bring_to_front(ThumbnailWindow* self) {
    HWND src = self->source_hwnd();
    const bool valid_source = src && IsWindow(src);
    bool source_is_foreground = false;
    if (valid_source) {
        if (IsIconic(src)) ShowWindow(src, SW_RESTORE);
        source_is_foreground = SetForegroundWindow(src) ||
                               GetForegroundWindow() == src;
    }
    if (cfg_.hide_foreground_thumbnail &&
        (!valid_source || source_is_foreground)) {
        set_visibility_batch({self}, false);
        if (notify_wnd_) {
            // lp transporta el PID del origen para revalidar (HWND, PID) al
            // recibir: un handle reciclado no debe retirar otra miniatura.
            PostMessageW(
                notify_wnd_,
                kMsgRemoveThumb,
                reinterpret_cast<WPARAM>(src),
                static_cast<LPARAM>(self->source_pid()));
        }
    } else {
        self->refresh_now();
    }
}

void AutoModeController::on_immersive_activate(HWND source) {
    if (source && IsWindow(source)) {
        if (IsIconic(source)) ShowWindow(source, SW_RESTORE);
        if (!bring_window_to_foreground(source)) {
            OutputDebugStringW(
                L"Stage: SetForegroundWindow rechazado al activar desde "
                L"vista inmersiva\n");
        }
    }
    hide();
}

void AutoModeController::on_immersive_device_lost() {
    force_graphics_recovery_pending_ = true;
    recover_graphics_device();
}

void AutoModeController::on_thumb_source_metrics_changed(
    ThumbnailWindow* self) {
    if (!self || !notify_wnd_ || shutting_down_) return;
    if (!source_metrics_signal_.request()) return;
    if (!PostMessageW(
            notify_wnd_, kMsgSourceMetricsChanged, 0, 0)) {
        source_metrics_retry_after_ms_ = GetTickCount64() + 16;
        ensure_animation_scheduler();
    }
}

void AutoModeController::on_thumb_capture_resume_requested(
    ThumbnailWindow* self,
    UINT delay_ms) {
    queue_capture_resume(self, delay_ms);
}

void AutoModeController::handle_source_metrics_message() {
    if (!source_metrics_signal_.pending()) return;

    bool visibility_animation_active = false;
    for (ThumbnailWindow* thumb : animation_snapshot()) {
        if (thumb && thumb->has_active_visibility_animation()) {
            visibility_animation_active = true;
            break;
        }
    }
    if (visibility_animation_active ||
        composition_commit_retry_pending_) {
        source_metrics_retry_after_ms_ = GetTickCount64() + 16;
        ensure_animation_scheduler();
        return;
    }

    source_metrics_signal_.acknowledge();
    const std::vector<ThumbnailWindow*> ordered = ordered_thumbs();
    bool layout_applied = true;
    if (visible_) {
        stop_scroll_animation();
        for (ThumbnailWindow* thumb : ordered) {
            if (thumb) thumb->cancel_layout_animation();
        }
        layout_applied = relayout();
    } else {
        for (ThumbnailWindow* thumb : ordered) {
            if (thumb) {
                thumb->recognize_layout_source_size(
                    thumb->source_size_px());
            }
        }
    }
    for (auto& item : retiring_thumbs_) {
        if (item.second &&
            item.second->has_pending_source_metrics()) {
            item.second->recognize_layout_source_size(
                item.second->source_size_px());
            item.second->acknowledge_source_metrics_layout();
        }
    }
    const bool acknowledge_layout =
        !visible_ ||
        (layout_applied && !composition_commit_retry_pending_);
    bool pending = false;
    for (ThumbnailWindow* thumb : ordered) {
        if (!thumb) continue;
        if (acknowledge_layout) {
            thumb->acknowledge_source_metrics_layout();
        }
        pending = thumb->has_pending_source_metrics() || pending;
    }
    if (!acknowledge_layout || pending) {
        source_metrics_retry_after_ms_ = GetTickCount64() + 50;
        source_metrics_signal_.request();
        ensure_animation_scheduler();
    } else {
        source_metrics_retry_after_ms_ = 0;
    }
}

void AutoModeController::on_thumb_request_close(ThumbnailWindow* self) {
    HWND src = self->source_hwnd();
    bool remove_thumb = false;
    if (src && IsWindow(src)) {
        // El destino puede cancelar el cierre (p. ej. dialogo de guardar
        // cambios): retirar ya la miniatura la haria desaparecer y
        // reaparecer con animacion en el siguiente resync (parpadeo). El
        // cierre real elimina la miniatura por sus propias vias
        // (WM_STAGE_WGC_CLOSED o la enumeracion del refresh tick); aqui
        // solo se retira un origen ya muerto.
        if (!PostMessageW(src, WM_CLOSE, 0, 0)) {
            remove_thumb = !IsWindow(src);
        }
    } else if (src) {
        remove_thumb = true;
    }
    if (remove_thumb && notify_wnd_) {
        // lp transporta el PID del origen para revalidar (HWND, PID) al
        // recibir: un handle reciclado no debe retirar otra miniatura.
        PostMessageW(
            notify_wnd_,
            kMsgRemoveThumb,
            reinterpret_cast<WPARAM>(src),
            static_cast<LPARAM>(self->source_pid()));
    }
}

}
