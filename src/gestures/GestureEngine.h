#pragma once
#include <windows.h>
#include <string>
namespace venta {
    // Starts the gesture engine in-process. Returns false if the instance
    // mutex Local\OLINGUANInstance2 is already held (a DLL copy still injected
    // in explorer.exe owns the gestures) or on init failure.
    bool start(HINSTANCE hInst);
    void stop();                              // uninstall hook, stop worker, close window/mutex (keep capture module consistent)
    void reload_settings();                   // re-read OLINGUAN.ini [Settings] and re-apply
    void append_tray_menu(HMENU menu);        // append "Captura y grabacion" submenu and any venta items (with ids >= 40000 to avoid stage ids)
    bool handle_menu_command(int id);         // returns true if the id belonged to venta/captura
    void show_settings();                     // OLINGUAN's own legacy "Ajustes" window (kept, not the unified dialog)
    std::wstring settings_file_path();        // %APPDATA%\OLINGUAN.ini, fallback <exe dir>\OLINGUAN.ini (mirror original GetCfgPath)
    std::wstring captura_config_file_path();  // %APPDATA%\CapturaAltC\CapturaAltC.cfg
    using MiddleButtonListener = void(*)(bool pressed, void* user);
    void set_middle_button_listener(MiddleButtonListener cb, void* user); // physical middle-button down/up feed (after LLMHF_INJECTED filter)
}
