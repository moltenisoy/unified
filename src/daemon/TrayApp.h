#pragma once
#include <windows.h>
#include <shellapi.h>
#include "common/Config.h"
#include "common/Ipc.h"
#include "AutoModeController.h"
#include "ForegroundTracker.h"
#include "GlobalHotkeys.h"
#include "ActivationZones.h"
#include "AltTabHook.h"
#include <memory>

namespace stage {

class TrayApp {
public:


    explicit TrayApp(HINSTANCE inst);
    ~TrayApp();

    TrayApp(const TrayApp&) = delete;
    TrayApp& operator=(const TrayApp&) = delete;
    TrayApp(TrayApp&&) = delete;
    TrayApp& operator=(TrayApp&&) = delete;

    int run();

private:
    static LRESULT CALLBACK msg_wnd_proc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK mouse_ll_hook(int code, WPARAM wp, LPARAM lp);

    void add_tray_icon();
    void remove_tray_icon();
    void on_taskbar_created();
    // Restaura todas las ventanas minimizadas vía IpcCommand::
    // RestoreAllWindows (botón de la diapositiva MULTITAREA DESACTIVADA del
    // configurador). Es la misma rutina del item de bandeja "Restaurar
    // todas las ventanas", retirado en la Tanda E junto con el resto del
    // menú reducido a dos opciones. Solo existe en la build unificada.
    void restore_all_windows();
    void show_menu(POINT pt);
    void install_mouse_hook();
    void uninstall_mouse_hook();
    void verify_mouse_hook();
    void shutdown();
    void apply_activation_config();
    void apply_alttab_config();
    void reload_config();
    void quit();
    void open_settings();
    void toggle_auto_mode();
    static void on_ipc(IpcCommand cmd);

    HHOOK mouse_hook_ = nullptr;
    HINSTANCE inst_;
    HWND msg_wnd_ = nullptr;
    Config cfg_;
    NOTIFYICONDATAW nid_{};
    HICON tray_icon_ = nullptr;
    bool tray_added_ = false;
    // Cadencia minima entre recoveries de dispositivo disparados por
    // WM_STAGE_DEVICE_LOST (mensaje alcanzable desde otros procesos).
    ULONGLONG last_device_recovery_ms_ = 0;
    std::unique_ptr<AutoModeController> auto_mode_;
    ForegroundTracker fg_tracker_;
    GlobalHotkeys hotkeys_;
    ActivationZones zones_;
    AltTabHook alttab_;
    bool running_ = true;
    bool shutdown_done_ = false;

    // Presion sostenida del boton central del raton para invocar miniaturas.
    ULONGLONG middle_hold_start_ms_ = 0;
    bool middle_hold_pending_ = false;
    bool middle_hold_triggered_ = false;
};

}
