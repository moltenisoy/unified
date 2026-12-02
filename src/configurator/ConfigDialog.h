#pragma once
#include "common/Config.h"
#include <windows.h>
#include <string>
#include <vector>

namespace stage {

class ConfigDialog {
public:
    explicit ConfigDialog(HINSTANCE inst);
    ~ConfigDialog();
    ConfigDialog(const ConfigDialog&) = delete;
    ConfigDialog& operator=(const ConfigDialog&) = delete;

    [[nodiscard]] bool show();

private:
    HINSTANCE inst_;
    Config cfg_;
    HWND dlg_ = nullptr;
    // 7 páginas: 0..2 diapositivas de la pestaña Multitarea (CARRUSEL /
    // INMERSIVO / MULTITAREA DESACTIVADA, hijas del host recortador),
    // 3 Programas ignorados, 4 Venta · Gestos, 5 Captura y grabación,
    // 6 Recientes.
    HWND pages_[7] = {};
    HWND navigation_[5] = {};
    HBRUSH bg_brush_ = nullptr;
    HBRUSH sidebar_brush_ = nullptr;
    HFONT ui_font_ = nullptr;
    HFONT title_font_ = nullptr;
    // Fuente del wordmark lateral ("CONFIGURACION", 13 mayúsculas): misma
    // cara y peso que title_font_ recreada a menor tamaño cuando el título
    // de 22 pt desborda los 168 px del cartel (solo ocurre en Win11, donde
    // Segoe UI Variable Display mide ~244 px; en Vice, Bahnschrift SemiBold
    // Condensed, mide ~149 px y queda idéntica al título).
    HFONT wordmark_font_ = nullptr;
    HFONT section_font_ = nullptr;
    HFONT meta_font_ = nullptr;
    COLORREF bg_color_ = 0;
    COLORREF sidebar_color_ = 0;
    COLORREF card_color_ = 0;
    COLORREF border_color_ = 0;
    COLORREF muted_color_ = 0;
    COLORREF accent_color_ = 0;
    COLORREF text_color_ = 0;
    bool dark_mode_ = true;
    UiStyle ui_style_ = UiStyle::Win11;
    int active_page_ = 0;
    // Diapositiva Multitarea visible (0..2): determina el modo que se guarda
    // (A: auto+Classic, B: auto+Immersive, C: sin modo) aunque el usuario
    // esté visitando otra pestaña al pulsar Aplicar/Guardar.
    int active_slide_ = 0;
    // Transición deslizante entre diapositivas (WM_TIMER kSlideAnimTimer).
    bool slide_anim_ = false;
    int slide_from_ = 0;
    int slide_to_ = 0;
    DWORD slide_start_ = 0;
    UINT dpi_ = 96;
    // Tanda D, pestaña Archivos recientes: atajo de DOS teclas para mostrar
    // la ventana (claves hotkey_modifiers / hotkey_virtual_key de
    // RECIENTES.txt, mismos bits que captura: 1=Alt, 2=Ctrl, 4=Shift,
    // 8=Win). 0/0 = sin atajo. Viven en miembros porque la fila muestra la
    // etiqueta formateada en un STATIC y "Quitar" debe poder dejarla vacía
    // sin pasar por parseo de texto.
    int rec_hotkey_modifiers_ = 0;
    int rec_hotkey_vk_ = 0;
    // Tanda E, pestaña Captura y grabación: atajos de DOS teclas del módulo
    // (claves HotkeyModifiers/HotkeyVirtualKey y GrabHotkeyModifiers/
    // GrabHotkeyVirtualKey de CapturaAltC.cfg, mismos bits). Viven en
    // miembros por el mismo motivo que recientes. "Quitar" restablece la
    // combinación por defecto del módulo (Alt+C=1/67, Alt+R=1/82):
    // CapturaAltC.cfg no admite "sin atajo" (save_captura_native y
    // SaveSettings de Captura.cpp reescalan cualquier combo inválido a esos
    // mismos defaults).
    int cap_hotkey_modifiers_ = 0;
    int cap_hotkey_vk_ = 0;
    int cap_grab_hotkey_modifiers_ = 0;
    int cap_grab_hotkey_vk_ = 0;

    void detect_ui_palette();
    bool create_fonts();
    void apply_window_chrome();
    void paint_background(HDC dc);
    bool build_controls();
    void switch_page(int idx);
    void set_page_header(int page);
    // Desliza hacia la diapositiva target (0..2) actualizando el modo en
    // cfg_ según la diapositiva destino. Ignora la llamada si ya hay una
    // animación en curso o el destino no es una diapositiva Multitarea.
    void start_slide_switch(int target);
    void slide_anim_tick();
    void set_ui_style(UiStyle style);
    void apply_control_theme();
    void load_from_config();
    // Devuelve false (y avisa con un MessageBox) si algún edit numérico no
    // contiene un número válido; en ese caso no se modifica cfg_ ni se
    // escriben los ficheros nativos.
    bool save_to_config();
    bool validate_numeric_edits();
    void refresh_process_lists();
    void build_process_controls(HWND page);
    void normalize_ignored_processes();
    void set_classic_zoom_factor_enabled(bool enabled);
    void set_activation_edge_enabled(bool enabled);
    // Tanda D: pinta en el STATIC de la fila "Atajo para mostrar" la
    // etiqueta formateada del combo actual (mismo formato que captura vía
    // hotkey_to_label) o "(sin atajo)" si no lo hay.
    void set_rec_hotkey_label();
    // Tanda E: pinta en el STATIC de las filas "Atajo de captura" / "Atajo
    // de grabación" la etiqueta formateada de los miembros (mismo formato,
    // stage::hotkey_to_label); si el miembro no es un combo válido reescala
    // al default del módulo (Alt+C / Alt+R) y lo muestra.
    void set_cap_hotkey_label();
    void set_cap_grab_hotkey_label();
    void draw_control(const DRAWITEMSTRUCT& draw);

    static HWND find_child_recursive(HWND parent, int id);
    HWND child(int id) const { return find_child_recursive(dlg_, id); }
    bool cb(int id) const;
    int ed_int(int id) const;
    double ed_dbl(int id) const;
    void set_cb(int id, bool v);
    void set_ed(int id, int v);
    void set_ed_dbl(int id, double v);
    void set_combo(int id, int sel);
    int combo(int id) const;
    void set_text(int id, const std::wstring& s);
    std::wstring get_text(int id) const;

    static INT_PTR CALLBACK dlg_proc(HWND, UINT, WPARAM, LPARAM);
    INT_PTR handle(UINT msg, WPARAM wp, LPARAM lp);
};

}
