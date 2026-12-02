// ===========================================================================
// NativeSettings.h - I/O bridge from the Unified configurator to the
// three native config files of the other modules:
//
//   1. %APPDATA%\OLINGUAN.ini            (gestures / GestureEngine.cpp)
//   2. %APPDATA%\CapturaAltC\CapturaAltC.cfg (capture / Captura.cpp)
//   3. <exe dir>\RECIENTES.txt           (recent / RecientesModule.cpp)
//
// SELF-CONTAINED: only Win32 + CRT headers; no includes from src/gestures or
// src/recent. Path resolution and I/O idioms replicate each module EXACTLY -
// see the "MIRROR:" comments in NativeSettings.cpp, which cite the mirrored
// source file and line ranges.
//
// Validation + clamping applied by every save (mirror module clamps:
// fps only 30/60; calidad 0-2; posicion 0-3; mb 0-1000000; vk 1-255; modifiers
// keep as-is; max_files 1-500; refresh 10-86400; hold 0.25-2.0).  All
// clamps also applied on load.
// ===========================================================================
#pragma once
#include <string>
namespace stage {

struct VentaNative {
    bool pin_topmost = true, wheel_opacity = true, brightness_gesture = true,
         volume_gesture = true, side_scroll = true, side_nav = true,
         allow_injected_wheel = true;
};
struct CapturaNative {
    bool mostrar_notificacion = true;
    int  hotkey_modifiers = 1;  int hotkey_vk = 67;          // MOD_ALT, 'C'
    bool notificacion_grabacion = true;
    int  grab_hotkey_modifiers = 1; int grab_hotkey_vk = 82; // MOD_ALT, 'R'
    bool mostrar_timer = true;  int posicion_timer = 0;      // 0-3
    int  fps = 30;              int calidad = 2;             // 30/60, 0-2
    int  tamano_maximo_mb = 0;  bool audio = true;           // 0 = unlimited
    std::wstring carpeta_capturas, carpeta_grabaciones;      // empty = module default
};
struct RecientesNative {
    int  max_files_display = 30;
    bool run_in_background = false;
    int  refresh_interval_seconds = 300;
    bool show_location = false;
    double hold_duration = 1.0;
    // Tanda D: atajo de DOS teclas para mostrar la ventana de recientes
    // (claves hotkey_modifiers / hotkey_virtual_key de RECIENTES.txt, mismo
    // formato de bits que CapturaAltC.cfg: 1=MOD_ALT, 2=MOD_CONTROL,
    // 4=MOD_SHIFT, 8=MOD_WIN). 0/0 o claves ausentes = SIN atajo.
    int  hotkey_modifiers = 0;
    int  hotkey_virtual_key = 0;   // 1-255; 0 = sin atajo
};

// Path helpers (replicate module logic exactly):
std::wstring venta_ini_path();        // %APPDATA%\OLINGUAN.ini, fallback L"OLINGUAN.ini"
// Cubre solo modo no portable (%APPDATA%\CapturaAltC\CapturaAltC.cfg); si se
// define CAPTURA_SETTINGS_PORTABLE, la implementación debe espejar
// InitializeSettingsStorage().
std::wstring captura_cfg_path();      // %APPDATA%\CapturaAltC\CapturaAltC.cfg
std::wstring recientes_txt_path();    // <exe dir>\RECIENTES.txt

// best-effort; implementación con temp+MoveFileExW; errores silenciosos
// (firma congelada devuelve void).
VentaNative   load_venta_native();    void save_venta_native(const VentaNative&);
// best-effort; implementación con temp+MoveFileExW; errores silenciosos
// (firma congelada devuelve void).
CapturaNative load_captura_native(); void save_captura_native(const CapturaNative&);
// best-effort; implementación con temp+MoveFileExW; errores silenciosos
// (firma congelada devuelve void).
// La implementación en NativeSettings.cpp debe leer RECIENTES.txt crudo,
// modificar solo las claves conocidas (las 5 de recientes_config.py más las
// dos del atajo de Tanda D: hotkey_modifiers / hotkey_virtual_key) y
// conservar comentarios/líneas desconocidas (no se pasa rawConfigLines por
// firma congelada).
RecientesNative load_recientes_native(); void save_recientes_native(const RecientesNative&);

// Hotkey label helpers for the ConfigDialog UI (mirrors the OLINGUAN/Captura
// formatting: "Ctrl+Alt+Shift+Win" prefixes in that order + key name, e.g.
// "Alt+C").  modifiers bits: 1=MOD_ALT, 2=MOD_CONTROL, 4=MOD_SHIFT, 8=MOD_WIN.
//
// hotkey_to_label: writes the display label and returns true; returns false
//   if out is null or vk is outside 1..255.
// hotkey_to_label rechaza vk fuera de 1..255; validación final
//   (modificadores no vacíos, vk != VK_ESCAPE) y conversión de nombres de
//   tecla es responsabilidad del caller/implementación; reutilizar
//   VirtualKeyName/FormatHotkey de Captura.cpp.
// Tanda E: label_to_hotkey (parseo etiqueta -> mods+vk) fue eliminada: sus
// únicos llamadores eran los EDIT de los atajos de captura, sustituidos por
// el cuadro secuencial de DOS teclas (venta::capture_two_key_hotkey). Los
// atajos viven ahora en miembros de ConfigDialog y ya no se parsea texto.
// hotkey_to_label sigue viva para las etiquetas de captura y de recientes.
bool hotkey_to_label(int modifiers, int vk, std::wstring* out);

} // namespace stage
