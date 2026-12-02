#include "common/Config.h"
#include "common/Win32Util.h"
#include <windows.h>
#include <shlobj.h>
#include <string>
#include <algorithm>
#include <cmath>
#include <cerrno>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <utility>

namespace stage {
namespace {

// Fallback location when %APPDATA% is unavailable: next to the running
// executable instead of the current working directory, so the daemon and
// the configurator (often launched from different working directories)
// keep reading and writing the very same INI.
std::wstring fallback_config_path() {
    const std::wstring directory = current_exe_dir();
    return directory.empty()
        ? std::wstring(L"stage_config.ini")
        : directory + L"\\stage_config.ini";
}

std::wstring default_config_path() {
    PWSTR roaming = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)) && roaming) {
        std::wstring dir = std::wstring(roaming) + L"\\Stage";
        bool directory_ready = CreateDirectoryW(dir.c_str(), nullptr) != FALSE;
        DWORD directory_error = directory_ready ? ERROR_SUCCESS : GetLastError();
        if (!directory_ready && directory_error == ERROR_ALREADY_EXISTS) {
            const DWORD attributes = GetFileAttributesW(dir.c_str());
            directory_ready =
                attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }
        if (directory_ready) {
            path = dir + L"\\config.ini";
        } else {
            path = fallback_config_path();
        }
        CoTaskMemFree(roaming);
    } else {
        if (roaming) CoTaskMemFree(roaming);
        path = fallback_config_path();
    }
    return path;
}

const wchar_t* to_wstr(ScreenEdge e) {
    switch (e) {
    case ScreenEdge::Left: return L"left";
    case ScreenEdge::Right: return L"right";
    case ScreenEdge::Top: return L"top";
    case ScreenEdge::Bottom: return L"bottom";
    }
    return L"left";
}

ScreenEdge from_wstr_screenedge(const std::wstring& s) {
    if (_wcsicmp(s.c_str(), L"right") == 0) return ScreenEdge::Right;
    if (_wcsicmp(s.c_str(), L"top") == 0) return ScreenEdge::Top;
    if (_wcsicmp(s.c_str(), L"bottom") == 0) return ScreenEdge::Bottom;
    return ScreenEdge::Left;
}

std::wstring lower_case(std::wstring s) {
    if (!s.empty()) {
        CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    }
    return s;
}

