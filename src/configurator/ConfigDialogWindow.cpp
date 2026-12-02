#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"
#include "common/Theme.h"
#include <algorithm>
#include <commctrl.h>
#include <cstdint>
#include <cwchar>
#include <dwmapi.h>
#include <iterator>
#include <limits>
#include <mutex>
#include <uxtheme.h>
#include <vector>

// Icono propio del ejecutable (IDI_APP_ICON = 101 de
// src/capture/captura_resources.h, embebido por hotkey.rc en Unified.exe y por
// stage_config.rc en el configurador standalone). Se declara aquí, con
// guarda, para no acoplar este target al include dir de src/gestures.
#ifndef IDI_APP_ICON
#define IDI_APP_ICON 101
#endif

namespace {
HANDLE g_stage_config_single_instance_mutex = nullptr;
}

namespace stage {
namespace {

template <typename Handle>
bool release_gdi_object(Handle& object) {
    if (!object) return true;

    if (DeleteObject(object)) {
        object = nullptr;
        return true;
    }
    return false;
}

int scale_for_dpi(
    int value,
    UINT numerator,
    UINT denominator = 96) {
    if (denominator == 0) {
        return 0;
    }
    const std::int64_t product =
        static_cast<std::int64_t>(value) * numerator;
    const std::int64_t half = denominator / 2;
    const std::int64_t rounded =
        product >= 0 ? product + half : product - half;
    const std::int64_t result =
        rounded / static_cast<std::int64_t>(denominator);
    return static_cast<int>((std::clamp)(
        result,
        static_cast<std::int64_t>(
            (std::numeric_limits<int>::min)()),
        static_cast<std::int64_t>(
            (std::numeric_limits<int>::max)())));
}

int nonnegative_extent(int first, int last) {
    const std::int64_t extent =
        static_cast<std::int64_t>(last) - first;
    return static_cast<int>((std::clamp)(
        extent,
        std::int64_t{0},
        static_cast<std::int64_t>(
            (std::numeric_limits<int>::max)())));
}

}

ConfigDialog::~ConfigDialog() {
    if (g_stage_config_single_instance_mutex) {
        ReleaseMutex(g_stage_config_single_instance_mutex);
        CloseHandle(g_stage_config_single_instance_mutex);
        g_stage_config_single_instance_mutex = nullptr;
    }
    if (dlg_ && IsWindow(dlg_)) {
        HWND window = dlg_;
        if (!DestroyWindow(window)) {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            dlg_ = nullptr;
        }
    } else {
        dlg_ = nullptr;
    }
    release_gdi_object(bg_brush_);
    release_gdi_object(sidebar_brush_);
    release_gdi_object(ui_font_);
    release_gdi_object(title_font_);
    release_gdi_object(wordmark_font_);
    release_gdi_object(section_font_);
    release_gdi_object(meta_font_);
    config_dialog_release_page_brush();
}

// WS_EX_TOPMOST keeps the configurator above the immersive overlay when it
// is opened from the tray while the overlay is on screen; both windows are
// topmost and the settings dialog must stay reachable.
// WS_EX_CONTROLPARENT: sin este ex-style IsDialogMessageW no entra en los
// contenedores anidados (host de diapositivas y páginas) y TAB/Shift+TAB no
// recorrían los controles de la página (P1). No afecta a las métricas del
// marco.
constexpr DWORD kConfigWindowExStyle =
    WS_EX_DLGMODALFRAME | WS_EX_TOPMOST | WS_EX_CONTROLPARENT;
constexpr DWORD kConfigWindowStyle =
    WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
    WS_CLIPCHILDREN;
constexpr int kConfigClientWidth = 1120;
constexpr int kConfigClientHeight = 800;

static RECT primary_work_area() {
    RECT work{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) ||
        work.right <= work.left || work.bottom <= work.top) {
        const int width = (std::max)(1, GetSystemMetrics(SM_CXSCREEN));
        const int height = (std::max)(1, GetSystemMetrics(SM_CYSCREEN));
        work = {0, 0, width, height};
    }
    return work;
}

