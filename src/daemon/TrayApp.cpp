#include "TrayApp.h"
#include "WgcCaptureSession.h"
#include "common/Ipc.h"
#include "common/Win32Util.h"
#include "resource.h"

#if defined(UNIFIED_INTEGRATED)
#include "gestures/GestureEngine.h"
#include "capture/captura.h"
#include "recent/RecientesModule.h"
#include "common/NativeSettings.h"
#endif
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <iterator>
#include <memory>
#include <string>

namespace stage {

// Tanda E · menú de bandeja reducido a EXACTAMENTE DOS opciones (petición
// del dueño): abrir la configuración integrada y cerrar el programa. Todas
// las demás opciones del antiguo menú viven ahora en el diálogo de ajustes
// (pestañas Multitarea DESACTIVADA, Captura y grabación y Archivos
// recientes) y no se duplican aquí.
enum : UINT {
    IDM_SETTINGS = 4001,
    IDM_QUIT     = 4099
};

static constexpr UINT kMsgTray     = WM_APP + 100;
static constexpr UINT kMsgWheel    = WM_APP + 200;
static constexpr UINT kMsgMdblClk  = WM_APP + 300;
static constexpr UINT kMsgZoneShow = WM_APP + 700;
static constexpr UINT kMsgZoneHide = WM_APP + 701;

// Reinstalación periódica del hook LL de ratón: Windows lo desinstala en
// silencio si su hilo dueño deja de bombear mensajes a tiempo.
static constexpr UINT_PTR kHookVerifyTimerId = 0x5354;
static constexpr UINT kHookVerifyIntervalMs = 60000;
static constexpr UINT_PTR kMiddleHoldTimerId = 0x5355;
static constexpr UINT kMiddleHoldIntervalMs = 100;

// La ventana message-only es localizable por otros procesos
// (FindWindowExW(HWND_MESSAGE, ...)) y no existe un canal autenticado para
// los comandos internos; como defensa mínima se valida cada payload antes
// de actuar y se acota la cadencia de los recoveries de dispositivo.
static constexpr ULONGLONG kMinDeviceRecoveryIntervalMs = 2000;
static UINT g_taskbar_created_msg = 0;

static const wchar_t* kMsgWndClass = L"StageMsgWnd";
static TrayApp* g_app = nullptr;

static POINT g_last_mdown_pt = {0, 0};
static ULONGLONG g_last_mdown_ms = 0;
static bool g_mdown_pending = false;

// Icono propio del producto: IDI_APP_ICON = 101 (src/capture/captura_resources.h)
// embebido en Unified.exe por hotkey.rc, y el mismo 101 que
// stage/resources/resource.h (IDI_STAGEAPP) en los targets standalone. Se
// declara aquí, con guarda, para no acoplar TrayApp.cpp al include dir de
// src/gestures (stage_daemon no lo tiene).
#ifndef IDI_APP_ICON
#define IDI_APP_ICON 101
#endif

// LoadIcon devuelve un icono de RECURSO COMPARTIDO: no debe destruirse. Si el
// recurso no existiera, se cae al icono genérico de Windows.
static HICON load_app_icon() {
    HICON icon = LoadIconW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON));
    if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);
    return icon;
}

static bool cursor_over_own_window() {
    POINT cur{};
    if (!GetCursorPos(&cur)) return false;

    HWND under = WindowFromPoint(cur);
    if (!under) return false;

    wchar_t cls[64] = {};
    return GetClassNameW(under, cls, static_cast<int>(std::size(cls))) > 0 &&
           wcscmp(cls, L"StageThumbnailWnd") == 0;
}

static bool detect_middle_dblclk(POINT pt) {
    const ULONGLONG now = GetTickCount64();
    const DWORD max_time = GetDoubleClickTime();
    const int cx = GetSystemMetrics(SM_CXDOUBLECLK);
    const int cy = GetSystemMetrics(SM_CYDOUBLECLK);
    const int64_t dx = static_cast<int64_t>(pt.x) -
                       static_cast<int64_t>(g_last_mdown_pt.x);
    const int64_t dy = static_cast<int64_t>(pt.y) -
                       static_cast<int64_t>(g_last_mdown_pt.y);

    if (g_mdown_pending &&
        (now - g_last_mdown_ms) <= max_time &&
        std::abs(dx) <= static_cast<int64_t>(cx) / 2 &&
        std::abs(dy) <= static_cast<int64_t>(cy) / 2) {
        g_mdown_pending = false;
        return true;
    }

    g_mdown_pending = true;
    g_last_mdown_ms = now;
    g_last_mdown_pt = pt;
    return false;
}