bool wi(const wchar_t* file, const wchar_t* sec, const wchar_t* key, int val) {
    std::wstring s = std::to_wstring(val);
    return WritePrivateProfileStringW(sec, key, s.c_str(), file) != FALSE;
}
bool wd(const wchar_t* file, const wchar_t* sec, const wchar_t* key, double val) {
    if (!std::isfinite(val)) {
        SetLastError(ERROR_INVALID_DATA);
        return false;
    }
    wchar_t buf[64] = {};
    const int written = swprintf(buf, std::size(buf), L"%.4f", val);
    if (written < 0 || static_cast<size_t>(written) >= std::size(buf)) {
        SetLastError(ERROR_INVALID_DATA);
        return false;
    }
    return WritePrivateProfileStringW(sec, key, buf, file) != FALSE;
}
bool wb(const wchar_t* file, const wchar_t* sec, const wchar_t* key, bool val) {
    return WritePrivateProfileStringW(sec, key, val ? L"1" : L"0", file) != FALSE;
}
bool ws(const wchar_t* file, const wchar_t* sec, const wchar_t* key, const std::wstring& val) {
    return WritePrivateProfileStringW(sec, key, val.c_str(), file) != FALSE;
}
bool delete_profile_key(const wchar_t* file, const wchar_t* sec,
                        const wchar_t* key) {
    return WritePrivateProfileStringW(sec, key, nullptr, file) != FALSE;
}
bool delete_profile_section(const wchar_t* file, const wchar_t* sec) {
    return WritePrivateProfileStringW(sec, nullptr, nullptr, file) != FALSE;
}
bool whex(const wchar_t* file, const wchar_t* sec, const wchar_t* key, uint32_t val) {
    wchar_t buf[32];
    swprintf(buf, 32, L"0x%08X", val);
    return WritePrivateProfileStringW(sec, key, buf, file) != FALSE;
}
int parse_int(const wchar_t* text, int def) {
    wchar_t* end = nullptr;
    errno = 0;
    const long value = wcstol(text, &end, 10);
    if (end == text || *end != L'\0' || errno == ERANGE ||
        value < INT_MIN || value > INT_MAX) {
        return def;
    }
    return static_cast<int>(value);
}
int ri(const wchar_t* file, const wchar_t* sec, const wchar_t* key, int def) {
    const std::wstring fallback = std::to_wstring(def);
    wchar_t out[64] = {};
    GetPrivateProfileStringW(sec, key, fallback.c_str(), out,
                             static_cast<DWORD>(std::size(out)), file);
    return parse_int(out, def);
}
double rd(const wchar_t* file, const wchar_t* sec, const wchar_t* key, double def) {
    wchar_t buf[64];
    swprintf(buf, 64, L"%.4f", def);
    wchar_t out[64];
    GetPrivateProfileStringW(sec, key, buf, out, 64, file);
    wchar_t* end = nullptr;
    errno = 0;
    const double value = wcstod(out, &end);
    if (end == out || *end != L'\0' || errno == ERANGE ||
        !std::isfinite(value)) {
        return def;
    }
    return value;
}
bool rb(const wchar_t* file, const wchar_t* sec, const wchar_t* key, bool def) {
    return ri(file, sec, key, def ? 1 : 0) != 0;
}
std::wstring rs(const wchar_t* file, const wchar_t* sec, const wchar_t* key, const wchar_t* def) {


    constexpr size_t kMaximumProfileValueChars = 32768;
    std::vector<wchar_t> out(512, L'\0');
    for (;;) {
        const DWORD copied = GetPrivateProfileStringW(
            sec, key, def, out.data(), static_cast<DWORD>(out.size()), file);
        if (copied < out.size() - 1 ||
            out.size() >= kMaximumProfileValueChars) {
            return std::wstring(out.data(), copied);
        }
        out.resize((std::min)(out.size() * 2,
                              kMaximumProfileValueChars),
                   L'\0');
    }
}
uint32_t rhex(const wchar_t* file, const wchar_t* sec, const wchar_t* key, uint32_t def) {
    wchar_t buf[32];
    swprintf(buf, 32, L"0x%08X", def);
    wchar_t out[32];
    GetPrivateProfileStringW(sec, key, buf, out, 32, file);
    const wchar_t* begin =
        (out[0] == L'0' && (out[1] == L'x' || out[1] == L'X'))
            ? out + 2
            : out;
    if (!std::iswxdigit(*begin)) return def;
    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long value = wcstoul(begin, &end, 16);
    if (end == begin || *end != L'\0' || errno == ERANGE) return def;
    return static_cast<uint32_t>(value);
}
ScreenEdge redge(const wchar_t* file, const wchar_t* sec, const wchar_t* key, ScreenEdge def) {
    return from_wstr_screenedge(rs(file, sec, key, to_wstr(def)));
}
std::wstring join_pipe(const std::vector<std::wstring>& values) {
    std::wstring out;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out += L"|";
        out += values[i];
    }
    return out;
}
std::vector<std::wstring> split_pipe(const std::wstring& value) {
    std::vector<std::wstring> out;
    std::wstring current;
    for (wchar_t c : value) {
        if (c == L'|') {
            if (!current.empty()) {
                out.push_back(current);
                current.clear();
            }
        } else {
            current += c;
        }
    }
    if (!current.empty()) out.push_back(current);
    return out;
}