RECT config_dialog_work_area_for_rect(const RECT* hint) {
    if (hint) {
        const HMONITOR monitor =
            MonitorFromRect(hint, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{ sizeof(info) };
        if (monitor && GetMonitorInfoW(monitor, &info) &&
            info.rcWork.right > info.rcWork.left &&
            info.rcWork.bottom > info.rcWork.top) {
            return info.rcWork;
        }
    }
    return primary_work_area();
}

SIZE config_dialog_window_size(UINT layout_dpi, UINT window_dpi) {
    if (!layout_dpi) layout_dpi = 96;
    if (!window_dpi) window_dpi = 96;
    RECT rect{
        0,
        0,
        scale_for_dpi(kConfigClientWidth, layout_dpi),
        scale_for_dpi(kConfigClientHeight, layout_dpi)
    };
    if (!AdjustWindowRectExForDpi(
            &rect,
            kConfigWindowStyle,
            FALSE,
            kConfigWindowExStyle,
            window_dpi)) {
        return {
            scale_for_dpi(900, layout_dpi),
            scale_for_dpi(600, layout_dpi)
        };
    }
    return {
        nonnegative_extent(rect.left, rect.right),
        nonnegative_extent(rect.top, rect.bottom)
    };
}

UINT config_dialog_fitting_layout_dpi(
    UINT window_dpi, const RECT& work) {
    if (!window_dpi) window_dpi = 96;

    RECT frame{};
    if (!AdjustWindowRectExForDpi(
            &frame,
            kConfigWindowStyle,
            FALSE,
            kConfigWindowExStyle,
            window_dpi)) {
        return (std::max)(48U, window_dpi);
    }

    const int margin = (std::max)(
        0, scale_for_dpi(24, window_dpi));
    const std::int64_t available_w = (std::max)(
        std::int64_t{1},
        static_cast<std::int64_t>(work.right) -
            work.left - margin);
    const std::int64_t available_h = (std::max)(
        std::int64_t{1},
        static_cast<std::int64_t>(work.bottom) -
            work.top - margin);
    const std::int64_t frame_w =
        static_cast<std::int64_t>(frame.right) - frame.left;
    const std::int64_t frame_h =
        static_cast<std::int64_t>(frame.bottom) - frame.top;
    const int client_w = static_cast<int>((std::clamp)(
        available_w - frame_w,
        std::int64_t{1},
        static_cast<std::int64_t>(
            (std::numeric_limits<int>::max)())));
    const int client_h = static_cast<int>((std::clamp)(
        available_h - frame_h,
        std::int64_t{1},
        static_cast<std::int64_t>(
            (std::numeric_limits<int>::max)())));
    const int fit_w =
        scale_for_dpi(client_w, 96, kConfigClientWidth);
    const int fit_h =
        scale_for_dpi(client_h, 96, kConfigClientHeight);
    const std::int64_t fitted = (std::min)(
        static_cast<std::int64_t>(window_dpi),
        static_cast<std::int64_t>((std::min)(fit_w, fit_h)));
    return static_cast<UINT>((std::clamp)(
        fitted,
        std::int64_t{48},
        static_cast<std::int64_t>(
            (std::numeric_limits<UINT>::max)())));
}

void ConfigDialog::detect_ui_palette() {
    // ¿Tema claro u oscuro del sistema?  Solo aplica al estilo Win11;
    // el estilo Game es siempre oscuro (estética HUD de neón).
    HKEY hKey = nullptr;
    DWORD light = 1;
    const LSTATUS open_status = RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &hKey);
    if (open_status == ERROR_SUCCESS) {
        DWORD value = 1;
        DWORD type = 0;
        DWORD size = sizeof(value);
        const LSTATUS query_status = RegQueryValueExW(
            hKey,
            L"AppsUseLightTheme",
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(&value),
            &size);
        if (query_status == ERROR_SUCCESS &&
            type == REG_DWORD && size == sizeof(value)) {
            light = value;
        }
        RegCloseKey(hKey);
    }

    COLORREF next_bg = 0;
    COLORREF next_sidebar = 0;
    COLORREF next_card = 0;
    COLORREF next_border = 0;
    COLORREF next_muted = 0;
    COLORREF next_accent = 0;
    COLORREF next_text = 0;
    if (ui_style_ == UiStyle::Game) {
        // Estilo Vice (GTA VI): noche violeta con neones de atardecer.
        // Todos los tonos viven una sola vez en Theme.h (paleta Vice) para
        // que configurador y daemon compartan la misma identidad.
        dark_mode_   = true;
        next_bg      = theme::kViceBackground;
        next_sidebar = theme::kViceSidebar;
        next_card    = theme::kViceCard;
        next_border  = theme::kViceBorder;
        next_muted   = theme::kViceMuted;
        next_accent  = theme::kViceMagenta;
        next_text    = theme::kViceText;
    } else if (light == 0) {
        // Estilo Windows 11, tema oscuro del sistema: colores de la app
        // Configuración de Windows 11.
        dark_mode_   = true;
        next_bg      = RGB(0x20, 0x20, 0x20);
        next_sidebar = RGB(0x20, 0x20, 0x20);
        next_card    = RGB(0x2B, 0x2B, 0x2B);
        next_border  = RGB(0x3A, 0x3A, 0x3A);
        next_muted   = RGB(0x9B, 0x9B, 0x9B);
        next_accent  = RGB(0x4C, 0xC2, 0xFF);
        next_text    = RGB(0xFF, 0xFF, 0xFF);
    } else {
        // Estilo Windows 11, tema claro del sistema.
        dark_mode_   = false;
        next_bg      = RGB(0xF3, 0xF3, 0xF3);
        next_sidebar = RGB(0xF3, 0xF3, 0xF3);
        next_card    = RGB(0xFF, 0xFF, 0xFF);
        next_border  = RGB(0xE0, 0xE0, 0xE0);
        next_muted   = RGB(0x5E, 0x5E, 0x5E);
        next_accent  = RGB(0x00, 0x67, 0xC0);
        next_text    = RGB(0x1B, 0x1B, 0x1B);
    }

    // Los brushes nuevos se crean ANTES de tocar el estado y se intercambian
    // en bloque: si DeleteObject fallase no quedaria media paleta (brush con
    // color viejo junto a card/border/accent nuevos). Los brushes viejos se
    // liberan al final, fuera del camino de los colores vigentes.
    HBRUSH next_bg_brush = CreateSolidBrush(next_bg);
    HBRUSH next_sidebar_brush = CreateSolidBrush(next_sidebar);
    if (!next_bg_brush || !next_sidebar_brush) {
        release_gdi_object(next_bg_brush);
        release_gdi_object(next_sidebar_brush);
        return;
    }
    HBRUSH old_bg = bg_brush_;
    HBRUSH old_sidebar = sidebar_brush_;
    bg_brush_ = next_bg_brush;
    sidebar_brush_ = next_sidebar_brush;
    release_gdi_object(old_bg);
    release_gdi_object(old_sidebar);
    bg_color_ = next_bg;
    sidebar_color_ = next_sidebar;
    card_color_ = next_card;
    border_color_ = next_border;
    muted_color_ = next_muted;
    accent_color_ = next_accent;
    text_color_ = next_text;
    // El estilo se publica ANTES de la paleta: los colores derivados
    // (separadores, fondos de edit) dependen del estilo vigente.
    config_dialog_set_ui_style(ui_style_);
    config_dialog_set_page_palette(
        bg_color_, card_color_, border_color_, text_color_,
        muted_color_, accent_color_, dark_mode_, dpi_);
}

