#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"
#include "common/Win32Util.h"
#include "common/Ipc.h"
#include "common/NativeSettings.h"
#if defined(UNIFIED_INTEGRATED)
#include "gestures/GestureEngine.h"
#include "recent/RecientesModule.h"
#endif

#include <algorithm>
#include <cmath>
#include <commctrl.h>
#include <cwchar>
#include <iterator>
#include <limits>
#include <string>

namespace stage {
namespace {

std::wstring trimmed(std::wstring value) {
    const size_t first = value.find_first_not_of(L" \t");
    if (first == std::wstring::npos) return std::wstring();
    const size_t last = value.find_last_not_of(L" \t");
    return value.substr(first, last - first + 1);
}

// Valida un atajo global con el mismo formato que acepta el parser del
// daemon (GlobalHotkeys.cpp, parse_hotkey): modificadores Ctrl/Alt/Shift/Win
// —Control/Windows/AltGr como alias— y una tecla final. La tecla puede ser
// una letra o un dígito (exigen al menos un modificador, igual que en el
// daemon, para no tragarse el tecleo normal) o F1-F24. Un valor vacío
// deshabilita el atajo y también es válido. En out deja la forma canónica
// ("Alt+Shift+T"), con trim y mayúsculas normalizadas; devuelve false si el
// texto no encaja.
bool normalize_hotkey(const std::wstring& text, std::wstring& out) {
    out.clear();
    const std::wstring flat = trimmed(text);
    if (flat.empty()) return true;

    std::vector<std::wstring> tokens;
    std::wstring current;
    for (size_t i = 0; i <= flat.size(); ++i) {
        const wchar_t c = i < flat.size() ? flat[i] : L'+';
        if (c != L'+') {
            current += c;
            continue;
        }
        const std::wstring token = trimmed(current);
        current.clear();
        if (token.empty()) return false;  // "Alt++T", "Alt+", "+Alt"
        std::wstring lowered;
        for (wchar_t ch : token) {
            if (ch >= L'A' && ch <= L'Z') {
                lowered += static_cast<wchar_t>(ch - L'A' + L'a');
            } else if ((ch >= L'a' && ch <= L'z') ||
                       (ch >= L'0' && ch <= L'9')) {
                lowered += ch;
            } else {
                return false;  // cada token: solo letras y dígitos
            }
        }
        tokens.push_back(lowered);
    }

    std::vector<std::wstring> modifiers;
    std::wstring key;
    for (const std::wstring& token : tokens) {
        const wchar_t* modifier = nullptr;
        if (token == L"ctrl" || token == L"control") {
            modifier = L"Ctrl";
        } else if (token == L"alt") {
            modifier = L"Alt";
        } else if (token == L"shift") {
            modifier = L"Shift";
        } else if (token == L"win" || token == L"windows") {
            modifier = L"Win";
        } else if (token == L"altgr") {
            modifier = L"AltGr";
        }
        if (modifier) {
            if (std::find(
                    modifiers.begin(), modifiers.end(),
                    std::wstring(modifier)) == modifiers.end()) {
                modifiers.push_back(modifier);
            }
            continue;
        }
        if (!key.empty()) return false;  // solo una tecla final
        if (token.size() == 1) {
            // Igual que el daemon: una tecla suelta exige modificador.
            if (modifiers.empty()) return false;
            const wchar_t c = token[0];
            key.push_back(
                (c >= L'0' && c <= L'9')
                    ? c
                    : static_cast<wchar_t>(c - L'a' + L'A'));
        } else if (token[0] == L'f') {
            int function = 0;
            for (size_t d = 1; d < token.size(); ++d) {
                if (token[d] < L'0' || token[d] > L'9') return false;
                function = function * 10 + (token[d] - L'0');
            }
            if (function < 1 || function > 24) return false;
            key = L"F" + std::to_wstring(function);
        } else {
            return false;
        }
    }
    if (key.empty()) return false;  // "Ctrl+Shift" no es un atajo

    for (const std::wstring& part : modifiers) {
        out += part;
        out += L'+';
    }
    out += key;
    return true;
}

// Equivalente de show_error_message (ámbito de fichero en
// ConfigDialogMessages.cpp): mismo título, icono y botón.
void show_hotkey_error(HWND owner) noexcept {
    MessageBoxW(
        owner,
        L"Atajo global no válido. Usa el formato Mod+Tecla (por ejemplo "
        L"Alt+Shift+T) con modificadores Ctrl, Alt, Shift o Win y una "
        L"letra, un dígito o F1-F24, o déjalo vacío para desactivarlo. "
        L"No se ha modificado ningún atajo.",
        L"Unified",
        MB_OK | MB_ICONERROR);
}

}  // namespace

ConfigDialog::ConfigDialog(HINSTANCE inst) : inst_(inst) {
    cfg_.load();
    cfg_.start_with_system = is_run_on_startup();
    // El estilo guardado debe estar vigente ANTES de show(): show() llama
    // detect_ui_palette() y publica la paleta. Sin esta copia se abría
    // siempre con Win11 (valor por defecto del miembro) y load_from_config()
    // solo cambiaba ui_style_ después, dejando barra lateral Vice junto a
    // tarjetas/controles Win11 (P0).
    ui_style_ = cfg_.ui_style;
}

// Título y subtítulo del sector superior por página (7 entradas). En la
// pestaña Multitarea el título ES el nombre del modo de la diapositiva
// visible (CARRUSEL / INMERSIVO / MULTITAREA DESACTIVADA).
void ConfigDialog::set_page_header(int page) {
    static const wchar_t* const titles[] = {
        L"CARRUSEL",
        L"INMERSIVO",
        L"MULTITAREA DESACTIVADA",
        L"Programas ignorados",
        L"Gestos del ratón",
        L"Captura y grabación",
        L"Archivos recientes"
    };
    static const wchar_t* const subtitles[] = {
        L"Fila de miniaturas: activación, rueda, zoom y tarjetas",
        L"Figuras 3D: fondo, reflejo y capas de información",
        L"Ningún modo activo: atajos globales, bandeja y sistema",
        L"Decide qué programas quedan fuera del carrusel",
        L"Fijar ventanas, opacidad, volumen, brillo y navegación",
        L"Atajos y opciones de captura y grabación",
        L"Ventana de archivos recientes: atajo y refresco"
    };
    if (page < 0 || page >= 7) return;
    set_text(IDC_PAGE_TITLE, titles[page]);
    set_text(IDC_PAGE_SUBTITLE, subtitles[page]);
    if (HWND subtitle_ctl = child(IDC_PAGE_SUBTITLE)) {
        MoveWindow(
            subtitle_ctl,
            config_dialog_px(232), config_dialog_px(60),
            config_dialog_px(640), config_dialog_px(18), TRUE);
    }
    // Flechas del sector superior: cada diapositiva expone solo las que
    // existen (A: → inmersivo; B: ← carrusel y → desactivada; C: ← inmersivo)
    // y se ocultan por completo fuera de la pestaña Multitarea.
    const bool multitarea = page <= 2;
    if (HWND prev = child(IDC_MT_PREV)) {
        ShowWindow(prev, multitarea && page > 0 ? SW_SHOW : SW_HIDE);
    }
    if (HWND next = child(IDC_MT_NEXT)) {
        ShowWindow(next, multitarea && page < 2 ? SW_SHOW : SW_HIDE);
    }
}

void ConfigDialog::switch_page(int idx) {
    if (idx < 0 || idx >= 7) return;
    active_page_ = idx;
    if (idx <= 2) active_slide_ = idx;
    for (int i = 0; i < 7; ++i) {
        if (i == idx) ShowWindow(pages_[i], SW_SHOW);
        else          ShowWindow(pages_[i], SW_HIDE);
        // Las diapositivas deslizantes se reposician en el origen al
        // ocultarse: la próxima animación parte de la geometría limpia.
        if (i <= 2 && i != idx) {
            SetWindowPos(
                pages_[i], nullptr,
                config_dialog_px(0), config_dialog_px(0), 0, 0,
                SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    // Selección de nav: la pestaña 01 agrupa las tres diapositivas, así que
    // se repinta la barra lateral completa y draw_control recalcula cuál de
    // las cinco entradas queda activa (idx<=2 → nav 0; si no, idx-2).
    for (int n = 0; n < 5; ++n) {
        if (navigation_[n]) {
            InvalidateRect(navigation_[n], nullptr, TRUE);
        }
    }
    set_page_header(idx);
    if (idx == 3) refresh_process_lists();
}

// Cambio de diapositiva por flecha: fija el modo en memoria según el
// destino (la diapositiva visible determina el modo), prepara la transición
// deslizante y arranca el WM_TIMER. La persistencia ocurre en
// Aplicar/Guardar con el flujo existente.
void ConfigDialog::start_slide_switch(int target) {
    if (slide_anim_) return;                       // ignora clics en plena animación
    if (target < 0 || target > 2) return;
    if (active_page_ < 0 || active_page_ > 2) return;
    if (active_page_ == target) return;
    if (!pages_[active_page_] || !pages_[target]) return;

    // Semántica de modo: A = carrusel clásico, B = inmersivo, C = ninguno.
    if (target == 0) {
        cfg_.auto_mode_enabled = true;
        cfg_.carousel.layout = CarouselLayoutMode::Classic;
    } else if (target == 1) {
        cfg_.auto_mode_enabled = true;
        cfg_.carousel.layout = CarouselLayoutMode::Immersive;
    } else {
        cfg_.auto_mode_enabled = false;
    }

    slide_anim_ = true;
    slide_from_ = active_page_;
    slide_to_ = target;
    active_slide_ = target;
    slide_start_ = GetTickCount();
    // La cabecera (título CARRUSEL / INMERSIVO / MULTITAREA DESACTIVADA y
    // flechas) cambia de inmediato; las diapositivas se deslizan debajo.
    set_page_header(target);
    // Coloca la diapositiva entrante justo fuera del borde por donde entra.
    const int w = config_dialog_px(kPageW);
    const int start_x = target > slide_from_ ? w : -w;
    SetWindowPos(
        pages_[target], nullptr, start_x, 0, 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(pages_[target], SW_SHOW);
    SetTimer(dlg_, kSlideAnimTimer, kSlideAnimIntervalMs, nullptr);
    slide_anim_tick();
}

void ConfigDialog::slide_anim_tick() {
    if (!slide_anim_ || !dlg_) return;
    const double raw = static_cast<double>(
        GetTickCount() - slide_start_) /
        static_cast<double>(kSlideAnimDurationMs);
    const double t = (std::min)(1.0, (std::max)(0.0, raw));
    // Easing smoothstep: arranque y llegada suaves.
    const double ease = t * t * (3.0 - 2.0 * t);
    const int w = config_dialog_px(kPageW);
    const int dir = slide_to_ > slide_from_ ? 1 : -1;
    // Ambas diapositivas avanzan juntas (se tocan sin solaparse): la que
    // sale se desplaza hacia fuera y la que entra la sustituye.
    const int x_from = -dir * static_cast<int>(w * ease);
    const int x_to = dir * static_cast<int>(w * (1.0 - ease));
    SetWindowPos(
        pages_[slide_from_], nullptr, x_from, 0, 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(
        pages_[slide_to_], nullptr, x_to, 0, 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    // El host recorta a las diapositivas: repinta su fondo para que la banda
    // descubierta no deje estelas (WS_CLIPCHILDREN excluye a los hijos).
    if (HWND host = GetParent(pages_[slide_to_])) {
        RECT area{0, 0, config_dialog_px(kPageW), config_dialog_px(kPageH)};
        InvalidateRect(host, &area, FALSE);
    }
    if (t >= 1.0) {
        KillTimer(dlg_, kSlideAnimTimer);
        ShowWindow(pages_[slide_from_], SW_HIDE);
        // Ambas quedan en el origen para el próximo ciclo.
        SetWindowPos(
            pages_[slide_from_], nullptr, 0, 0, 0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(
            pages_[slide_to_], nullptr, 0, 0, 0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        active_page_ = slide_to_;
        slide_anim_ = false;
    }
}

bool ConfigDialog::cb(int id) const {
    HWND h = child(id);
    if (!h) return false;
    const LONG_PTR toggle_state = GetWindowLongPtrW(h, GWLP_USERDATA);
    if (toggle_state == 1 || toggle_state == 2) {
        return toggle_state == 2;
    }
    return SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
}
void ConfigDialog::set_cb(int id, bool v) {
    HWND h = child(id);
    if (!h) return;

    const LONG_PTR toggle_state = GetWindowLongPtrW(h, GWLP_USERDATA);
    if (toggle_state == 1 || toggle_state == 2) {
        if (!SetWindowLongPtrW(h, GWLP_USERDATA, v ? 2 : 1)) {
            return;
        }
        InvalidateRect(h, nullptr, TRUE);
    } else {
        SendMessageW(h, BM_SETCHECK, v ? BST_CHECKED : BST_UNCHECKED, 0);
    }
}
void ConfigDialog::set_ed(int id, int v) {
    wchar_t buf[32] = {};
    const int written = swprintf(buf, 32, L"%d", v);
    if (written < 0 || written >= 32) {
        set_text(id, L"");
        return;
    }
    set_text(id, buf);
}
void ConfigDialog::set_ed_dbl(int id, double v) {
    if (!std::isfinite(v)) {
        set_text(id, L"");
        return;
    }
    wchar_t buf[32] = {};
    const int written = swprintf(buf, 32, L"%.3f", v);
    if (written < 0 || written >= 32) {
        set_text(id, L"");
        return;
    }
    set_text(id, buf);
}
void ConfigDialog::set_combo(int id, int sel) {
    HWND h = child(id);
    if (h) SendMessageW(h, CB_SETCURSEL, sel, 0);
}
int ConfigDialog::combo(int id) const {
    HWND h = child(id);
    if (!h) return 0;
    const LRESULT selection = SendMessageW(h, CB_GETCURSEL, 0, 0);
    return selection == CB_ERR ? 0 : static_cast<int>(selection);
}

void ConfigDialog::set_activation_edge_enabled(bool enabled) {
    if (HWND edge = child(IDC_CAR_EDGE)) {
        EnableWindow(edge, enabled);
        InvalidateRect(edge, nullptr, TRUE);
    }
}

void ConfigDialog::set_classic_zoom_factor_enabled(bool enabled) {
    HWND factor = child(IDC_CAR_ZOOMF);
    if (!factor) return;
    EnableWindow(factor, enabled);
    // Los steppers son BUTTONS owner-draw con ids kStepper*Base+id (no hay
    // UpDowns buddy): sin esto quedaban operables con el edit deshabilitado.
    if (HWND minus = child(kStepperMinusBase + IDC_CAR_ZOOMF)) {
        EnableWindow(minus, enabled);
        InvalidateRect(minus, nullptr, TRUE);
    }
    if (HWND plus = child(kStepperPlusBase + IDC_CAR_ZOOMF)) {
        EnableWindow(plus, enabled);
        InvalidateRect(plus, nullptr, TRUE);
    }
}
void ConfigDialog::set_text(int id, const std::wstring& s) {
    HWND h = child(id);
    if (h) SetWindowTextW(h, s.c_str());
}
std::wstring ConfigDialog::get_text(int id) const {
    HWND h = child(id);
    if (!h) return L"";
    const int length = GetWindowTextLengthW(h);
    if (length <= 0 || length == (std::numeric_limits<int>::max)()) {
        return L"";
    }
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(h, value.data(), length + 1);
    if (copied <= 0) return L"";
    value.resize(static_cast<size_t>(copied));
    return value;
}

// Tanda D: etiqueta del atajo de la pestaña Archivos recientes en el STATIC
// de la tarjeta. Mismo formato que captura (stage::hotkey_to_label,
// NativeSettings.cpp:810-821) y "(sin atajo)" cuando no hay combo (los
// miembros quedan normalizados a 0/0).
void ConfigDialog::set_rec_hotkey_label() {
    std::wstring label;
    if (rec_hotkey_modifiers_ != 0 && rec_hotkey_vk_ != 0 &&
        hotkey_to_label(rec_hotkey_modifiers_, rec_hotkey_vk_, &label)) {
        set_text(IDC_REC_HOTKEY, label);
        return;
    }
    rec_hotkey_modifiers_ = 0;
    rec_hotkey_vk_ = 0;
    set_text(IDC_REC_HOTKEY, L"(sin atajo)");
}

// Tanda E: etiquetas de las filas "Atajo de captura" / "Atajo de grabación".
// A diferencia de recientes, CapturaAltC.cfg no admite "sin atajo": si el
// miembro no es un combo válido (p. ej. 0/0 tras "Quitar"), se reescala al
// default del módulo (Alt+C = MOD_ALT+'C', Alt+R = MOD_ALT+'R') ANTES de
// guardar, exactamente lo que save_captura_native (NativeSettings.cpp) y
// SaveSettings (Captura.cpp) aplican como fallback.
void ConfigDialog::set_cap_hotkey_label() {
    std::wstring label;
    if (hotkey_to_label(cap_hotkey_modifiers_, cap_hotkey_vk_, &label)) {
        set_text(IDC_CAP_HOTKEY, label);
        return;
    }
    cap_hotkey_modifiers_ = 1;
    cap_hotkey_vk_ = 67;
    if (hotkey_to_label(cap_hotkey_modifiers_, cap_hotkey_vk_, &label)) {
        set_text(IDC_CAP_HOTKEY, label);
    }
}

void ConfigDialog::set_cap_grab_hotkey_label() {
    std::wstring label;
    if (hotkey_to_label(cap_grab_hotkey_modifiers_, cap_grab_hotkey_vk_, &label)) {
        set_text(IDC_CAP_GRAB_HOTKEY, label);
        return;
    }
    cap_grab_hotkey_modifiers_ = 1;
    cap_grab_hotkey_vk_ = 82;
    if (hotkey_to_label(cap_grab_hotkey_modifiers_, cap_grab_hotkey_vk_, &label)) {
        set_text(IDC_CAP_GRAB_HOTKEY, label);
    }
}

void ConfigDialog::load_from_config() {
    // Normalmente ui_style_ ya viene del constructor (P0); si cfg_ hubiera
    // cambiado por otra vía, se re-detecta la paleta para no mezclar estilos.
    if (ui_style_ != cfg_.ui_style) {
        ui_style_ = cfg_.ui_style;
        detect_ui_palette();
    }
    // El modo NO se carga en control alguno: la diapositiva Multitarea
    // visible lo determina (switch_page inicial) y save_to_config lo
    // deriva de active_slide_.
    set_cb(IDC_GEN_STARTUP,   cfg_.start_with_system);
    set_cb(IDC_GEN_TRAY,      cfg_.show_tray_icon);
    set_cb(IDC_GEN_HIDE_FG,   cfg_.hide_foreground_thumbnail);

    set_combo(IDC_CAR_EDGE, (int)cfg_.carousel.edge);
    set_ed_dbl(IDC_CAR_SMOOTH, cfg_.carousel.smoothness);
    // Selector segmentado "Pasos por rueda": no hay edit que cargar. El
    // valor guardado se SNAPA al nivel más cercano de kCarouselStepLevels
    // (valores viejos arbitrarios de [carousel] scroll_steps se redondean al
    // nivel más próximo) y el guardado escribe siempre el valor exacto del
    // nivel elegido; el dibujo de los chips deriva el nivel de cfg_.
    cfg_.carousel.scroll_steps =
        kCarouselStepLevels[
            config_dialog_step_level(cfg_.carousel.scroll_steps)];
    set_combo(IDC_CAR_ZOOM_MODE, static_cast<int>(cfg_.carousel.zoom_mode));
    set_ed_dbl(IDC_CAR_ZOOMF, cfg_.carousel.zoom_factor);
    set_classic_zoom_factor_enabled(
        cfg_.carousel.zoom_mode != ClassicZoomMode::None);
    set_ed(IDC_CAR_WHEELZONE, cfg_.carousel.scroll_zone_depth_px);
    set_combo(IDC_TH_SCROLL_STYLE,
              static_cast<int>(cfg_.carousel.scroll_animation));

    {
        HWND hs = child(IDC_TH_SIZE);
        if (hs) SendMessageW(hs, TBM_SETPOS, TRUE, cfg_.thumb.size);
        set_text(IDC_TH_SIZE_VALUE,
                 std::to_wstring(cfg_.thumb.size) + L" px");
    }
    set_ed(IDC_TH_SP,cfg_.thumb.spacing);
    set_ed(IDC_TH_MG,cfg_.thumb.margin);
    set_cb(IDC_TH_ANIM, cfg_.thumb.animate_entry);
    set_combo(IDC_TH_ENTRY_STYLE,
              static_cast<int>(cfg_.thumb.entry_animation));
    set_cb(IDC_TH_PRELOAD, cfg_.thumb.keep_preloaded_when_hidden);
    set_cb(IDC_TH_BORDER, cfg_.thumb.show_border);
    set_ed(IDC_TH_BTHICK, cfg_.thumb.border_thickness);
    set_cb(IDC_TH_FRAME, cfg_.thumb.show_frame);
    set_combo(IDC_TH_FRAME_STYLE,
              static_cast<int>(cfg_.thumb.frame_style));
    set_cb(IDC_TH_NAME, cfg_.thumb.show_name);
    set_combo(IDC_TH_NAME_POS, (int)cfg_.thumb.name_position);
    set_cb(IDC_TH_CLOSE, cfg_.thumb.show_close_btn);
    set_combo(IDC_TH_CLOSE_POS, (int)cfg_.thumb.close_btn_position);
    set_cb(IDC_TH_RAM, cfg_.thumb.show_ram_counter);
    set_combo(IDC_TH_RAM_POS, (int)cfg_.thumb.ram_position);
    set_combo(IDC_TH_QUALITY,
              cfg_.thumb.render_scale_percent >= 88 ? 0 :
              cfg_.thumb.render_scale_percent >= 63 ? 1 : 2);
    {
        const std::wstring& path = cfg_.thumb.fallback_image_path;
        const size_t separator = path.find_last_of(L"\\/");
        const std::wstring file_name = path.empty()
            ? L"Ícono predeterminado"
            : path.substr(
                separator == std::wstring::npos ? 0 : separator + 1);
        set_text(IDC_TH_FALLBACK_PATH, file_name);
    }

    {
        const std::wstring& path = cfg_.immersive.background_image_path;
        const size_t separator = path.find_last_of(L"\\/");
        set_text(
            IDC_IMM_BG_IMAGE_PATH,
            path.empty()
                ? L"Sin imagen de fondo"
                : path.substr(
                    separator == std::wstring::npos ? 0 : separator + 1));
        wchar_t color_text[32] = {};
        const int color_written = swprintf(
            color_text, 32, L"#%06X",
            cfg_.immersive.background_color & 0xFFFFFF);
        if (color_written > 0 && color_written < 32) {
            set_text(IDC_IMM_BG_COLOR_VALUE, color_text);
        }
    }
    set_cb(IDC_IMM_REFLECT, cfg_.immersive.reflection_enabled);
    set_cb(IDC_IMM_BORDER, cfg_.immersive.show_border);
    set_cb(IDC_IMM_FLOAT_LABELS, cfg_.immersive.floating_labels);
    set_cb(IDC_IMM_SETTLE_LAYERS, cfg_.immersive.overlays_on_settle);
    set_cb(IDC_IMM_OVERLAY_FADE, cfg_.immersive.overlays_fade);
    set_ed_dbl(IDC_IMM_BG_OPACITY, cfg_.immersive.background_opacity);
    // Las capas nombre/cerrar/RAM ya no se duplican en el modo inmersivo:
    // leen el mismo ThumbnailCfg compartido que la diapositiva CARRUSEL
    // (ImmersiveCarousel usa config.thumb.*), así que solo se cargan los
    // controles TH_* de esa diapositiva.
    set_activation_edge_enabled(
        cfg_.activation.method == ActivationMethod::HoverZone);

    set_cb(IDC_ALT_EN, cfg_.alttab.enabled);
    set_cb(IDC_ALT_HOLD, cfg_.alttab.hold_alt_advance);
    set_text(IDC_HK_TOGGLE_AUTO, cfg_.hotkeys.toggle_auto);
    set_text(IDC_HK_OPEN_SETTINGS, cfg_.hotkeys.open_settings);

    set_combo(IDC_ACT_METHOD, (int)cfg_.activation.method);
    set_ed(IDC_ACT_DEPTH, cfg_.activation.hover_depth_px);
    set_ed(IDC_ACT_DELAY, cfg_.activation.hover_delay_ms);
    set_ed_dbl(IDC_ACT_HOLD_SECS, cfg_.activation.middle_hold_seconds);

    // Venta · Gestos
    {
        VentaNative v = load_venta_native();
        set_cb(IDC_VENTA_PIN_TOPMOST, v.pin_topmost);
        set_cb(IDC_VENTA_WHEEL_OPACITY, v.wheel_opacity);
        set_cb(IDC_VENTA_BRIGHTNESS, v.brightness_gesture);
        set_cb(IDC_VENTA_VOLUME, v.volume_gesture);
        set_cb(IDC_VENTA_SIDE_SCROLL, v.side_scroll);
        set_cb(IDC_VENTA_SIDE_NAV, v.side_nav);
        set_cb(IDC_VENTA_ALLOW_INJECTED, v.allow_injected_wheel);
    }

    // Captura y grabación
    {
        CapturaNative c = load_captura_native();
        set_cb(IDC_CAP_NOTIF, c.mostrar_notificacion);
        // Tanda E: atajos de DOS teclas en miembros (STATIC con etiqueta
        // formateada; el cuadro secuencial los fija con "Cambiar...").
        cap_hotkey_modifiers_ = c.hotkey_modifiers;
        cap_hotkey_vk_ = c.hotkey_vk;
        cap_grab_hotkey_modifiers_ = c.grab_hotkey_modifiers;
        cap_grab_hotkey_vk_ = c.grab_hotkey_vk;
        set_cap_hotkey_label();
        set_cap_grab_hotkey_label();
        set_cb(IDC_CAP_NOTIF_GRAB, c.notificacion_grabacion);
        set_cb(IDC_CAP_TIMER, c.mostrar_timer);
        set_combo(IDC_CAP_TIMER_POS, c.posicion_timer);
        set_combo(IDC_CAP_FPS, c.fps == 60 ? 1 : 0);
        set_combo(IDC_CAP_CALIDAD, c.calidad);
        set_ed(IDC_CAP_MAXMB, c.tamano_maximo_mb);
        set_cb(IDC_CAP_AUDIO, c.audio);
        set_text(IDC_CAP_CARPETA_CAP, c.carpeta_capturas);
        set_text(IDC_CAP_CARPETA_GRAB, c.carpeta_grabaciones);
    }

    // Recientes
    {
        RecientesNative r = load_recientes_native();
        set_ed(IDC_REC_MAXFILES, r.max_files_display);
        set_cb(IDC_REC_SHOW_LOCATION, r.show_location);
        set_cb(IDC_REC_BG, r.run_in_background);
        set_ed(IDC_REC_REFRESH, r.refresh_interval_seconds);
        set_ed_dbl(IDC_REC_HOLD, r.hold_duration);
        // Tanda D: atajo de DOS teclas para mostrar la ventana (0/0 = sin
        // atajo). La etiqueta formateada va al STATIC de la fila.
        rec_hotkey_modifiers_ = r.hotkey_modifiers;
        rec_hotkey_vk_ = r.hotkey_virtual_key;
        set_rec_hotkey_label();
    }
}

// Valida los edits numéricos ANTES de tocar cfg_ o de escribir los ficheros
// nativos. parse_decimal_strict acepta coma decimal (0,82); cualquier texto
// vacío o no numérico se rechaza con un aviso claro y el diálogo conserva los
// valores anteriores de cfg_ (no se guarda nada). Antes, ed_int/ed_dbl caían
// en silencio al mínimo del spec (0,82 -> 0.000 en opacidad, 0,5 s -> 0.25 s
// en hold), corrompiendo ajustes ya guardados.
bool ConfigDialog::validate_numeric_edits() {
    struct Field {
        int id;
        const wchar_t* label;
    };
    static constexpr Field kFields[] = {
        {IDC_CAR_SMOOTH,      L"Suavidad"},
        {IDC_CAR_ZOOMF,       L"Factor de zoom"},
        {IDC_CAR_WHEELZONE,   L"Zona de rueda"},
        {IDC_TH_SP,           L"Espaciado"},
        {IDC_TH_MG,           L"Margen exterior"},
        {IDC_TH_BTHICK,       L"Grosor del borde"},
        {IDC_ACT_DEPTH,       L"Profundidad"},
        {IDC_ACT_DELAY,       L"Retardo (ms)"},
        {IDC_ACT_HOLD_SECS,   L"Segundos de presión"},
        {IDC_IMM_BG_OPACITY,  L"Opacidad del fondo"},
        {IDC_CAP_MAXMB,       L"Límite MB"},
        {IDC_REC_MAXFILES,    L"Máximo de archivos"},
        {IDC_REC_REFRESH,     L"Intervalo de refresco (s)"},
        {IDC_REC_HOLD,        L"Duración hold (s)"},
    };
    for (const Field& field : kFields) {
        const std::wstring text = get_text(field.id);
        if (config_dialog_numeric_text_valid(field.id, text)) continue;
        std::wstring message = L"Valor no válido en \"";
        message += field.label;
        message += L"\". Escribe un número (se admite la coma decimal) "
                   L"dentro del rango permitido. No se ha guardado nada.";
        MessageBoxW(
            dlg_, message.c_str(), L"Unified",
            MB_OK | MB_ICONWARNING);
        if (HWND edit = child(field.id)) {
            SetFocus(edit);
            SendMessageW(edit, EM_SETSEL, 0, -1);
        }
        return false;
    }
    return true;
}

bool ConfigDialog::save_to_config() {
    if (!validate_numeric_edits()) return false;

    cfg_.start_with_system = cb(IDC_GEN_STARTUP);
    cfg_.show_tray_icon    = cb(IDC_GEN_TRAY);
    cfg_.hide_foreground_thumbnail = cb(IDC_GEN_HIDE_FG);
    cfg_.ui_style          = ui_style_;
    // El modo lo determina la diapositiva Multitarea visible (o la última
    // visible antes de pasar a otra pestaña): A = carrusel clásico,
    // B = inmersivo, C = multitarea desactivada. En C el layout persistido
    // no cambia: sin modo activo, el daemon solo lee auto_mode_enabled.
    if (active_slide_ == 0) {
        cfg_.auto_mode_enabled = true;
        cfg_.carousel.layout = CarouselLayoutMode::Classic;
    } else if (active_slide_ == 1) {
        cfg_.auto_mode_enabled = true;
        cfg_.carousel.layout = CarouselLayoutMode::Immersive;
    } else {
        cfg_.auto_mode_enabled = false;
    }
    cfg_.carousel.edge          = (ScreenEdge)combo(IDC_CAR_EDGE);
    cfg_.carousel.smoothness    = ed_dbl(IDC_CAR_SMOOTH);
    // scroll_steps no se lee de control alguno: lo fija el selector
    // segmentado de 5 niveles (WM_COMMAND de IDC_CAR_STEP_L0..L4 escribe en
    // cfg_ el valor exacto del nivel elegido) y load_from_config lo mantiene
    // ajustado a los niveles válidos.
    cfg_.carousel.zoom_mode = static_cast<ClassicZoomMode>(
        combo(IDC_CAR_ZOOM_MODE));
    cfg_.carousel.zoom_factor   = ed_dbl(IDC_CAR_ZOOMF);
    cfg_.carousel.scroll_zone_depth_px =
        (std::max)(1, ed_int(IDC_CAR_WHEELZONE));
    cfg_.carousel.scroll_animation = static_cast<ScrollAnimationStyle>(
        combo(IDC_TH_SCROLL_STYLE));

    {
        HWND hs = child(IDC_TH_SIZE);
        cfg_.thumb.size = hs
            ? static_cast<int>(SendMessageW(hs, TBM_GETPOS, 0, 0))
            : 220;
    }
    cfg_.thumb.spacing          = ed_int(IDC_TH_SP);
    cfg_.thumb.margin           = ed_int(IDC_TH_MG);
    cfg_.thumb.animate_entry    = cb(IDC_TH_ANIM);
    cfg_.thumb.entry_animation = static_cast<EntryAnimationStyle>(
        combo(IDC_TH_ENTRY_STYLE));
    cfg_.thumb.keep_preloaded_when_hidden = cb(IDC_TH_PRELOAD);
    cfg_.thumb.show_border      = cb(IDC_TH_BORDER);
    cfg_.thumb.border_thickness = ed_int(IDC_TH_BTHICK);
    cfg_.thumb.show_frame       = cb(IDC_TH_FRAME);
    cfg_.thumb.frame_style = static_cast<ThumbnailFrameStyle>(
        combo(IDC_TH_FRAME_STYLE));
    cfg_.thumb.show_name        = cb(IDC_TH_NAME);
    cfg_.thumb.name_position    = (NameLabelPosition)combo(IDC_TH_NAME_POS);
    cfg_.thumb.show_close_btn   = cb(IDC_TH_CLOSE);
    cfg_.thumb.close_btn_position = (CloseBtnPosition)combo(IDC_TH_CLOSE_POS);
    cfg_.thumb.show_ram_counter = cb(IDC_TH_RAM);
    cfg_.thumb.ram_position     = (RamCounterPosition)combo(IDC_TH_RAM_POS);
    {
        const int quality = combo(IDC_TH_QUALITY);
        cfg_.thumb.render_scale_percent =
            quality == 0 ? 100 : quality == 1 ? 75 : 50;
    }

    cfg_.immersive.reflection_enabled = cb(IDC_IMM_REFLECT);
    cfg_.immersive.show_border = cb(IDC_IMM_BORDER);
    cfg_.immersive.floating_labels = cb(IDC_IMM_FLOAT_LABELS);
    cfg_.immersive.overlays_on_settle = cb(IDC_IMM_SETTLE_LAYERS);
    cfg_.immersive.overlays_fade = cb(IDC_IMM_OVERLAY_FADE);
    cfg_.immersive.background_opacity =
        (std::clamp)(ed_dbl(IDC_IMM_BG_OPACITY), 0.0, 1.0);

    cfg_.alttab.enabled         = cb(IDC_ALT_EN);
    cfg_.alttab.hold_alt_advance= cb(IDC_ALT_HOLD);

    cfg_.activation.method        = (ActivationMethod)combo(IDC_ACT_METHOD);
    cfg_.activation.hover_depth_px =
        (std::max)(1, ed_int(IDC_ACT_DEPTH));
    cfg_.activation.hover_delay_ms= ed_int(IDC_ACT_DELAY);
    cfg_.activation.middle_hold_seconds =
        (std::clamp)(ed_dbl(IDC_ACT_HOLD_SECS), 0.25, 2.0);

    // [hotkeys]: los guarda Config::save tal cual en la sección ya existente
    // (auditoría 176, parte controles). Un valor que no encaja con el parser
    // del daemon no se guarda: se avisa y los edits vuelven a los últimos
    // valores válidos.
    {
        std::wstring toggle_auto;
        std::wstring open_settings;
        if (normalize_hotkey(get_text(IDC_HK_TOGGLE_AUTO), toggle_auto) &&
            normalize_hotkey(get_text(IDC_HK_OPEN_SETTINGS), open_settings)) {
            cfg_.hotkeys.toggle_auto = toggle_auto;
            cfg_.hotkeys.open_settings = open_settings;
        } else {
            show_hotkey_error(dlg_);
            set_text(IDC_HK_TOGGLE_AUTO, cfg_.hotkeys.toggle_auto);
            set_text(IDC_HK_OPEN_SETTINGS, cfg_.hotkeys.open_settings);
        }
    }

    normalize_ignored_processes();

    // Venta · Gestos
    {
        VentaNative v;
        v.pin_topmost = cb(IDC_VENTA_PIN_TOPMOST);
        v.wheel_opacity = cb(IDC_VENTA_WHEEL_OPACITY);
        v.brightness_gesture = cb(IDC_VENTA_BRIGHTNESS);
        v.volume_gesture = cb(IDC_VENTA_VOLUME);
        v.side_scroll = cb(IDC_VENTA_SIDE_SCROLL);
        v.side_nav = cb(IDC_VENTA_SIDE_NAV);
        v.allow_injected_wheel = cb(IDC_VENTA_ALLOW_INJECTED);
        save_venta_native(v);
    }

    // Captura y grabación
    {
        CapturaNative c;
        c.mostrar_notificacion = cb(IDC_CAP_NOTIF);
        // Tanda E: los atajos viven en miembros (los fijan "Cambiar..." con
        // el cuadro secuencial de DOS teclas y "Quitar", que restablece el
        // default del módulo). Ya no se parsea texto: los STATIC de las
        // filas son solo etiquetas.
        c.hotkey_modifiers = cap_hotkey_modifiers_;
        c.hotkey_vk = cap_hotkey_vk_;
        c.notificacion_grabacion = cb(IDC_CAP_NOTIF_GRAB);
        c.grab_hotkey_modifiers = cap_grab_hotkey_modifiers_;
        c.grab_hotkey_vk = cap_grab_hotkey_vk_;
        c.mostrar_timer = cb(IDC_CAP_TIMER);
        c.posicion_timer = combo(IDC_CAP_TIMER_POS);
        c.fps = combo(IDC_CAP_FPS) == 1 ? 60 : 30;
        c.calidad = combo(IDC_CAP_CALIDAD);
        c.tamano_maximo_mb = ed_int(IDC_CAP_MAXMB);
        c.audio = cb(IDC_CAP_AUDIO);
        c.carpeta_capturas = get_text(IDC_CAP_CARPETA_CAP);
        c.carpeta_grabaciones = get_text(IDC_CAP_CARPETA_GRAB);
        save_captura_native(c);
    }

    // Recientes
    {
        RecientesNative r;
        r.max_files_display = ed_int(IDC_REC_MAXFILES);
        r.show_location = cb(IDC_REC_SHOW_LOCATION);
        r.run_in_background = cb(IDC_REC_BG);
        r.refresh_interval_seconds = ed_int(IDC_REC_REFRESH);
        r.hold_duration = ed_dbl(IDC_REC_HOLD);
        // Tanda D: el atajo vive en miembros (lo fijan "Cambiar..." con el
        // cuadro secuencial de DOS teclas y "Quitar"); 0/0 escribe
        // hotkey_modifiers=0 y hotkey_virtual_key=0 (sin atajo).
        r.hotkey_modifiers = rec_hotkey_modifiers_;
        r.hotkey_virtual_key = rec_hotkey_vk_;
        save_recientes_native(r);
    }

#if defined(UNIFIED_INTEGRATED)
    venta::reload_settings();
    recientes::reload_config();
#endif
    ipc_send_command(IpcCommand::ApplyVentaSettings);
    ipc_send_command(IpcCommand::ApplyRecientesSettings);
    return true;
}

}