// Writes every section/key of `cfg` into the profile file `f`.
bool write_config_profile(const wchar_t* f, const Config& cfg) {
    bool ok = true;
    DWORD first_error = ERROR_SUCCESS;
    auto record = [&](bool result) {
        if (!result && ok) first_error = GetLastError();
        ok = result && ok;
    };
    record(delete_profile_key(f, L"general", L"version"));
    record(wb(f, L"general", L"start_with_system", cfg.start_with_system));
    record(wb(f, L"general", L"show_tray_icon", cfg.show_tray_icon));
    record(wb(f, L"general", L"auto_mode_enabled", cfg.auto_mode_enabled));
    record(wb(f, L"general", L"hide_foreground_thumbnail",
              cfg.hide_foreground_thumbnail));
    record(delete_profile_key(f, L"general", L"auto_submode"));
    record(delete_profile_key(f, L"general", L"manual_mode_enabled"));
    record(wi(f, L"carousel", L"layout",
              static_cast<int>(cfg.carousel.layout)));
    record(ws(f, L"carousel", L"edge", to_wstr(cfg.carousel.edge)));
    record(wd(f, L"carousel", L"smoothness", cfg.carousel.smoothness));
    record(wi(f, L"carousel", L"scroll_steps", cfg.carousel.scroll_steps));
    record(wi(f, L"carousel", L"zoom_mode",
              static_cast<int>(cfg.carousel.zoom_mode)));
    // Preserve compatibility with an older executable that only knows a
    // boolean.  It treats either zoom presentation as enabled.
    record(wb(f, L"carousel", L"zoom_center",
              cfg.carousel.zoom_mode != ClassicZoomMode::None));
    record(wd(f, L"carousel", L"zoom_factor", cfg.carousel.zoom_factor));
    record(delete_profile_key(f, L"carousel", L"enabled"));
    record(delete_profile_key(f, L"carousel", L"fade_far"));
    record(wi(f, L"carousel", L"scroll_zone_depth_px", cfg.carousel.scroll_zone_depth_px));
    record(wi(f, L"carousel", L"scroll_animation",
              static_cast<int>(cfg.carousel.scroll_animation)));
    record(delete_profile_section(f, L"list_mode"));
    record(wi(f, L"thumb", L"size", cfg.thumb.size));
    record(delete_profile_key(f, L"thumb", L"width"));
    record(delete_profile_key(f, L"thumb", L"height"));
    record(wi(f, L"thumb", L"spacing", cfg.thumb.spacing));
    record(wi(f, L"thumb", L"margin", cfg.thumb.margin));
    record(wb(f, L"thumb", L"animate_entry", cfg.thumb.animate_entry));
    record(wi(f, L"thumb", L"entry_animation",
              static_cast<int>(cfg.thumb.entry_animation)));
    record(wb(
        f, L"thumb", L"keep_preloaded_when_hidden",
        cfg.thumb.keep_preloaded_when_hidden));
    record(wd(f, L"thumb", L"entry_duration_ms", cfg.thumb.entry_duration_ms));
    record(wb(f, L"thumb", L"show_border", cfg.thumb.show_border));
    record(wi(f, L"thumb", L"border_thickness", cfg.thumb.border_thickness));
    record(whex(f, L"thumb", L"border_color", cfg.thumb.border_color));
    record(delete_profile_key(f, L"thumb", L"rounded_corners"));
    record(delete_profile_key(f, L"thumb", L"corner_radius"));
    record(wb(f, L"thumb", L"show_frame", cfg.thumb.show_frame));
    record(wi(f, L"thumb", L"frame_style",
              static_cast<int>(cfg.thumb.frame_style)));
    record(wi(f, L"thumb", L"frame_thickness", cfg.thumb.frame_thickness));
    record(whex(f, L"thumb", L"frame_color", cfg.thumb.frame_color));
    record(wb(f, L"thumb", L"show_name", cfg.thumb.show_name));
    record(wi(f, L"thumb", L"name_position", (int)cfg.thumb.name_position));
    record(wb(f, L"thumb", L"show_close_btn", cfg.thumb.show_close_btn));
    record(wi(f, L"thumb", L"close_btn_position", (int)cfg.thumb.close_btn_position));
    record(wb(f, L"thumb", L"show_ram_counter", cfg.thumb.show_ram_counter));
    record(wi(f, L"thumb", L"ram_position", (int)cfg.thumb.ram_position));
    record(ws(f, L"thumb", L"fallback_image_path",
              cfg.thumb.fallback_image_path));
    record(delete_profile_key(f, L"thumb", L"thumbnail_opacity"));
    record(wi(f, L"thumb", L"render_scale_percent",
              cfg.thumb.render_scale_percent));
    record(delete_profile_key(f, L"thumb", L"refresh_mode"));
    record(delete_profile_key(f, L"thumb", L"refresh_ms"));
    record(delete_profile_key(f, L"thumb", L"realtime_fps"));
    record(wb(f, L"immersive", L"reflection_enabled",
              cfg.immersive.reflection_enabled));
    record(wb(f, L"immersive", L"show_border",
              cfg.immersive.show_border));
    record(wb(f, L"immersive", L"floating_labels",
              cfg.immersive.floating_labels));
    record(wb(f, L"immersive", L"overlays_on_settle",
              cfg.immersive.overlays_on_settle));
    record(wb(f, L"immersive", L"overlays_fade",
              cfg.immersive.overlays_fade));
    record(wd(f, L"immersive", L"background_opacity",
              cfg.immersive.background_opacity));
    record(whex(f, L"immersive", L"background_color",
                cfg.immersive.background_color));
    record(ws(f, L"immersive", L"background_image_path",
              cfg.immersive.background_image_path));
    record(wi(f, L"activation", L"method", (int)cfg.activation.method));
    record(wi(f, L"activation", L"hover_depth_px", cfg.activation.hover_depth_px));
    record(delete_profile_key(f, L"activation", L"hover_size_px"));
    record(delete_profile_key(f, L"activation", L"hover_edge"));
    record(wi(f, L"activation", L"hover_delay_ms", cfg.activation.hover_delay_ms));
    record(wd(f, L"activation", L"middle_hold_seconds", cfg.activation.middle_hold_seconds));
    record(wb(f, L"alttab", L"enabled", cfg.alttab.enabled));
    record(wb(f, L"alttab", L"hold_alt_advance", cfg.alttab.hold_alt_advance));
    record(ws(f, L"hotkeys", L"toggle_auto", cfg.hotkeys.toggle_auto));
    record(ws(f, L"hotkeys", L"open_settings", cfg.hotkeys.open_settings));
    record(wi(f, L"ui", L"style", static_cast<int>(cfg.ui_style)));
    // Marca de la migración Vice (ver Config::load): al persistirla, las
    // siguientes cargas tratan style y colores como elecciones explícitas.
    record(wb(f, L"ui", L"vice_intro", true));
    std::vector<std::wstring> ignored;
    ignored.reserve(cfg.processes.ignored.size());
    for (const auto& value : cfg.processes.ignored) {
        ignored.push_back(lower_case(value));
    }
    record(ws(f, L"processes", L"ignored", join_pipe(ignored)));
    record(delete_profile_section(f, L"processes_refresh"));
    record(delete_profile_section(f, L"manual"));

    SetLastError(ERROR_SUCCESS);
    if (!WritePrivateProfileStringW(nullptr, nullptr, nullptr, f) &&
        GetLastError() != ERROR_FILE_NOT_FOUND) {
        record(false);
    }
    return ok;
}

}