// Re-aplica el tema nativo a los controles que no son owner-draw: EDIT y
// COMBOBOX fijaban DarkMode_CFD/Explorer solo al crearse y los ListView
// conservaban sus colores claros, de modo que al cambiar de estilo en
// caliente (Win11 <-> Vice) quedaban controles del tema anterior (P1).
void ConfigDialog::apply_control_theme() {
    if (!dlg_ || !IsWindow(dlg_)) return;
    struct ThemeContext {
        const wchar_t* cfd;
        const wchar_t* explorer;
        COLORREF card;
        COLORREF text;
    } context{
        dark_mode_ ? L"DarkMode_CFD" : L"Explorer",
        dark_mode_ ? L"DarkMode_Explorer" : L"Explorer",
        card_color_,
        text_color_};
    EnumChildWindows(
        dlg_,
        [](HWND window, LPARAM data) -> BOOL {
            const auto* ctx =
                reinterpret_cast<const ThemeContext*>(data);
            if (!ctx || !window) return TRUE;
            wchar_t class_name[32] = {};
            if (GetClassNameW(
                    window, class_name,
                    static_cast<int>(std::size(class_name))) <= 0) {
                return TRUE;
            }
            // GetClassName devuelve el nombre registrado con su caja original
            // ("Edit", "ComboBox", "SysListView32"): la comparación debe ser
            // insensible a mayúsculas o ningún control nativo se re-tematiza.
            if (_wcsicmp(class_name, L"EDIT") == 0 ||
                _wcsicmp(class_name, L"COMBOBOX") == 0) {
                SetWindowTheme(window, ctx->cfd, nullptr);
            } else if (_wcsicmp(class_name, WC_LISTVIEWW) == 0) {
                SetWindowTheme(window, ctx->explorer, nullptr);
                ListView_SetBkColor(window, ctx->card);
                ListView_SetTextBkColor(window, ctx->card);
                ListView_SetTextColor(window, ctx->text);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
}

// Cambia el estilo visual en caliente: recalcula paleta, fuentes y el marco
// DWM de la ventana; el valor se persiste al Aplicar/Guardar como el resto
// de las opciones.
void ConfigDialog::set_ui_style(UiStyle style) {
    if (style == ui_style_) return;
    ui_style_ = style;
    detect_ui_palette();
    create_fonts();
    apply_control_theme();
    apply_window_chrome();
    if (dlg_ && IsWindow(dlg_)) {
        InvalidateRect(dlg_, nullptr, TRUE);
        EnumChildWindows(
            dlg_,
            [](HWND window, LPARAM) -> BOOL {
                InvalidateRect(window, nullptr, TRUE);
                return TRUE;
            },
            0);
    }
}

// Marco DWM coherente con el estilo: color de barra de título igual a la
// barra lateral, esquinas redondeadas en Win11 y rectas en el estilo Game.
// Los atributos se ignoran sin error en Windows 10.
void ConfigDialog::apply_window_chrome() {
    if (!dlg_ || !IsWindow(dlg_)) return;
    SetWindowTheme(
        dlg_,
        dark_mode_ ? L"DarkMode_Explorer" : L"Explorer",
        nullptr);
    const BOOL immersive_dark = dark_mode_ ? TRUE : FALSE;
    constexpr DWORD kImmersiveDarkMode = 20;
    DwmSetWindowAttribute(
        dlg_,
        kImmersiveDarkMode,
        &immersive_dark,
        sizeof(immersive_dark));
    constexpr DWORD kDwmCaptionColor = 35;
    constexpr DWORD kDwmCornerPreference = 33;
    const COLORREF caption_color = sidebar_color_;
    DwmSetWindowAttribute(
        dlg_,
        kDwmCaptionColor,
        &caption_color,
        sizeof(caption_color));
    const DWORD corner_preference =
        ui_style_ == UiStyle::Game ? 1 /* DWMWCP_DONOTROUND */ : 2;
    DwmSetWindowAttribute(
        dlg_,
        kDwmCornerPreference,
        &corner_preference,
        sizeof(corner_preference));
}

bool ConfigDialog::create_fonts() {
    auto font = [&](int points, int weight, const wchar_t* face) {
        const int pixel_height = (std::max)(
            1, scale_for_dpi(points, dpi_, 72));
        return CreateFontW(
            -pixel_height,
            0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
    };
    // Estilo Vice: Bahnschrift (la DIN de Windows 10/11) da el aire de
    // cartel condensado del arte GTA VI; Win11 conserva Segoe UI Variable.
    // Si la familia no existiera, GDI sustituye una razonable sin fallo.
    const bool vice = ui_style_ == UiStyle::Game;
    const wchar_t* body_face =
        vice ? L"Bahnschrift" : L"Segoe UI Variable Text";
    const wchar_t* title_face =
        vice ? L"Bahnschrift SemiBold Condensed"
             : L"Segoe UI Variable Display";
    HFONT new_ui = font(10, vice ? FW_SEMIBOLD : FW_NORMAL, body_face);
    HFONT new_title = font(22, FW_SEMIBOLD, title_face);
    HFONT new_wordmark = font(22, FW_SEMIBOLD, title_face);
    HFONT new_section = font(9, FW_SEMIBOLD, body_face);
    HFONT new_meta = font(9, FW_NORMAL, body_face);
    if (!new_ui || !new_title || !new_wordmark ||
        !new_section || !new_meta) {
        release_gdi_object(new_ui);
        release_gdi_object(new_title);
        release_gdi_object(new_wordmark);
        release_gdi_object(new_section);
        release_gdi_object(new_meta);
        return false;
    }

    // El wordmark lateral ahora dice "CONFIGURACION" (13 mayúsculas): con
    // la fuente del título de 22 pt la familia Segoe UI Variable Display
    // mide ~244 px y desborda los 168 px del cartel lateral (Bahnschrift
    // SemiBold Condensed mide ~149 px y cabe). Se mide con la fuente recién
    // creada y, si excede el ancho disponible, se recrea con la MISMA cara
    // y peso a tamaños menores hasta que las 13 mayúsculas quepan completas
    // (bucle acotado con medición real de cada candidato: el ancho escala
    // linealmente con la altura em); en Vice el bloque no se ejecuta y el
    // wordmark queda idéntico al título.
    {
        const int available =
            scale_for_dpi(kSidebarW - 24 - 8, dpi_ ? dpi_ : 96);
        HDC measure_dc = GetDC(nullptr);
        if (measure_dc) {
            const HGDIOBJ previous =
                SelectObject(measure_dc, new_wordmark);
            SIZE extent{};
            if (previous && previous != HGDI_ERROR &&
                GetTextExtentPoint32W(
                    measure_dc,
                    kSidebarWordmark,
                    kSidebarWordmarkLength,
                    &extent) &&
                extent.cx > available && extent.cx > 0) {
                int points = 22;
                for (int attempt = 0; attempt < 6; ++attempt) {
                    // extent.cx es LONG (long): sin el cast el resultado de
                    // points * available / extent.cx es long y std::max(int,
                    // long) no compila (C2672). La aritmética NO cambia: la
                    // división sigue evaluándose en long como antes y el
                    // cast solo convierte el resultado final (aquí siempre
                    // en [8, 22], no hay pérdida).
                    points = (std::max)(
                        8,
                        static_cast<int>(points * available / extent.cx));
                    HFONT fitted = font(points, FW_SEMIBOLD, title_face);
                    if (!fitted) break;
                    SelectObject(measure_dc, fitted);
                    SIZE fitted_extent{};
                    const bool measured = GetTextExtentPoint32W(
                        measure_dc,
                        kSidebarWordmark,
                        kSidebarWordmarkLength,
                        &fitted_extent);
                    DeleteObject(new_wordmark);
                    new_wordmark = fitted;
                    if (!measured || fitted_extent.cx <= available) break;
                    extent = fitted_extent;
                }
            }
            if (previous && previous != HGDI_ERROR) {
                SelectObject(measure_dc, previous);
            }
            ReleaseDC(nullptr, measure_dc);
        }
    }

    HFONT old_ui = ui_font_;
    HFONT old_title = title_font_;
    HFONT old_wordmark = wordmark_font_;
    HFONT old_section = section_font_;
    HFONT old_meta = meta_font_;

    if (dlg_ && IsWindow(dlg_)) {
        struct ChildCollection {
            std::vector<HWND> children;
            bool callback_failed = false;
        } collection;
        EnumChildWindows(
            dlg_,
            [](HWND child, LPARAM data) -> BOOL {
                auto* context =
                    reinterpret_cast<ChildCollection*>(data);
                if (!context) return FALSE;
                try {
                    context->children.push_back(child);
                    return TRUE;
                } catch (...) {
                    context->callback_failed = true;
                    return FALSE;
                }
            },
            reinterpret_cast<LPARAM>(&collection));
        if (collection.callback_failed) {
            release_gdi_object(new_ui);
            release_gdi_object(new_title);
            release_gdi_object(new_wordmark);
            release_gdi_object(new_section);
            release_gdi_object(new_meta);
            return false;
        }

        struct FontPack {
            HFONT body;
            HFONT title;
            HFONT section;
            HFONT meta;
        } fonts{ new_ui, new_title, new_section, new_meta };
        SendMessageW(
            dlg_,
            WM_SETFONT,
            reinterpret_cast<WPARAM>(new_ui),
            TRUE);
        for (HWND child : collection.children) {
            if (!IsWindow(child)) continue;
            HFONT selected = fonts.body;
            const int id = GetDlgCtrlID(child);
            const LONG_PTR role =
                GetWindowLongPtrW(child, GWLP_USERDATA);
            if (id == IDC_PAGE_TITLE || role == kTextBrand)
                selected = fonts.title;
            else if (role == kTextSection || role == kTextAccent)
                selected = fonts.section;
            else if (role == kTextMuted)
                selected = fonts.meta;
            SendMessageW(
                child,
                WM_SETFONT,
                reinterpret_cast<WPARAM>(selected),
                TRUE);
        }
    }

    ui_font_ = new_ui;
    title_font_ = new_title;
    wordmark_font_ = new_wordmark;
    section_font_ = new_section;
    meta_font_ = new_meta;
    // La fuente de la página solo se publica al final de la ruta de éxito:
    // publicarla antes de enumerar los hijos dejaba en las statics un handle
    // ya liberado, seleccionable por draw_card_chrome en el siguiente
    // WM_PAINT si EnumChildWindows fallaba (auditoría 166).
    config_dialog_set_page_fonts(new_section);
    release_gdi_object(old_ui);
    release_gdi_object(old_title);
    release_gdi_object(old_wordmark);
    release_gdi_object(old_section);
    release_gdi_object(old_meta);
    return true;
}

void config_dialog_rescale_child_tree(
    HWND parent, UINT old_dpi, UINT new_dpi) {
    if (!parent || !IsWindow(parent) ||
        !old_dpi || !new_dpi || old_dpi == new_dpi) {
        return;
    }

    struct ChildPlacement {
        HWND hwnd;
        RECT rect;
        bool recurse;
        bool moved;
    };
    std::vector<ChildPlacement> placements;
    for (HWND child = GetWindow(parent, GW_CHILD);
         child;
         child = GetWindow(child, GW_HWNDNEXT)) {
        RECT rect{};
        if (!GetWindowRect(child, &rect)) {
            continue;
        }
        SetLastError(ERROR_SUCCESS);
        const int mapped = MapWindowPoints(
            HWND_DESKTOP,
            parent,
            reinterpret_cast<POINT*>(&rect),
            2);
        if (mapped == 0 && GetLastError() != ERROR_SUCCESS) {
            continue;
        }
        wchar_t class_name[64] = {};
        const int class_length = GetClassNameW(
            child, class_name, static_cast<int>(std::size(class_name)));
        placements.push_back({
            child,
            rect,
            class_length > 0 &&
                wcscmp(class_name, L"StageConfigPage") == 0,
            false
        });
    }

    if (placements.empty()) return;

    HDWP batch = nullptr;
    if (placements.size() <=
        static_cast<std::size_t>(
            (std::numeric_limits<int>::max)())) {
        batch = BeginDeferWindowPos(
            static_cast<int>(placements.size()));
    }
    if (batch) {
        for (const ChildPlacement& placement : placements) {
            const RECT& rect = placement.rect;
            batch = DeferWindowPos(
                batch,
                placement.hwnd,
                nullptr,
                scale_for_dpi(rect.left, new_dpi, old_dpi),
                scale_for_dpi(rect.top, new_dpi, old_dpi),
                scale_for_dpi(
                    nonnegative_extent(rect.left, rect.right),
                    new_dpi,
                    old_dpi),
                scale_for_dpi(
                    nonnegative_extent(rect.top, rect.bottom),
                    new_dpi,
                    old_dpi),
                // SWP_NOCOPYBITS: al volver a un monitor de DPI menor el
                // blit del contenido viejo dejaba pixeles obsoletos.
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
            if (!batch) {
                break;
            }
        }
    }
    bool positioned = false;
    if (batch) {
        positioned = EndDeferWindowPos(batch) != FALSE;
    }
    if (positioned) {
        for (ChildPlacement& placement : placements) {
            placement.moved = true;
        }
    }
    if (!positioned) {
        for (ChildPlacement& placement : placements) {
            const RECT& rect = placement.rect;
            placement.moved = SetWindowPos(
                placement.hwnd,
                nullptr,
                scale_for_dpi(rect.left, new_dpi, old_dpi),
                scale_for_dpi(rect.top, new_dpi, old_dpi),
                scale_for_dpi(
                    nonnegative_extent(rect.left, rect.right),
                    new_dpi,
                    old_dpi),
                scale_for_dpi(
                    nonnegative_extent(rect.top, rect.bottom),
                    new_dpi,
                    old_dpi),
                // SWP_NOCOPYBITS: al volver a un monitor de DPI menor el
                // blit del contenido viejo dejaba pixeles obsoletos.
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS) != FALSE;
        }
    }

    for (const ChildPlacement& placement : placements) {
        if (!placement.moved) continue;
        // Invalidar cada hijo movido (y su arbol via la recursion de las
        // paginas): sin esto el reescalado podia dejar peticiones de pintura
        // parciales y pixeles viejos en los controles reubicados.
        InvalidateRect(placement.hwnd, nullptr, TRUE);
        if (placement.recurse) {
            config_dialog_rescale_child_tree(
                placement.hwnd, old_dpi, new_dpi);
        }
    }
}

namespace {
struct FindCtx {
    int id;
    HWND result;
    bool callback_failed;
};
BOOL CALLBACK find_cb(HWND h, LPARAM lp) try {
    FindCtx* ctx = reinterpret_cast<FindCtx*>(lp);
    if (!ctx) return FALSE;
    if (GetDlgCtrlID(h) == ctx->id) {
        ctx->result = h;
        return FALSE;
    }
    return TRUE;
} catch (...) {
    FindCtx* ctx = reinterpret_cast<FindCtx*>(lp);
    if (ctx) ctx->callback_failed = true;
    return FALSE;
}
}

HWND ConfigDialog::find_child_recursive(HWND parent, int id) {
    if (!parent || !IsWindow(parent)) return nullptr;
    FindCtx ctx{ id, nullptr, false };
    EnumChildWindows(
        parent,
        find_cb,
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.result;
}

bool ConfigDialog::show() {
    // Guard de instancia única (D2): mutex de proceso + ventana existente.
    SetLastError(ERROR_SUCCESS);
    HANDLE single_instance_mutex = CreateMutexW(
        nullptr, TRUE, L"Local\\StageConfigSingleInstance");
    const DWORD mutex_error =
        single_instance_mutex ? GetLastError() : ERROR_INVALID_HANDLE;
    if (!single_instance_mutex) {
        return false;
    }
    if (mutex_error == ERROR_ALREADY_EXISTS) {
        CloseHandle(single_instance_mutex);
        HWND existing = nullptr;
        for (int attempt = 0; attempt < 20 && !existing; ++attempt) {
            existing = FindWindowW(L"StageConfigDlg", nullptr);
            if (!existing) Sleep(50);
        }
        if (existing) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        return false;
    }

    g_stage_config_single_instance_mutex = single_instance_mutex;
    struct SingleInstanceMutexReleaser {
        ~SingleInstanceMutexReleaser() {
            if (g_stage_config_single_instance_mutex) {
                ReleaseMutex(g_stage_config_single_instance_mutex);
                CloseHandle(g_stage_config_single_instance_mutex);
                g_stage_config_single_instance_mutex = nullptr;
            }
        }
    } single_instance_mutex_releaser;

    if (dlg_) {
        if (IsWindow(dlg_)) {
            return false;
        }
        dlg_ = nullptr;
    }

    static bool reg = false;
    static std::mutex registration_mutex;
    std::unique_lock<std::mutex> registration_lock(
        registration_mutex);
    if (!reg) {
        // WNDCLASSEXW (no WNDCLASSW): hIconSm da la variante pequeña del
        // icono propio en barra de título y Alt+Tab.
        WNDCLASSEXW wc{};
        wc.cbSize         = sizeof(wc);
        wc.lpfnWndProc   = &ConfigDialog::dlg_proc;
        wc.hInstance      = inst_;
        wc.hCursor        = LoadCursor(nullptr, IDC_ARROW);
        // Icono propio (LoadIcon devuelve un recurso compartido: no se
        // destruye); fallback al genérico si el recurso no existiera.
        wc.hIcon          = LoadIconW(
            inst_, MAKEINTRESOURCEW(IDI_APP_ICON));
        if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wc.hIconSm        = wc.hIcon;
        wc.hbrBackground  = nullptr;
        wc.lpszClassName  = L"StageConfigDlg";
        if (!wc.hCursor) {
            return false;
        }
        SetLastError(ERROR_SUCCESS);
        if (!RegisterClassExW(&wc)) {
            const DWORD registration_error = GetLastError();
            if (registration_error != ERROR_CLASS_ALREADY_EXISTS) {
                return false;
            }
            WNDCLASSEXW existing{};
            existing.cbSize = sizeof(existing);
            if (!GetClassInfoExW(
                    inst_,
                    wc.lpszClassName,
                    &existing) ||
                existing.lpfnWndProc != wc.lpfnWndProc ||
                existing.hInstance != wc.hInstance) {
                return false;
            }
        }
        reg = true;
    }
    registration_lock.unlock();

    UINT window_dpi = GetDpiForSystem();
    if (!window_dpi) window_dpi = 96;
    const RECT work = primary_work_area();
    dpi_ = config_dialog_fitting_layout_dpi(window_dpi, work);
    detect_ui_palette();
    if (!bg_brush_) {
        bg_brush_ = CreateSolidBrush(bg_color_);
    }
    if (!sidebar_brush_) {
        sidebar_brush_ = CreateSolidBrush(sidebar_color_);
    }
    if (!bg_brush_ || !sidebar_brush_ || !create_fonts()) {
        return false;
    }

    const SIZE window_size =
        config_dialog_window_size(dpi_, window_dpi);
    const int window_w = window_size.cx;
    const int window_h = window_size.cy;
    if (window_w <= 0 || window_h <= 0) {
        return false;
    }
    const std::int64_t work_left = work.left;
    const std::int64_t work_top = work.top;
    const std::int64_t work_right = work.right;
    const std::int64_t work_bottom = work.bottom;
    const std::int64_t work_width =
        (std::max)(std::int64_t{1}, work_right - work_left);
    const std::int64_t work_height =
        (std::max)(std::int64_t{1}, work_bottom - work_top);
    const std::int64_t max_x =
        (std::max)(work_left, work_right - window_w);
    const std::int64_t max_y =
        (std::max)(work_top, work_bottom - window_h);
    const int window_x = static_cast<int>((std::clamp)(
        work_left + (work_width - window_w) / 2,
        work_left,
        max_x));
    const int window_y = static_cast<int>((std::clamp)(
        work_top + (work_height - window_h) / 2,
        work_top,
        max_y));
    dlg_ = CreateWindowExW(kConfigWindowExStyle,
        L"StageConfigDlg", L"Configuración",
        kConfigWindowStyle,
        window_x, window_y, window_w, window_h,
        nullptr, nullptr, inst_, this);
    if (!dlg_) {
        release_gdi_object(bg_brush_);
        release_gdi_object(sidebar_brush_);
        return false;
    }

    SetWindowTheme(
        dlg_,
        dark_mode_ ? L"DarkMode_Explorer" : L"Explorer",
        nullptr);
    apply_window_chrome();

    ShowWindow(dlg_, SW_SHOW);
    UpdateWindow(dlg_);

    bool message_loop_ok = true;
    MSG m{};
    for (;;) {
        const int result = GetMessageW(&m, nullptr, 0, 0);
        if (result == -1) {
            message_loop_ok = false;
            break;
        }
        if (result == 0) break;

        if (dlg_ && IsWindow(dlg_) &&
            IsDialogMessageW(dlg_, &m)) {


            if (!dlg_ || !IsWindow(dlg_)) break;
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
        if (!dlg_ || !IsWindow(dlg_)) break;
    }
    if (dlg_ && IsWindow(dlg_)) {
        HWND window = dlg_;
        if (!DestroyWindow(window)) {
            message_loop_ok = false;
        } else {
            dlg_ = nullptr;
        }
    } else {
        dlg_ = nullptr;
    }
    return message_loop_ok;
}

INT_PTR CALLBACK ConfigDialog::dlg_proc(
    HWND h,
    UINT msg,
    WPARAM wp,
    LPARAM lp) try {
    ConfigDialog* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        if (!cs || !cs->lpCreateParams) return FALSE;
        self = reinterpret_cast<ConfigDialog*>(cs->lpCreateParams);
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR previous = SetWindowLongPtrW(
            h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (previous == 0 && GetLastError() != ERROR_SUCCESS) {
            return FALSE;
        }
        if (previous != 0) {
            SetWindowLongPtrW(h, GWLP_USERDATA, previous);
            return FALSE;
        }
        self->dlg_ = h;
        const LRESULT accepted = DefWindowProcW(h, msg, wp, lp);
        if (!accepted) {
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            self->dlg_ = nullptr;
        }
        return accepted;
    }
    self = reinterpret_cast<ConfigDialog*>(
        GetWindowLongPtrW(h, GWLP_USERDATA));

    if (self && msg == WM_NCDESTROY) {
        const LRESULT result = DefWindowProcW(h, msg, wp, lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        self->dlg_ = nullptr;
        return result;
    }
    if (self) return (INT_PTR)self->handle(msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
} catch (...) {
    if (msg == WM_NCCREATE || msg == WM_NCDESTROY) {
        auto* attached = reinterpret_cast<ConfigDialog*>(
            GetWindowLongPtrW(h, GWLP_USERDATA));
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        if (attached) attached->dlg_ = nullptr;
    }
    return msg == WM_NCCREATE ? FALSE : 0;
}


}
