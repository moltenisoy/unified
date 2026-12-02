#pragma once
// ============================================================================
// RecientesPrivate.h - internal declarations shared between RecientesModule.cpp
// and RecientesGui.cpp. NOT part of the public API.
// ============================================================================
#include <windows.h>
#include <string>
#include <vector>
#include <atomic>

namespace recientes_impl {

// ---------------------------------------------------------------------------
// Messages marshalled onto the module UI thread.
// ---------------------------------------------------------------------------
#define RMWM_SCAN_DONE  (WM_APP + 1)   // worker -> UI: fresh scan results (lParam = new std::vector<std::wstring>*)
#define RMWM_TOGGLE     (WM_APP + 2)   // listener/other thread -> UI: toggle visibility (gui.py:338-339 marshals via after(0))
#define RMWM_RELOAD     (WM_APP + 3)   // reload_config() -> UI: re-apply timer interval etc.
#define RMWM_SHOW       (WM_APP + 4)   // cross-thread show_window()
#define RMWM_HIDE       (WM_APP + 5)   // cross-thread hide_window()
#define RMWM_STOP       (WM_APP + 6)   // cross-thread stop(): unconditional destroy (WM_CLOSE would only hide when run_in_background)

#define RM_TIMER_REFRESH 1            // SetTimer id for the auto-refresh timer (gui.py:329-336, 435-439)

// RegisterHotKey id for the two-key "show recientes" hotkey (Tanda D; same
// thread-affinity rules as the captura module: registered/unregistered on the
// thread that owns g_r.hwnd, so WM_HOTKEY reaches rec_wndproc). Timer ids and
// hotkey ids live in independent namespaces, so sharing the value 1 with
// RM_TIMER_REFRESH is safe (Captura.cpp does the same with kTimerTickId and
// kHotkeyId).
#define RM_HOTKEY_ID 1

// ---------------------------------------------------------------------------
// Categories (recientes_logic.py:34-71, order = Python dict insertion order).
// ---------------------------------------------------------------------------
enum RecientesCategory {
    CAT_EJECUTABLES = 0, CAT_IMAGENES, CAT_COMPRIMIDOS, CAT_AUDIO,
    CAT_VIDEO, CAT_CODIGO, CAT_DOCUMENTOS, CAT_VARIOS, CAT_COUNT
};

// ---------------------------------------------------------------------------
// Config (recientes_config.py:5-13 + Tanda D hotkey extension).
// ---------------------------------------------------------------------------
struct RecientesConfig {
    int    max_files_display        = 30;    // recientes_config.py:8
    bool   run_in_background        = false; // recientes_config.py:9
    int    refresh_interval_seconds = 300;   // recientes_config.py:10
    bool   show_location            = false; // recientes_config.py:11
    double hold_duration            = 1.0;   // recientes_config.py:12
    // Tanda D: atajo de DOS teclas para mostrar la ventana (claves
    // hotkey_modifiers / hotkey_virtual_key de RECIENTES.txt). Bits de
    // modificadores como captura: MOD_ALT=1, MOD_CONTROL=2, MOD_SHIFT=4,
    // MOD_WIN=8. 0/0 (o claves ausentes) = SIN atajo; el registro real lo
    // hace rec_apply_hotkey() en el hilo de la ventana.
    int    hotkey_modifiers         = 0;
    int    hotkey_virtual_key       = 0;     // 1-255; 0 = sin atajo
};

// One displayed row (recientes_gui.py:303-327 populate data).
struct RecientesRow {
    std::wstring path;      // full path (used for open actions)
    std::wstring name;      // filename        (gui.py:311)
    std::wstring location;  // parent path     (gui.py:312)
    int          category;  // CAT_*           (gui.py:313)
};

// ---------------------------------------------------------------------------
// Global module state. Painting/UI members are touched only on the UI thread;
// config is guarded by cfgLock; flags that cross threads are atomics.
// ---------------------------------------------------------------------------
struct RecientesState {
    // config (recientes_config.py) - guarded by cfgLock
    CRITICAL_SECTION          cfgLock;
    RecientesConfig           cfg;
    std::vector<std::wstring> rawConfigLines;   // lines kept verbatim for save (unknown keys / '#' comments)
    bool                      cfgLockInit = false;

    // window / process
    HINSTANCE          hInst        = nullptr;
    HWND               hwnd         = nullptr;
    std::atomic<bool>  visible{ false };
    std::atomic<bool>  stopping{ false };
    bool               shimOwnsPump = false;    // standalone main.cpp shim posts WM_QUIT on destroy
    UINT               dpi          = 96;       // GetDpiForWindow; layout scales by dpi/96