bool Config::load() {
    const std::wstring target_path =
        file_path.empty() ? default_config_path() : file_path;
    const wchar_t* f = target_path.c_str();
    const DWORD attributes = GetFileAttributesW(f);
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        // No se toca file_path: dejarlo vacio impide que un save() posterior
        // escriba los valores por defecto sobre un INI que no se pudo leer.
        file_path.clear();
        return false;
    }
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            // ACL, ruta demasiado larga, unidad desconectada...: no se debe
            // convertir un fallo de lectura en una sobrescritura silenciosa.
            file_path.clear();
            return false;
        }
    }
    *this = Config{};
    file_path = target_path;
    f = file_path.c_str();
    start_with_system = rb(f, L"general", L"start_with_system", start_with_system);
    show_tray_icon = rb(f, L"general", L"show_tray_icon", show_tray_icon);
    auto_mode_enabled = rb(f, L"general", L"auto_mode_enabled", auto_mode_enabled);
    hide_foreground_thumbnail = rb(
        f, L"general", L"hide_foreground_thumbnail",
        hide_foreground_thumbnail);
    carousel.layout = static_cast<CarouselLayoutMode>(ri(
        f, L"carousel", L"layout", static_cast<int>(carousel.layout)));
    carousel.edge = redge(f, L"carousel", L"edge", carousel.edge);
    carousel.smoothness = rd(f, L"carousel", L"smoothness", carousel.smoothness);
    carousel.scroll_steps = ri(f, L"carousel", L"scroll_steps", carousel.scroll_steps);
    // "zoom_center" was the pre-three-mode flag.  Its enabled value maps to
    // the new spherical presentation so existing configurations retain the
    // multi-thumbnail zoom they previously selected.
    const bool legacy_zoom_enabled = rb(
        f, L"carousel", L"zoom_center",
        carousel.zoom_mode != ClassicZoomMode::None);
    const int configured_zoom_mode = ri(
        f, L"carousel", L"zoom_mode", -1);
    carousel.zoom_mode = configured_zoom_mode >=
            static_cast<int>(ClassicZoomMode::None) &&
        configured_zoom_mode <= static_cast<int>(ClassicZoomMode::Spherical)
            ? static_cast<ClassicZoomMode>(configured_zoom_mode)
            : (legacy_zoom_enabled
                ? ClassicZoomMode::Spherical
                : ClassicZoomMode::None);
    carousel.zoom_factor = rd(f, L"carousel", L"zoom_factor", carousel.zoom_factor);
    carousel.scroll_zone_depth_px = std::max(1, ri(f, L"carousel", L"scroll_zone_depth_px", carousel.scroll_zone_depth_px));
    carousel.scroll_animation = static_cast<ScrollAnimationStyle>(ri(
        f, L"carousel", L"scroll_animation",
        static_cast<int>(carousel.scroll_animation)));
    const int configured_thumb_size = ri(f, L"thumb", L"size", -1);
    if (configured_thumb_size >= 0) {
        thumb.size = configured_thumb_size;
    } else {


        const int legacy_width = std::max(
            1, ri(f, L"thumb", L"width", 220));
        const int legacy_height = std::max(
            1, ri(f, L"thumb", L"height", 140));
        const double migrated_size = std::sqrt(
            static_cast<double>(legacy_width) *
            static_cast<double>(legacy_height) * (220.0 / 140.0));
        thumb.size = static_cast<int>(std::lround(std::clamp(
            migrated_size,
            static_cast<double>(kThumbnailSizeMin),
            static_cast<double>(kThumbnailSizeMax))));
    }
    thumb.spacing = ri(f, L"thumb", L"spacing", thumb.spacing);
    thumb.margin = ri(f, L"thumb", L"margin", thumb.margin);
    thumb.animate_entry = rb(f, L"thumb", L"animate_entry", thumb.animate_entry);
    thumb.entry_animation = static_cast<EntryAnimationStyle>(ri(
        f, L"thumb", L"entry_animation",
        static_cast<int>(thumb.entry_animation)));
    thumb.keep_preloaded_when_hidden = rb(
        f, L"thumb", L"keep_preloaded_when_hidden",
        thumb.keep_preloaded_when_hidden);
    thumb.entry_duration_ms = rd(f, L"thumb", L"entry_duration_ms", thumb.entry_duration_ms);
    thumb.show_border = rb(f, L"thumb", L"show_border", thumb.show_border);
    thumb.border_thickness = ri(f, L"thumb", L"border_thickness", thumb.border_thickness);
    thumb.border_color = rhex(f, L"thumb", L"border_color", thumb.border_color);
    thumb.show_frame = rb(f, L"thumb", L"show_frame", thumb.show_frame);
    thumb.frame_style = static_cast<ThumbnailFrameStyle>(ri(
        f, L"thumb", L"frame_style",
        static_cast<int>(thumb.frame_style)));
    thumb.frame_thickness = ri(f, L"thumb", L"frame_thickness", thumb.frame_thickness);
    thumb.frame_color = rhex(f, L"thumb", L"frame_color", thumb.frame_color);
    thumb.show_name = rb(f, L"thumb", L"show_name", thumb.show_name);
    thumb.name_position = (NameLabelPosition)ri(f, L"thumb", L"name_position", (int)thumb.name_position);
    thumb.show_close_btn = rb(f, L"thumb", L"show_close_btn", thumb.show_close_btn);
    thumb.close_btn_position = (CloseBtnPosition)ri(f, L"thumb", L"close_btn_position", (int)thumb.close_btn_position);
    thumb.show_ram_counter = rb(f, L"thumb", L"show_ram_counter", thumb.show_ram_counter);
    thumb.ram_position = (RamCounterPosition)ri(f, L"thumb", L"ram_position", (int)thumb.ram_position);
    thumb.fallback_image_path =
        rs(f, L"thumb", L"fallback_image_path", L"");
    thumb.render_scale_percent =
        ri(f, L"thumb", L"render_scale_percent",
           thumb.render_scale_percent);
    immersive.reflection_enabled = rb(
        f, L"immersive", L"reflection_enabled",
        immersive.reflection_enabled);
    immersive.show_border = rb(
        f, L"immersive", L"show_border",
        immersive.show_border);
    immersive.floating_labels = rb(
        f, L"immersive", L"floating_labels",
        immersive.floating_labels);
    immersive.overlays_on_settle = rb(
        f, L"immersive", L"overlays_on_settle",
        immersive.overlays_on_settle);
    immersive.overlays_fade = rb(
        f, L"immersive", L"overlays_fade",
        immersive.overlays_fade);
    immersive.background_opacity = rd(
        f, L"immersive", L"background_opacity",
        immersive.background_opacity);
    immersive.background_color = rhex(
        f, L"immersive", L"background_color",
        immersive.background_color);
    immersive.background_image_path = rs(
        f, L"immersive", L"background_image_path", L"");
    activation.method = (ActivationMethod)ri(f, L"activation", L"method", (int)activation.method);
    int depth = ri(f, L"activation", L"hover_depth_px", -1);
    if (depth < 0) depth = ri(f, L"activation", L"hover_size_px", activation.hover_depth_px);
    activation.hover_depth_px = depth;
    activation.hover_delay_ms = ri(f, L"activation", L"hover_delay_ms", activation.hover_delay_ms);
    activation.middle_hold_seconds = rd(f, L"activation", L"middle_hold_seconds", activation.middle_hold_seconds);
    alttab.enabled = rb(f, L"alttab", L"enabled", alttab.enabled);
    alttab.hold_alt_advance = rb(f, L"alttab", L"hold_alt_advance", alttab.hold_alt_advance);
    hotkeys.toggle_auto =
        rs(f, L"hotkeys", L"toggle_auto", hotkeys.toggle_auto.c_str());
    hotkeys.open_settings =
        rs(f, L"hotkeys", L"open_settings", hotkeys.open_settings.c_str());
    // Migración Vice (GTA VI): los INI de la edición anterior persistían
    // style=0 (Win11) y los colores por defecto viejos aunque el usuario no
    // los hubiera tocado, porque save() escribe también los defaults.  La
    // marca "vice_intro" solo existe tras guardar una vez con la edición
    // Vice: si falta, es la primera ejecución tras el rediseño y se adoptan
    // los nuevos valores por defecto (estilo Game + acentos Vice) solo para
    // las claves que conservaban el valor viejo intacto, respetando cualquier
    // personalización explícita.
    const bool vice_intro_seen = rb(f, L"ui", L"vice_intro", false);
    ui_style = static_cast<UiStyle>(
        std::clamp(ri(f, L"ui", L"style", static_cast<int>(ui_style)), 0, 1));
    if (!vice_intro_seen) {
        constexpr uint32_t kLegacyAccentArgb = 0xFFFF655Au;
        constexpr uint32_t kLegacyImmersiveBgArgb = 0xFF08121Bu;
        if (ui_style == UiStyle::Win11) ui_style = UiStyle::Game;
        if (thumb.frame_color == kLegacyAccentArgb) {
            thumb.frame_color = theme::kAccentArgb;
        }
        if (immersive.background_color == kLegacyImmersiveBgArgb) {
            immersive.background_color =
                theme::kImmersiveBackgroundArgb;
        }
    }
    processes.ignored.clear();
    for (auto& value : split_pipe(rs(f, L"processes", L"ignored", L""))) {
        value = lower_case(value);
        if (!value.empty() &&
            std::find(processes.ignored.begin(), processes.ignored.end(),
                      value) == processes.ignored.end()) {
            processes.ignored.push_back(std::move(value));
        }
    }

    auto finite_or = [](double value, double fallback) {
        return std::isfinite(value) ? value : fallback;
    };
    carousel.smoothness = std::clamp(
        finite_or(carousel.smoothness, 0.30),
        kCarouselSmoothnessMin, kCarouselSmoothnessMax);
    carousel.layout = static_cast<CarouselLayoutMode>(
        std::clamp(static_cast<int>(carousel.layout), 0, 1));
    carousel.scroll_steps = std::clamp(carousel.scroll_steps, 1, 10000);
    carousel.zoom_factor = std::clamp(
        finite_or(carousel.zoom_factor, 1.6), 1.0, 10.0);
    carousel.zoom_mode = static_cast<ClassicZoomMode>(
        std::clamp(
            static_cast<int>(carousel.zoom_mode),
            static_cast<int>(ClassicZoomMode::None),
            static_cast<int>(ClassicZoomMode::Spherical)));
    carousel.scroll_zone_depth_px =
        std::clamp(carousel.scroll_zone_depth_px, 1, 10000);
    carousel.scroll_animation = static_cast<ScrollAnimationStyle>(
        std::clamp(static_cast<int>(carousel.scroll_animation), 0, 2));
    thumb.size = std::clamp(
        thumb.size, kThumbnailSizeMin, kThumbnailSizeMax);
    thumb.spacing = std::clamp(thumb.spacing, 0, 10000);
    thumb.margin = std::clamp(thumb.margin, 0, 10000);
    thumb.entry_duration_ms = std::clamp(
        finite_or(thumb.entry_duration_ms, 220.0), 0.0, 3600000.0);
    thumb.entry_animation = static_cast<EntryAnimationStyle>(
        std::clamp(static_cast<int>(thumb.entry_animation), 0, 2));
    thumb.border_thickness = std::clamp(thumb.border_thickness, 0, 500);
    thumb.frame_thickness = std::clamp(thumb.frame_thickness, 0, 500);
    thumb.frame_style = static_cast<ThumbnailFrameStyle>(
        std::clamp(static_cast<int>(thumb.frame_style), 0, 2));
    thumb.name_position = static_cast<NameLabelPosition>(
        std::clamp(static_cast<int>(thumb.name_position), 0, 4));
    thumb.close_btn_position = static_cast<CloseBtnPosition>(
        std::clamp(static_cast<int>(thumb.close_btn_position), 0, 4));
    thumb.ram_position = static_cast<RamCounterPosition>(
        std::clamp(static_cast<int>(thumb.ram_position), 0, 4));
    if (thumb.render_scale_percent != 50 &&
        thumb.render_scale_percent != 75 &&
        thumb.render_scale_percent != 100) {
        thumb.render_scale_percent = 100;
    }
    immersive.background_opacity = std::clamp(
        finite_or(immersive.background_opacity, 0.82), 0.0, 1.0);
    activation.method = static_cast<ActivationMethod>(
        std::clamp(static_cast<int>(activation.method), 0, 2));
    activation.hover_depth_px =
        std::clamp(activation.hover_depth_px, 1, 10000);
    activation.hover_delay_ms =
        std::clamp(activation.hover_delay_ms, 1, 3600000);
    activation.middle_hold_seconds =
        std::clamp(activation.middle_hold_seconds, 0.25, 2.0);
    return true;
}

bool Config::save() const {
    if (file_path.empty()) {
        return false;
    }
    // Atomic replace: the configurator and the daemon both save the same
    // INI.  A torn interleaved write silently drops keys, so write to a
    // sibling temporary file first and only then swap it in.  UpdateFile
    // callers (users) will always see a complete file.  The temp name is
    // per-process: both processes share this code path and a fixed name
    // would interleave two WritePrivateProfileStringW streams into one file.
    const std::wstring temporary =
        file_path + L".tmp" + std::to_wstring(GetCurrentProcessId());
    if (!write_config_profile(temporary.c_str(), *this)) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    if (!MoveFileExW(
            temporary.c_str(),
            file_path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

}
