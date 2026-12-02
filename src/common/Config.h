#pragma once
#include "common/Theme.h"
#include <string>
#include <vector>
#include <cstdint>

namespace stage {

inline constexpr int kThumbnailSizeMin = 64;
inline constexpr int kThumbnailSizeMax = 800;
inline constexpr double kCarouselSmoothnessMin = 0.0;
inline constexpr double kCarouselSmoothnessMax = 2.0;

enum class ActivationMethod : int {
    MiddleDoubleClick = 0,
    HoverZone = 1,
    MiddleHold = 2
};

enum class ScreenEdge : int {
    Left = 0,
    Right = 1,
    Top = 2,
    Bottom = 3
};

enum class EntryAnimationStyle : int {
    Slide = 0,
    Scale = 1,
    SlideAndScale = 2
};

enum class ScrollAnimationStyle : int {
    Direct = 0,
    Smooth = 1,
    Cinematic = 2
};

enum class ThumbnailFrameStyle : int {
    Minimal = 0,
    CornerBrackets = 1,
    Studio = 2
};

enum class CarouselLayoutMode : int {
    Classic = 0,
    Immersive = 1
};

// Estilo visual de la ventana de configuración.  Es una preferencia de la
// propia UI: el daemon no la usa para las miniaturas, pero viaja en el mismo
// INI para que ambos binarios compartan archivo.  Desde la edición Vice el
// valor por defecto es Game (la estética GTA VI pasa a ser la identidad de
// Stage); Win11 sigue disponible como alternativa sobria.
enum class UiStyle : int {
    Win11 = 0,
    Game = 1
};

// Classic mode has three deliberately different scale models.  Keeping this
// separate from the immersive layout prevents a visual choice in one mode
// from changing the geometry of the other.
enum class ClassicZoomMode : int {
    None = 0,
    CenterOnly = 1,
    Spherical = 2
};

enum class CloseBtnPosition : int {
    Inside = 0,
    OutsideLeft = 1,
    OutsideRight = 2,
    OutsideTop = 3,
    OutsideBottom = 4
};

enum class NameLabelPosition : int {
    Inside = 0,
    OutsideLeft = 1,
    OutsideRight = 2,
    OutsideTop = 3,
    OutsideBottom = 4
};

enum class RamCounterPosition : int {
    Inside = 0,
    OutsideLeft = 1,
    OutsideRight = 2,
    OutsideTop = 3,
    OutsideBottom = 4
};

struct CarouselCfg {
    CarouselLayoutMode layout = CarouselLayoutMode::Classic;
    ScreenEdge edge = ScreenEdge::Left;
    double smoothness = 0.30;
    int scroll_steps = 120;
    ClassicZoomMode zoom_mode = ClassicZoomMode::Spherical;
    double zoom_factor = 1.6;
    int scroll_zone_depth_px = 200;
    ScrollAnimationStyle scroll_animation = ScrollAnimationStyle::Smooth;
};

struct ThumbnailCfg {


    int size = 220;
    int spacing = 12;
    int margin = 12;
    bool animate_entry = true;
    EntryAnimationStyle entry_animation = EntryAnimationStyle::SlideAndScale;
    bool keep_preloaded_when_hidden = true;
    double entry_duration_ms = 220.0;
    bool show_border = true;
    int border_thickness = 2;
    uint32_t border_color = 0xFFFFFFFF;
    bool show_frame = true;
    ThumbnailFrameStyle frame_style = ThumbnailFrameStyle::Studio;
    int frame_thickness = 3;
    uint32_t frame_color = theme::kAccentArgb;
    bool show_name = false;
    NameLabelPosition name_position = NameLabelPosition::OutsideBottom;
    bool show_close_btn = false;
    CloseBtnPosition close_btn_position = CloseBtnPosition::OutsideRight;
    bool show_ram_counter = false;
    RamCounterPosition ram_position = RamCounterPosition::OutsideRight;


    std::wstring fallback_image_path;


    int render_scale_percent = 100;
};

struct ImmersiveCfg {
    bool reflection_enabled = true;
    bool show_border = true;
    // Etiquetas de nombre/RAM sin la placa de fondo (texto flotante).
    bool floating_labels = true;
    // Las capas (X/nombre/RAM) solo aparecen sobre la tarjeta centrada
    // cuando el carrusel se detiene, no acompañan a las figuras.
    bool overlays_on_settle = true;
    // Aparición/desaparición de las capas con fundido (translucidez).
    bool overlays_fade = true;
    double background_opacity = 0.82;
    uint32_t background_color = theme::kImmersiveBackgroundArgb;
    std::wstring background_image_path;
};

struct ActivationCfg {
    ActivationMethod method = ActivationMethod::HoverZone;
    int hover_depth_px = 200;
    int hover_delay_ms = 350;
    // Invocar miniaturas manteniendo presionado el boton central del raton
    // durante esta cantidad de segundos (solo relevante si method == MiddleHold).
    double middle_hold_seconds = 1.0;
};

struct AltTabCfg {
    bool enabled = false;
    bool hold_alt_advance = true;
};

// Global hotkey combinations stored as INI text ("Ctrl+Shift+T", "F9", ...).
// The defaults avoid Ctrl+Alt because Windows implements AltGr as Ctrl+Alt,
// so RegisterHotKey would swallow characters typed with AltGr in European
// keyboard layouts.  An empty value leaves the hotkey unregistered.
struct HotkeysCfg {
    std::wstring toggle_auto = L"Alt+Shift+T";
    std::wstring open_settings = L"Alt+Shift+S";
};

struct ProcessesCfg {
    std::vector<std::wstring> ignored;
};

struct Config {
    bool start_with_system = false;
    bool show_tray_icon = true;
    bool auto_mode_enabled = true;
    bool hide_foreground_thumbnail = false;
    CarouselCfg carousel;
    ThumbnailCfg thumb;
    ImmersiveCfg immersive;
    ActivationCfg activation;
    AltTabCfg alttab;
    HotkeysCfg hotkeys;
    ProcessesCfg processes;
    // Por defecto Game: la edición Vice abre directamente con la estética
    // GTA VI (ver arriba).  Un INI existente con "style=0" conserva Win11.
    UiStyle ui_style = UiStyle::Game;
    std::wstring file_path;

    bool load();
    bool save() const;
};

}
