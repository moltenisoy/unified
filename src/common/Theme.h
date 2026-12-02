#pragma once

#include <windows.h>

#include <cstdint>

namespace stage {
namespace theme {

// Constantes de color canonicas compartidas por los defaults de Config, la
// paleta de UI del configurador y las muestras del selector de color.  Cada
// color vive una sola vez aqui (auditoria 177): cambiar el acento o un color
// por defecto ya no obliga a cazar literales repetidas en dos binarios.
// Config persiste los colores como dwords 0xAARRGGBB mientras la UI usa
// COLORREF, asi que cada color canonico deriva ambas formas de los mismos
// canales.

constexpr uint32_t argb_from_channels(
    uint32_t red,
    uint32_t green,
    uint32_t blue) {
    return 0xFF000000u | (red << 16) | (green << 8) | blue;
}

// ---------------------------------------------------------------------------
// STAGE - VICE EDITION (rediseño GTA VI, 2026): paleta "atardecer Vice".
// El acento de marca pasa de coral a magenta neón y el fondo inmersivo
// de azul noche a púrpura profundo, los dos tonos dominantes del arte
// de Grand Theft Auto VI (cartel de Vice City: atardecer magenta-naranja
// sobre noche violeta).
// ---------------------------------------------------------------------------

// Acento de marca: color por defecto del marco de las miniaturas (Config) y
// muestra correspondiente del selector de color del configurador.
constexpr uint32_t kAccentRed = 0xFF;
constexpr uint32_t kAccentGreen = 0x2D;
constexpr uint32_t kAccentBlue = 0x78;
constexpr uint32_t kAccentArgb =
    argb_from_channels(kAccentRed, kAccentGreen, kAccentBlue);
constexpr COLORREF kAccentColorRef =
    RGB(kAccentRed, kAccentGreen, kAccentBlue);
static_assert(kAccentArgb == 0xFFFF2D78u, "acento de marca alterado");

// Fondo inmersivo por defecto (Config) y muestra del selector de color.
constexpr uint32_t kImmersiveBackgroundRed = 0x16;
constexpr uint32_t kImmersiveBackgroundGreen = 0x0A;
constexpr uint32_t kImmersiveBackgroundBlue = 0x24;
constexpr uint32_t kImmersiveBackgroundArgb =
    argb_from_channels(
        kImmersiveBackgroundRed,
        kImmersiveBackgroundGreen,
        kImmersiveBackgroundBlue);
constexpr COLORREF kImmersiveBackgroundColorRef =
    RGB(
        kImmersiveBackgroundRed,
        kImmersiveBackgroundGreen,
        kImmersiveBackgroundBlue);
static_assert(
    kImmersiveBackgroundArgb == 0xFF160A24u,
    "fondo inmersivo por defecto alterado");

// ---------------------------------------------------------------------------
// Paleta Vice completa (GTA VI). Referencia única para el estilo "Vice" del
// configurador y para los efectos de neón del daemon (miniaturas + vista
// inmersiva). Todos viven aqui para que configurador y daemon no diverjan.
// ---------------------------------------------------------------------------

// Neones del atardecer Vice City.
constexpr COLORREF kViceMagenta = RGB(0xFF, 0x2D, 0x78);   // acento principal
constexpr COLORREF kViceOrange  = RGB(0xFF, 0x7A, 0x2F);   // acento secundario
constexpr COLORREF kViceAmber   = RGB(0xFF, 0xB5, 0x47);   // cálido alto
constexpr COLORREF kViceCyan    = RGB(0x35, 0xE0, 0xD2);   // contraste frío
constexpr COLORREF kViceViolet  = RGB(0x9B, 0x5C, 0xF6);   // violeta neón

// Noches de la interfaz (gradiente vertical de la barra lateral).
constexpr COLORREF kViceNightTop     = RGB(0x1E, 0x0A, 0x38);
constexpr COLORREF kViceNightMid     = RGB(0x14, 0x07, 0x26);
constexpr COLORREF kViceNightBottom  = RGB(0x09, 0x03, 0x12);
constexpr COLORREF kViceBackground   = RGB(0x0D, 0x05, 0x18);
constexpr COLORREF kViceSidebar      = RGB(0x0A, 0x04, 0x14);
constexpr COLORREF kViceCard        = RGB(0x1B, 0x0E, 0x30);
constexpr COLORREF kViceCardHi      = RGB(0x24, 0x13, 0x3E);
constexpr COLORREF kViceBorder      = RGB(0x3A, 0x21, 0x60);
constexpr COLORREF kViceMuted       = RGB(0xA7, 0x8B, 0xC4);
constexpr COLORREF kViceText        = RGB(0xF5, 0xED, 0xFF);

// Modo claro (estilo Windows 11, sin cambios funcionales).
constexpr COLORREF kDarkBackground = RGB(0x0B, 0x0E, 0x14);
constexpr COLORREF kDarkSidebar = RGB(0x07, 0x09, 0x0E);
constexpr COLORREF kDarkCard = RGB(0x14, 0x19, 0x24);
constexpr COLORREF kDarkBorder = RGB(0x26, 0x2F, 0x3F);
constexpr COLORREF kDarkMuted = RGB(0x8C, 0x9A, 0xAE);
constexpr COLORREF kDarkAccent = RGB(0xFF, 0x5A, 0x4E);
constexpr COLORREF kDarkText = RGB(0xF0, 0xF4, 0xF9);
// Modo claro.
constexpr COLORREF kLightBackground = RGB(0xEF, 0xF2, 0xF6);
constexpr COLORREF kLightSidebar = RGB(0xE4, 0xE9, 0xEF);
constexpr COLORREF kLightCard = RGB(0xFF, 0xFF, 0xFF);
constexpr COLORREF kLightBorder = RGB(0xD5, 0xDC, 0xE4);
constexpr COLORREF kLightMuted = RGB(0x5D, 0x6E, 0x80);
constexpr COLORREF kLightAccent = RGB(0xE0, 0x4B, 0x3F);
constexpr COLORREF kLightText = RGB(0x17, 0x22, 0x2D);

// Utilidades de mezcla para los degradados y halos de neón dibujados en
// GDI (configurador) y D2D/D3D (daemon). Mezclan por canales en espacio
// sRGB, suficiente para degradados cortos de UI.
constexpr COLORREF color_blend(COLORREF from, COLORREF to, int percent) {
    const int t = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    const int fr = static_cast<int>(GetRValue(from));
    const int fg = static_cast<int>(GetGValue(from));
    const int fb = static_cast<int>(GetBValue(from));
    const int tr = static_cast<int>(GetRValue(to));
    const int tg = static_cast<int>(GetGValue(to));
    const int tb = static_cast<int>(GetBValue(to));
    return RGB(
        static_cast<COLORREF>(fr + ((tr - fr) * t) / 100),
        static_cast<COLORREF>(fg + ((tg - fg) * t) / 100),
        static_cast<COLORREF>(fb + ((tb - fb) * t) / 100));
}

}  // namespace theme
}  // namespace stage