    // fonts (built per dpi, recientes_gui.py:283-296 + sizes gui.py:66-71)
    HFONT fontTitleGlyph = nullptr;  // "Segoe UI" 14pt, the \u2726 glyph (gui.py:425)
    HFONT fontTitle      = nullptr;  // "Segoe UI Semibold" 12pt (gui.py:426)
    HFONT fontName       = nullptr;  // "Segoe UI" 11pt (gui.py:69)
    HFONT fontLoc        = nullptr;  // "Segoe UI" 9pt (gui.py:70)
    HFONT fontStatus     = nullptr;  // "Segoe UI" 8pt (gui.py:416)
    HFONT fontEmpty      = nullptr;  // "Segoe UI" 12pt (gui.py:258)
    HFONT fontIcon       = nullptr;  // Segoe MDL2 Assets / Segoe UI Symbol 18pt (gui.py:287-294)
    HFONT fontIconFb     = nullptr;  // emoji fallback ("Segoe UI Emoji" if present else "Arial") 18pt
    int   iconFontMode   = 0;        // 0 = segoe_mdl2, 1 = unicode (gui.py:283-296)
    bool  catUseUnicode[CAT_COUNT] = {};  // per-category MDL2 glyph missing -> unicode emoji fallback

    // solid brush cache (created lazily on first paint, freed on WM_DESTROY)
    std::vector<std::pair<COLORREF, HBRUSH>> brushCache;

    // displayed data (UI thread only)
    std::vector<std::wstring> paths;   // current file list (gui.py:316 _file_paths_map)
    std::vector<RecientesRow> rows;    // rows rebuilt on every populate (gui.py:303-327)

    // scroll / hover state
    int  scrollOffset  = 0;   // top pixel offset into the row content
    int  hoverRow      = -1;  // hovered row index (gui.py:127-133)
    bool scrollbarHover= false; // gui.py:205-211
    bool scrollbarDrag = false; // gui.py:190-191
    bool menuOpen      = false;
    bool titleDrag     = false; // gui.py:371-378
    POINT titleDragStart  = {};  // cursor pos at drag start (gui.py:371-374)
    POINT titleDragWinPos = {};  // window pos at drag start (gui.py:375-378)
    bool trackingMouse = false;
    int  wheelAccum    = 0;     // WM_MOUSEWHEEL accumulator (gui.py:175-178 scrolls 3 units per notch)
    UINT timerIntervalMs = 0;  // current refresh timer period (0 = no timer)

    // scan worker
    std::atomic<bool> scanBusy{ false };

    // scan roots (recientes_logic.py:112-119 + SHGetKnownFolderPath, task item 6)
    std::vector<std::wstring> userDirs;

    // middle-button hold listener (mouse_listener.py)
    HANDLE                 holdCancelEvent = nullptr;  // mouse_listener.py:14 _timer_cancel
    std::atomic<long long> holdPressTick{ 0 };         // mouse_listener.py:12 _middle_pressed_time (steady_clock ticks)
};

extern RecientesState g_r;

// ---------------------------------------------------------------------------
// Shared helpers (implemented in RecientesModule.cpp).
// ---------------------------------------------------------------------------
int rec_category_for_path(const std::wstring& path);                     // recientes_logic.py:106-109
std::vector<std::wstring> rec_get_recent_files(int max_display);         // recientes_logic.py:254-282 (Windows branch)
bool rec_open_file(const std::wstring& path);                            // recientes_logic.py:371-385 (Windows branch)
void rec_open_file_location(const std::wstring& path);                   // recientes_logic.py:285-301 (Windows branch)
void rec_apply_refresh_timer(HWND hwnd);                                 // gui.py:332-336 / 435-439
// Tanda D: desregistra el atajo anterior y, si hay combo válido en la
// config, registra hotkey_modifiers+hotkey_virtual_key sobre hwnd con
// RegisterHotKey (MOD_NOREPEAT, como el módulo captura). Debe llamarse en el
// hilo dueño de hwnd (start() y el RMWM_RELOAD de rec_wndproc); un conflicto
// degrada en silencio (queda sin atajo, sin crash).
void rec_apply_hotkey(HWND hwnd);
std::wstring py_name_of(const std::wstring& path);                       // pathlib Path.name (gui.py:311)
std::wstring py_parent_of(const std::wstring& path);                     // pathlib Path.parent (gui.py:312)

// ---------------------------------------------------------------------------
// UI layer (implemented in RecientesGui.cpp).
// ---------------------------------------------------------------------------
LRESULT CALLBACK rec_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
bool rec_register_window_class(HINSTANCE hInst);   // CS_DBLCLKS class (rows use WM_LBUTTONDBLCLK, gui.py:91)
bool rec_create_window(HINSTANCE hInst);           // WS_POPUP 680x500 borderless, TOOLWINDOW+TOPMOST (gui.py:381-386)
void rec_center_window(HWND hwnd);                 // gui.py:363-369
void rec_build_fonts();                            // gui.py:283-296 (+ per-category glyph fallback checks)
void rec_destroy_fonts();                          // WM_DESTROY cleanup
void rec_populate_rows();                          // gui.py:303-327
void rec_kick_scan();                              // worker-thread scan; results via RMWM_SCAN_DONE
void rec_do_toggle(HWND hwnd);                     // gui.py:341-361 (_toggle_visibility_main_thread)
void rec_set_shim_owns_pump(bool v);               // called only by the standalone main.cpp shim

} // namespace recientes_impl
