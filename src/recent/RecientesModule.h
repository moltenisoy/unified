#pragma once
// ============================================================================
// RecientesModule.h - public API of the "recientes" (recent files) module.
//
// This is a full-fidelity Win32 C++ port of the original Python module
// (recientes_config.py, recientes_logic.py, recientes_gui.py,
// mouse_listener.py). Every Python-originated behavior is annotated in the
// implementation with its source file + line.
//
// Consumed by unified main / settings pages. Threading: start()/stop()/
// show_window()/hide_window()/toggle_window()/reload_config() are safe to
// call from any thread; they marshal to the module UI thread when needed.
// ============================================================================
#include <windows.h>
#include <string>

namespace recientes {
    bool start(HINSTANCE hInst);       // load config, create window (hidden), register hold listener, start refresh timer
    void stop();                       // destroy window, timers, listener
    void show_window();                // fresh scan + show + activate
    void hide_window();
    bool is_visible();
    void toggle_window();
    void reload_config();              // re-read RECIENTES.txt and re-apply (timer interval, list length, show_location, hold_duration); Tanda D: also re-registers the two-key show hotkey on the module window thread
    std::wstring config_file_path();   // <exe dir>\RECIENTES.txt
}