static void expire_pending_mdblclk() {
    if (g_mdown_pending &&
        (GetTickCount64() - g_last_mdown_ms) > GetDoubleClickTime()) {
        g_mdown_pending = false;
    }
}

#if defined(UNIFIED_INTEGRATED)
// Restaura todas las ventanas visibles que estan minimizadas en la barra de
// tareas (comando IPC RestoreAllWindows del botón "Restaurar todas las
// ventanas" del configurador). Se salta ventanas ocultas, minimizadas sin
// barra (GW_OWNER) y se usa SendMessageTimeout con SMTO_ABORTIFHUNG para no
// colgarse en una app congelada.
static BOOL CALLBACK restore_minimized_cb(HWND hwnd, LPARAM) {
    if (!IsWindowVisible(hwnd) || !IsIconic(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

    DWORD_PTR result = 0;
    (void)SendMessageTimeoutW(hwnd,
                              WM_SYSCOMMAND,
                              SC_RESTORE,
                              0,
                              SMTO_ABORTIFHUNG,
                              500,
                              &result);
    return TRUE;
}
#endif

TrayApp::TrayApp(HINSTANCE inst) : inst_(inst) {}

TrayApp::~TrayApp() {
    shutdown();
    if (g_app == this) g_app = nullptr;
}

LRESULT CALLBACK TrayApp::msg_wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    try {
    if (msg == kMsgTray) {
        const UINT event = LOWORD(lp);
        if (event == WM_LBUTTONUP ||
            event == WM_RBUTTONUP ||
            event == WM_CONTEXTMENU ||
            event == NIN_SELECT ||
            event == NIN_KEYSELECT) {
            POINT pt{};
            if (g_app && GetCursorPos(&pt)) g_app->show_menu(pt);
        } else if (event == WM_LBUTTONDBLCLK && g_app) {
            g_app->open_settings();
        }
        return 0;
    }

    if (msg == WM_HOTKEY && g_app) {
        g_app->hotkeys_.on_hotkey(static_cast<int>(wp));
        return 0;
    }

    if (msg == AutoModeController::kMsgAnimationFrame && g_app) {
        if (g_app->auto_mode_) {
            g_app->auto_mode_->handle_animation_message();
        }
        return 0;
    }
    if (msg == WM_TIMER &&
        wp == AutoModeController::kAnimationFallbackTimerId &&
        g_app) {
        if (g_app->auto_mode_) {
            g_app->auto_mode_->handle_animation_message();
        }
        return 0;
    }

    if (msg == WM_TIMER &&
        wp == AutoModeController::kRefreshFallbackTimerId &&
        g_app) {
        // Fallback cuando CreateTimerQueueTimer del tick de refresco falló:
        // mismo servicio que kMsgRefresh.
        if (g_app->auto_mode_) g_app->auto_mode_->handle_refresh_message();
        return 0;
    }

    if (msg == WM_TIMER &&
        wp == kHookVerifyTimerId &&
        g_app) {
        g_app->verify_mouse_hook();
        return 0;
    }

    if (msg == WM_TIMER &&
        wp == kMiddleHoldTimerId &&
        g_app) {
        if (g_app->cfg_.auto_mode_enabled &&
            g_app->cfg_.activation.method ==
                ActivationMethod::MiddleHold &&
            g_app->middle_hold_pending_ &&
            !g_app->middle_hold_triggered_) {
            const ULONGLONG now = GetTickCount64();
            const double secs =
                g_app->cfg_.activation.middle_hold_seconds;
            const ULONGLONG need =
                static_cast<ULONGLONG>(secs * 1000.0);
            if (g_app->middle_hold_start_ms_ > 0 &&
                now - g_app->middle_hold_start_ms_ >= need) {
                // Verificar que el boton siga presionado.
                if (GetAsyncKeyState(VK_MBUTTON) & 0x8000) {
                    g_app->middle_hold_triggered_ = true;
                    if (g_app->auto_mode_) {
                        PostMessageW(g_app->msg_wnd_, kMsgMdblClk, 0, 0);
                    }
                } else {
                    g_app->middle_hold_pending_ = false;
                    g_app->middle_hold_start_ms_ = 0;
                }
            }
        }
        return 0;
    }

    if (msg == AutoModeController::kMsgRefresh && g_app) {
        if (g_app->auto_mode_) g_app->auto_mode_->handle_refresh_message();
        return 0;
    }

    if (msg == AutoModeController::kMsgSourceMetricsChanged && g_app) {
        if (g_app->auto_mode_) {
            g_app->auto_mode_->handle_source_metrics_message();
        }
        return 0;
    }


    if (msg == AutoModeController::kMsgRemoveThumb && g_app) {
        // wp = HWND del origen, lp = PID del origen: sin par (HWND, PID)
        // completo el payload se considera invalido y se ignora. La
        // revalidacion fina la hace el controller contra el proceso vivo.
        const HWND source = reinterpret_cast<HWND>(wp);
        const DWORD source_pid = static_cast<DWORD>(lp);
        if (source && source_pid != 0 && g_app->auto_mode_) {
            g_app->auto_mode_->remove_source_deferred(
                source,
                source_pid);
        }
        return 0;
    }

    if (msg == WM_STAGE_WGC_CLOSED && g_app) {
        // wp = HWND del origen, lp = capture_owner_id: un HWND nulo es un
        // payload invalido; el owner_id se coteja contra la miniatura.
        const HWND source = reinterpret_cast<HWND>(wp);
        if (source && g_app->auto_mode_) {
            g_app->auto_mode_->remove_source_capture_owner_deferred(
                source,
                static_cast<uint64_t>(lp));
        }
        return 0;
    }

    if (msg == WM_STAGE_DEVICE_LOST && g_app) {
        // Un recovery es stop-the-world: mensajes repetidos (p. ej. desde
        // otro proceso) dentro de la ventana minima se descartan.
        const ULONGLONG now = GetTickCount64();
        if (now - g_app->last_device_recovery_ms_ >=
            kMinDeviceRecoveryIntervalMs) {
            g_app->last_device_recovery_ms_ = now;
            if (g_app->auto_mode_) {
                g_app->auto_mode_->recover_graphics_device();
            }
        } else {
            OutputDebugStringW(
                L"Stage: WM_STAGE_DEVICE_LOST repetido descartado "
                L"(recovery ya en curso)\n");
        }
        return 0;
    }

    if (msg == kMsgWheel && g_app) {
        if (g_app->cfg_.auto_mode_enabled &&
            g_app->auto_mode_ && g_app->auto_mode_->visible()) {
            g_app->auto_mode_->scroll(static_cast<short>(wp));
        }
        return 0;
    }

    if (msg == kMsgMdblClk && g_app) {
        if (g_app->cfg_.auto_mode_enabled && g_app->auto_mode_) {
            g_app->auto_mode_->toggle();
        }
        return 0;
    }

    if (msg == kMsgZoneShow && g_app) {
        if (g_app->cfg_.auto_mode_enabled &&
            g_app->cfg_.carousel.layout == CarouselLayoutMode::Classic &&
            g_app->cfg_.activation.method == ActivationMethod::HoverZone &&
            g_app->auto_mode_) {
            g_app->auto_mode_->show();
        }
        return 0;
    }

    if (msg == kMsgZoneHide && g_app) {
        if (g_app->cfg_.auto_mode_enabled &&
            g_app->cfg_.carousel.layout == CarouselLayoutMode::Classic &&
            g_app->cfg_.activation.method == ActivationMethod::HoverZone &&
            g_app->auto_mode_) {
            g_app->auto_mode_->hide();
        }
        return 0;
    }

    if (msg == AltTabHook::kMsgAltActivate && g_app) {
        if (g_app->cfg_.auto_mode_enabled && g_app->auto_mode_) {
            g_app->auto_mode_->show();
            g_app->auto_mode_->alttab_advance(
                static_cast<int>(static_cast<INT_PTR>(wp)));
        }
        return 0;
    }

    if (msg == AltTabHook::kMsgAltAdvance && g_app) {
        if (g_app->cfg_.auto_mode_enabled && g_app->auto_mode_) {
            g_app->auto_mode_->alttab_advance(
                static_cast<int>(static_cast<INT_PTR>(wp)));
        }
        return 0;
    }

    if (msg == AltTabHook::kMsgAltConfirm && g_app) {
        // Mismo guard que sus hermanos kMsgAltActivate/kMsgAltAdvance: un
        // confirm en cola tras deshabilitar el modo automático no debe
        // ejecutar alttab_confirm() con el modo apagado.
        if (g_app->cfg_.auto_mode_enabled && g_app->auto_mode_) {
            g_app->auto_mode_->alttab_confirm();
        }
        return 0;
    }

    if (msg == AltTabHook::kMsgWindowsToggle && g_app) {
        if (g_app->cfg_.auto_mode_enabled &&
            g_app->cfg_.carousel.layout == CarouselLayoutMode::Immersive &&
            g_app->auto_mode_) {
            g_app->auto_mode_->toggle();
        }
        return 0;
    }

    if (msg == ForegroundTracker::kMsgFgChange && g_app) {
        // wp apunta a un ForegroundChange { (HWND, PID) x2 } del propio
        // proceso: se toma ownership y se revalida cada extremo contra el
        // proceso vivo antes de actuar (handles reciclados).
        std::unique_ptr<ForegroundTracker::ForegroundChange> change(
            reinterpret_cast<ForegroundTracker::ForegroundChange*>(wp));
        if (change) {
            HWND new_fg = change->new_fg;
            if (new_fg) {
                DWORD pid = 0;
                if (GetWindowThreadProcessId(new_fg, &pid) == 0 ||
                    pid != change->new_fg_pid) {
                    new_fg = nullptr;
                }
            }
            HWND old_fg = change->old_fg;
            if (old_fg) {
                DWORD pid = 0;
                if (GetWindowThreadProcessId(old_fg, &pid) == 0 ||
                    pid != change->old_fg_pid) {
                    old_fg = nullptr;
                }
            }
            if (g_app->cfg_.auto_mode_enabled && g_app->auto_mode_) {
                g_app->auto_mode_->on_foreground_changed(new_fg, old_fg);
            }
        }
        return 0;
    }

    if (msg == WM_COMMAND && g_app) {
        // Tanda E: solo quedan las DOS opciones del menú de bandeja. Las
        // funciones que manejaban los items retirados siguen vivas para sus
        // otros llamadores: toggle_auto_mode (hotkey toggle_auto e IPC
        // ToggleAutoMode), add/remove_tray_icon (reload_config), set_run_on_startup
        // (arranque y configurador), restore_all_windows (IPC del configurador),
        // recientes::toggle_window (API del módulo) y venta::handle_menu_command
        // (casos IPC CapturaToggleActive/GrabacionToggle de la pestaña Captura).
        switch (LOWORD(wp)) {
            case IDM_SETTINGS:
                g_app->open_settings();
                break;
            case IDM_QUIT:
                // Sin paradas de módulos aquí: venta::stop() (hasta 15 s) y
                // recientes::stop() se ejecutaban en el hilo de UI sin
                // bombear mensajes y bloqueaban el cierre; unified_main.cpp
                // ya las llama DESPUÉS de app.run().
                g_app->quit();
                break;
            default:
                break;
        }
        return 0;
    }

    if (msg == WM_CLOSE && g_app) {
        g_app->quit();
        return 0;
    }

    if (msg == WM_QUERYENDSESSION) {
        return TRUE;
    }

    if (msg == WM_ENDSESSION && g_app && wp) {
        g_app->quit();
        return 0;
    }

    if (g_taskbar_created_msg != 0 &&
        msg == g_taskbar_created_msg &&
        g_app) {
        // Explorer se reinicio y la bandeja olvido el icono: re-alta con la
        // misma llamada del alta original.
        g_app->on_taskbar_created();
        return 0;
    }

    return DefWindowProcW(h, msg, wp, lp);
    } catch (...) {
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK TrayApp::mouse_ll_hook(int code, WPARAM wp, LPARAM lp) {
    try {
        if (code == HC_ACTION && g_app) {
            const auto* mouse = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
            if (!mouse) return CallNextHookEx(nullptr, code, wp, lp);

            if (wp == WM_MBUTTONDOWN &&
                g_app->cfg_.auto_mode_enabled &&
                (g_app->cfg_.carousel.layout ==
                     CarouselLayoutMode::Immersive ||
                 g_app->cfg_.activation.method ==
                     ActivationMethod::MiddleDoubleClick ||
                 g_app->cfg_.activation.method ==
                     ActivationMethod::MiddleHold)) {
                // La maquina de estados del doble clic siempre avanza en cada
                // WM_MBUTTONDOWN, tambien con el cursor sobre ventana propia:
                // si un clic intermedio no se observa, el primero queda
                // pendiente y un tercer clic fuera (dentro del plazo y del
                // rectangulo) dispararia un toggle espurio. Sobre ventana
                // propia solo se suprime la accion (el PostMessage).
                if (g_app->cfg_.activation.method ==
                    ActivationMethod::MiddleHold) {
#if defined(UNIFIED_INTEGRATED)
                    // Producto unificado: el MISMO gesto (mantener el botón
                    // central) abre la ventana de Archivos recientes, que
                    // tiene prioridad. No se arma el temporizador de
                    // MiddleHold de stage y se limpia el estado para que no
                    // se disparen los dos a la vez. El código legacy queda
                    // intacto para el build standalone.
                    g_app->middle_hold_pending_ = false;
                    g_app->middle_hold_triggered_ = false;
                    g_app->middle_hold_start_ms_ = 0;
#else
                    g_app->middle_hold_pending_ = true;
                    g_app->middle_hold_triggered_ = false;
                    g_app->middle_hold_start_ms_ = GetTickCount64();
#endif
                } else {
                    const bool dblclk = detect_middle_dblclk(mouse->pt);
                    if (dblclk && !cursor_over_own_window()) {
                        PostMessageW(g_app->msg_wnd_, kMsgMdblClk, 0, 0);
                    }
                }
            }

            if (wp == WM_MBUTTONUP) {
                if (g_app->cfg_.activation.method ==
                    ActivationMethod::MiddleHold) {
                    g_app->middle_hold_pending_ = false;
                    g_app->middle_hold_start_ms_ = 0;
                    g_app->middle_hold_triggered_ = false;
                }
            }

            if (wp == WM_MOUSEWHEEL &&
                g_app->cfg_.auto_mode_enabled &&
                g_app->auto_mode_ && g_app->auto_mode_->visible() &&
                g_app->auto_mode_->point_in_scroll_zone(mouse->pt)) {
                const short delta =
                    static_cast<short>(HIWORD(mouse->mouseData));
                if (PostMessageW(g_app->msg_wnd_, kMsgWheel,
                                 static_cast<WPARAM>(
                                     static_cast<INT_PTR>(delta)),
                                 0)) {
                    return 1;
                }
            }
        }
    } catch (...) {
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void TrayApp::install_mouse_hook() {
    if (mouse_hook_) return;
    mouse_hook_ = SetWindowsHookExW(WH_MOUSE_LL, mouse_ll_hook, inst_, 0);
}

void TrayApp::uninstall_mouse_hook() {
    if (!mouse_hook_) return;
    if (!UnhookWindowsHookEx(mouse_hook_)) {
        return;
    }
    mouse_hook_ = nullptr;
}

void TrayApp::verify_mouse_hook() {
    if (!running_ || shutdown_done_) return;
    // Windows desinstala en silencio un hook LL cuyo hilo dueño se retrasa
    // demasiado; no hay API para consultar su vigencia, así que se
    // reinstala periódicamente. El desmontaje/montaje es inocuo para los
    // eventos en tránsito (la cadena se actualiza de forma atómica por
    // evento) y, si el reinstalado falla, el siguiente tick reintenta.
    if (mouse_hook_) {
        // Mismo patrón que uninstall_mouse_hook: si UnhookWindowsHookEx
        // falla, el hook viejo sigue vivo y su handle sigue siendo válido.
        // Ponerlo a null e instalar otro dejaba dos hooks en la cadena y
        // perdía el handle viejo; se reintenta en el siguiente tick.
        if (!UnhookWindowsHookEx(mouse_hook_)) {
            return;
        }
        mouse_hook_ = nullptr;
    }
    install_mouse_hook();
}

#if defined(UNIFIED_INTEGRATED)
// Rutina única de restauración del comando IPC RestoreAllWindows (botón
// "Restaurar todas las ventanas" del configurador; el item de bandeja que
// la compartía se retiró en la Tanda E).
void TrayApp::restore_all_windows() {
    EnumWindows(restore_minimized_cb, 0);
}
#endif

void TrayApp::on_ipc(IpcCommand cmd) {
    TrayApp* app = g_app;
    if (!app) return;

    try {
        switch (cmd) {
            case IpcCommand::ReloadConfig:
            case IpcCommand::ApplyConfig:
                app->reload_config();
                break;
            case IpcCommand::ShowSettings:
                app->open_settings();
                break;
            case IpcCommand::ToggleAutoMode:
                app->toggle_auto_mode();
                break;
            case IpcCommand::Quit:
                app->quit();
                break;
#if defined(UNIFIED_INTEGRATED)
            case IpcCommand::ApplyVentaSettings:
                venta::reload_settings();
                // La pagina "Captura y grabacion" escribe CapturaAltC.cfg;
                // recargarlo aqui evita que los cambios (atajos incluidos)
                // solo se apliquen tras reiniciar el modulo.
                CapturaModuloRecargarAjustes();
                break;
            case IpcCommand::ApplyRecientesSettings:
                recientes::reload_config();
                break;
            case IpcCommand::RestoreAllWindows:
                // Botón "Restaurar todas las ventanas" del configurador:
                // misma rutina que el antiguo item de bandeja (retirado en
                // la Tanda E), sin duplicación.
                app->restore_all_windows();
                break;
            case IpcCommand::ShowRecientes:
                // Tanda D · botón "Mostrar ahora" de la pestaña ARCHIVOS/
                // RECIENTES: muestra la ventana de recientes sin alternarla.
                // Tanda E: el toggle de la bandeja (IDM_RECENTES) se retiró;
                // recientes::toggle_window sigue viva como API del módulo
                // (el hold del botón central alterna internamente con
                // RMWM_TOGGLE).
                recientes::show_window();
                break;
            case IpcCommand::CapturaToggleActive:
                // Tanda E · botón "Activar o desactivar captura y grabación"
                // de la pestaña Captura y grabación: MISMO camino que el item
                // de bandeja IDM_CAPTURA_TOGGLE (venta::handle_menu_command
                // lo posta a la ventana del motor, que ejecuta
                // CapturaModuloIniciar/CapturaModuloDetener en su hilo, dueño
                // de los atajos RegisterHotKey). Sin lógica duplicada.
                venta::handle_menu_command(venta::kCapturaToggleMenuId);
                break;
            case IpcCommand::GrabacionToggle:
                // Tanda E · botón "Iniciar o detener grabación": MISMO camino
                // que el item IDM_REC_TOGGLE del antiguo submenú
                // (handle_menu_command -> CapturaModuloComando ->
                // ToggleRecording en la ventana del módulo captura).
                venta::handle_menu_command(venta::kGrabacionToggleMenuId);
                break;
            case IpcCommand::VentaRevertAll:
                // Tanda F · botón "Deshacer transparencia y fijado de
                // ventanas" de la pestaña "Venta · Gestos": hogar del
                // RevertAll de venta. MISMO camino que el item de bandeja
                // IDM_RESTORE (40001) retirado en la Tanda E:
                // handle_menu_command aplica RevertAll() DIRECTO aquí (sin
                // posteo), protegido por StateLock, en este hilo principal —
                // igual que cuando lo disparaba el handler WM_COMMAND del
                // menú de bandeja. Distinto de RestoreAllWindows (= 10).
                venta::handle_menu_command(venta::kVentaRevertAllMenuId);
                break;
#endif
            default:
                break;
        }
    } catch (...) {
    }
}

void TrayApp::add_tray_icon() {
    if (tray_added_ || !msg_wnd_) return;

    ZeroMemory(&nid_, sizeof(nid_));
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = msg_wnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid_.uCallbackMessage = kMsgTray;

    tray_icon_ = load_app_icon();
    if (!tray_icon_) return;

    nid_.hIcon = tray_icon_;
    wcscpy_s(nid_.szTip, L"Unified");

    if (!Shell_NotifyIconW(NIM_ADD, &nid_)) {
        tray_icon_ = nullptr;
        return;
    }

    tray_added_ = true;
    nid_.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid_);
}

void TrayApp::remove_tray_icon() {
    if (tray_added_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        tray_added_ = false;
    }

    tray_icon_ = nullptr;
}

void TrayApp::on_taskbar_created() {
    if (!running_ || shutdown_done_) return;
    // Tras un reinicio de explorer el icono anterior quedo huerfano aunque
    // el flag interno no lo sepa: se limpia y se re-agrega segun config.
    if (tray_added_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        tray_added_ = false;
    }
    if (cfg_.show_tray_icon) {
        add_tray_icon();
    }
}

void TrayApp::show_menu(POINT pt) {
    // Tanda E (petición del dueño): el menú contextual de la bandeja tiene
    // EXACTAMENTE DOS opciones — "Configuración..." (abre el diálogo de
    // ajustes integrado, igual que el doble clic del icono) y "Cerrar el
    // programa" (sale del bucle; los módulos los paran unified_main.cpp
    // después de app.run()). El resto de opciones del antiguo menú viven
    // en el diálogo de ajustes y NO se duplican aquí (sin separadores ni
    // submenús: la venta::append_tray_menu del módulo de gestos ya no se
    // invoca desde la bandeja).
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }

    const bool menu_ready =
        AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"Configuraci\u00f3n...") &&
        AppendMenuW(menu, MF_STRING, IDM_QUIT, L"Cerrar el programa");
    if (!menu_ready) {
        DestroyMenu(menu);
        return;
    }

    SetForegroundWindow(msg_wnd_);
    TrackPopupMenuEx(menu,
                     TPM_RIGHTALIGN | TPM_BOTTOMALIGN,
                     pt.x,
                     pt.y,
                     msg_wnd_,
                     nullptr);
    PostMessageW(msg_wnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayApp::apply_activation_config() {
    zones_.stop();

    if (!cfg_.auto_mode_enabled ||
        cfg_.carousel.layout == CarouselLayoutMode::Immersive ||
        cfg_.activation.method != ActivationMethod::HoverZone) {
        return;
    }

    (void)zones_.start(
        cfg_.carousel.edge,
        cfg_.activation.hover_depth_px,
        cfg_.activation.hover_delay_ms,
        [this]() {
            PostMessageW(msg_wnd_, kMsgZoneShow, 0, 0);
        },
        [this]() {
            PostMessageW(msg_wnd_, kMsgZoneHide, 0, 0);
        },
        []() { return cursor_over_own_window(); });
}

void TrayApp::apply_alttab_config() {
    const bool immersive =
        cfg_.carousel.layout == CarouselLayoutMode::Immersive;
    alttab_.set_enabled(
        cfg_.auto_mode_enabled && (immersive || cfg_.alttab.enabled));
    alttab_.set_windows_key_enabled(
        cfg_.auto_mode_enabled && immersive);
    alttab_.set_hold_alt_advance(
        immersive || cfg_.alttab.hold_alt_advance);
}

void TrayApp::reload_config() {
    cfg_.load();

    if (auto_mode_) {
        auto_mode_->set_config(cfg_);
        if (cfg_.auto_mode_enabled &&
            cfg_.carousel.layout == CarouselLayoutMode::Classic) {
            auto_mode_->show();
        } else if (!cfg_.auto_mode_enabled) {
            auto_mode_->hide();
        }
    }

    if (cfg_.show_tray_icon) {
        add_tray_icon();
    } else {
        remove_tray_icon();
    }

    apply_activation_config();
    apply_alttab_config();
    // Las combinaciones de [hotkeys] pueden cambiar en el INI: re-registrar
    // tras cada recarga (register_all ya hace unregister_all antes).
    (void)hotkeys_.register_all(msg_wnd_);
}

void TrayApp::open_settings() {
    const std::wstring exe = config_exe_path();
    if (exe.empty()) {
        MessageBoxW(msg_wnd_,
                    L"No se pudo localizar el configurador de Unified.",
                    L"Unified",
                    MB_OK | MB_ICONERROR);
        return;
    }
    const HINSTANCE result =
        ShellExecuteW(nullptr, L"open", exe.c_str(), L"--config", nullptr,
                      SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        MessageBoxW(msg_wnd_,
                    L"No se pudo abrir el configurador de Unified.",
                    L"Unified",
                    MB_OK | MB_ICONERROR);
    }
}

void TrayApp::toggle_auto_mode() {
    // Recarga antes de guardar para no pisar campos editados por el
    // configurador (lost-update): el toggle se aplica solo a este campo.
    if (!cfg_.load()) {
        OutputDebugStringW(
            L"Stage: fallo al recargar la configuracion antes de guardar "
            L"(modo automatico)\n");
    }
    cfg_.auto_mode_enabled = !cfg_.auto_mode_enabled;
    if (!cfg_.save()) {
        OutputDebugStringW(
            L"Stage: fallo al guardar la configuracion (modo automatico)\n");
    }

    if (auto_mode_) {
        if (cfg_.auto_mode_enabled) {
            if (cfg_.carousel.layout == CarouselLayoutMode::Classic) {
                auto_mode_->show();
            }
        } else {
            auto_mode_->hide();
        }
    }

    apply_activation_config();
    apply_alttab_config();
}

void TrayApp::quit() {
    if (!running_) return;
    running_ = false;
    PostQuitMessage(0);
}

int TrayApp::run() {
    if (shutdown_done_) {
        return 1;
    }
    if (g_app && g_app != this) {
        return 1;
    }
    g_app = this;
    g_last_mdown_pt = {0, 0};
    g_last_mdown_ms = 0;
    g_mdown_pending = false;

    if (!cfg_.load()) {
        OutputDebugStringW(
            L"Stage: fallo al cargar la configuracion inicial\n");
    }
    if (!cfg_.save()) {
        OutputDebugStringW(
            L"Stage: fallo al persistir la configuracion inicial\n");
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayApp::msg_wnd_proc;
    wc.hInstance = inst_;
    wc.lpszClassName = kMsgWndClass;
    wc.hIcon = load_app_icon();
    wc.hIconSm = wc.hIcon;

    if (!RegisterClassExW(&wc) &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        shutdown();
        return 1;
    }

    msg_wnd_ = CreateWindowExW(0,
                               kMsgWndClass,
                               L"StageMsg",
                               0,
                               0,
                               0,
                               0,
                               0,
                               HWND_MESSAGE,
                               nullptr,
                               inst_,
                               nullptr);
    if (!msg_wnd_) {
        shutdown();
        return 1;
    }

    // TaskbarCreated: el shell lo difunde al recrear la bandeja; sin este
    // registro el icono no se restaura tras reiniciar explorer.
    g_taskbar_created_msg = RegisterWindowMessageW(L"TaskbarCreated");

    if (cfg_.show_tray_icon) add_tray_icon();
    if (is_run_on_startup() != cfg_.start_with_system) {
        set_run_on_startup(cfg_.start_with_system);
    }

    if (!ipc_register_hidden_window(inst_, &TrayApp::on_ipc)) {
        shutdown();
        return 1;
    }

    auto_mode_ = std::make_unique<AutoModeController>(inst_, msg_wnd_);
    auto_mode_->set_config(cfg_);
    if (cfg_.auto_mode_enabled &&
        cfg_.carousel.layout == CarouselLayoutMode::Classic) {
        auto_mode_->show();
    }

    fg_tracker_.start(msg_wnd_, 300);

    install_mouse_hook();
    if (msg_wnd_) {
        SetTimer(msg_wnd_, kHookVerifyTimerId, kHookVerifyIntervalMs, nullptr);
        SetTimer(msg_wnd_, kMiddleHoldTimerId, kMiddleHoldIntervalMs, nullptr);
    }

    hotkeys_.on_toggle_auto = [this]() { toggle_auto_mode(); };
    hotkeys_.on_open_settings = [this]() { open_settings(); };
    (void)hotkeys_.register_all(msg_wnd_);

    apply_activation_config();

    alttab_.start(msg_wnd_);
    // The hook only consumes the Windows key while the immersive overlay is
    // really on screen; whatever happens with the key when the view is
    // closed (Start menu, Win+E ...) stays untouched.
    alttab_.set_visibility_callback([]() -> bool {
        return g_app && g_app->auto_mode_ && g_app->auto_mode_->visible();
    });
    (void)alttab_.install(inst_);
    apply_alttab_config();


    int exit_code = 0;
    MSG message{};
    while (running_) {
        const int result = GetMessageW(&message, nullptr, 0, 0);
        if (result == -1) {
            exit_code = 1;
            running_ = false;
            break;
        }
        if (result == 0) {
            running_ = false;
            break;
        }

        TranslateMessage(&message);
        DispatchMessageW(&message);
        expire_pending_mdblclk();
    }

    shutdown();
    return exit_code;
}

void TrayApp::shutdown() {
    if (shutdown_done_) return;
    shutdown_done_ = true;

    if (g_app == this) g_app = nullptr;


    hotkeys_.unregister_all();
    if (msg_wnd_) {
        KillTimer(msg_wnd_, kHookVerifyTimerId);
    }
    uninstall_mouse_hook();
    alttab_.stop();
    ipc_destroy_hidden_window();
    zones_.stop();
    fg_tracker_.stop();

    if (auto_mode_) auto_mode_->shutdown();
    auto_mode_.reset();

    remove_tray_icon();
    if (msg_wnd_) {
        const HWND window = msg_wnd_;
        if (DestroyWindow(window)) {
            msg_wnd_ = nullptr;
        }
    }

}

}
