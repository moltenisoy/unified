#include "ThumbnailRenderer.h"

#include "GraphicsDevice.h"
#include "common/Win32Util.h"

#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace stage {

namespace {

D2D1_COLOR_F argb_to_d2d(uint32_t color) {
    return D2D1::ColorF(
        argb_r(color) / 255.0f,
        argb_g(color) / 255.0f,
        argb_b(color) / 255.0f,
        argb_a(color) / 255.0f);
}

D2D1_RECT_F to_rect_f(const RECT& rect) {
    return D2D1::RectF(
        static_cast<float>(rect.left),
        static_cast<float>(rect.top),
        static_cast<float>(rect.right),
        static_cast<float>(rect.bottom));
}

bool positive_rect(const RECT& rect) {
    return rect.right > rect.left && rect.bottom > rect.top;
}

// ---------------------------------------------------------------------------
// Paleta Vice (GTA VI) para las miniaturas.  Los halos se derivan del color
// del marco configurado (bloom del propio color); la selección respira con
// el reloj (el temporizador TID_SELECTION_GLOW de ThumbnailWindow pide los
// repintados Overlay).
// ---------------------------------------------------------------------------

D2D1_COLOR_F vice_magenta() {
    return D2D1::ColorF(1.0f, 0.176f, 0.471f, 1.0f);   // #FF2D78
}

D2D1_COLOR_F vice_orange() {
    return D2D1::ColorF(1.0f, 0.478f, 0.184f, 1.0f);   // #FF7A2F
}

D2D1_COLOR_F vice_night() {
    return D2D1::ColorF(0.055f, 0.027f, 0.110f, 1.0f); // #0E071C
}

D2D1_COLOR_F mix_color(
    const D2D1_COLOR_F& from,
    const D2D1_COLOR_F& to,
    float t) {
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return D2D1::ColorF(
        from.r + (to.r - from.r) * t,
        from.g + (to.g - from.g) * t,
        from.b + (to.b - from.b) * t,
        from.a + (to.a - from.a) * t);
}

// Fase 0..1 de la respiración de neón (ciclo de 1,7 s).
float vice_pulse(ULONGLONG now_ms) {
    constexpr double kTwoPi = 6.28318530717958647692;
    const double phase =
        static_cast<double>(now_ms % 1700) / 1700.0;
    return static_cast<float>(
        0.5 + 0.5 * std::sin(phase * kTwoPi));
}

// Barrido CRT + viñeta sobre el contenido en vivo: líneas horizontales de
// 1 px cada 3 px y bandas de oscurecimiento en los bordes (noche Vice).
void draw_vice_overlay(
    ID2D1DeviceContext* context,
    ID2D1SolidColorBrush* brush,
    const D2D1_RECT_F& bounds,
    float alpha) {
    const float width = bounds.right - bounds.left;
    const float height = bounds.bottom - bounds.top;
    if (width <= 2.0f || height <= 2.0f) return;

    // Scanlines sutiles (alfa efectivo ~0.055).
    brush->SetColor(D2D1::ColorF(0.01f, 0.0f, 0.03f, 0.30f));
    brush->SetOpacity(alpha * 0.18f);
    for (float y = bounds.top + 2.0f; y < bounds.bottom - 1.0f; y += 3.0f) {
        context->FillRectangle(
            D2D1::RectF(bounds.left, y, bounds.right, y + 1.0f),
            brush);
    }

    // Viñeta: dos bandas adyacentes por lado con alfa decreciente.
    const float band = (std::min)(
        4.0f, (std::min)(width, height) * 0.06f);
    const float band_alphas[2] = {0.20f, 0.09f};
    for (int i = 0; i < 2; ++i) {
        const float offset = band * static_cast<float>(i);
        brush->SetColor(
            D2D1::ColorF(0.03f, 0.01f, 0.07f, band_alphas[i]));
        brush->SetOpacity(alpha);
        const D2D1_RECT_F edges[4] = {
            D2D1::RectF(bounds.left + offset, bounds.top + offset,
                        bounds.left + offset + band, bounds.bottom - offset),
            D2D1::RectF(bounds.right - offset - band, bounds.top + offset,
                        bounds.right - offset, bounds.bottom - offset),
            D2D1::RectF(bounds.left + offset, bounds.top + offset,
                        bounds.right - offset, bounds.top + offset + band),
            D2D1::RectF(bounds.left + offset, bounds.bottom - offset - band,
                        bounds.right - offset, bounds.bottom - offset),
        };
        for (const D2D1_RECT_F& edge : edges) {
            if (edge.right > edge.left && edge.bottom > edge.top) {
                context->FillRectangle(edge, brush);
            }
        }
    }

    // Reflejo superior: línea de luz fría de 1 px en el borde alto.
    brush->SetColor(D2D1::ColorF(1.0f, 0.85f, 0.95f, 0.10f));
    brush->SetOpacity(alpha);
    context->FillRectangle(
        D2D1::RectF(bounds.left, bounds.top, bounds.right, bounds.top + 1.0f),
        brush);
}

class DrawScope {
public:
    explicit DrawScope(ID2D1DeviceContext* context) noexcept
        : context_(context) {}

    void complete() noexcept { active_ = false; }

    ~DrawScope() {
        if (active_ && context_) {
            context_->EndDraw();
            context_->SetTarget(nullptr);
        }
    }

private:
    ID2D1DeviceContext* context_ = nullptr;
    bool active_ = true;
};

class GpuReadScope {
public:
    GpuReadScope(
        ID3D11DeviceContext* context,
        ID3D11Query* query,
        bool* submitted) noexcept
        : context_(context), query_(query), submitted_(submitted) {}

    void mark_used() noexcept {
        used_ = context_ && query_;
    }

    void complete() noexcept {
        if (!used_ || completed_) return;
        context_->End(query_);
        if (submitted_) *submitted_ = true;
        completed_ = true;
    }

    ~GpuReadScope() {
        complete();
    }

private:
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11Query* query_ = nullptr;
    bool* submitted_ = nullptr;
    bool used_ = false;
    bool completed_ = false;
};

// Retry schedule for fallback image loads (immediate, +50 ms, +200 ms) so a
// transient decode failure does not leave the placeholder image dead until
// restart. The bookkeeping lives in this translation unit because the
// renderer header is shared and cannot grow fields; it is keyed by path, so
// thumbnails showing the same file share one bounded schedule.
constexpr int kFallbackLoadMaxAttempts = 3;

struct FallbackLoadRetry {
    int attempts = 0;
    ULONGLONG retry_after_ms = 0;
};

std::mutex g_fallback_retry_mutex;
std::map<std::wstring, FallbackLoadRetry> g_fallback_retries;

bool fallback_load_retry_due(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_fallback_retry_mutex);
    const auto found = g_fallback_retries.find(path);
    if (found == g_fallback_retries.end()) return true;
    if (found->second.attempts >= kFallbackLoadMaxAttempts) return false;
    return GetTickCount64() >= found->second.retry_after_ms;
}

void note_fallback_load_attempt(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_fallback_retry_mutex);
    FallbackLoadRetry& state = g_fallback_retries[path];
    ++state.attempts;
    state.retry_after_ms =
        GetTickCount64() + (state.attempts <= 1 ? 50ull : 200ull);
}

void reset_fallback_load_retry(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_fallback_retry_mutex);
    g_fallback_retries.erase(path);
}

}

ID2D1Bitmap1* ThumbnailRenderer::active_source_bitmap_locked() const {
    return active_source_bitmap_ < source_bitmaps_.size()
        ? source_bitmaps_[active_source_bitmap_].bitmap.Get()
        : nullptr;
}

bool ThumbnailRenderer::ensure_source_bitmap_locked(
    ID3D11Texture2D* source,
    const FrameIdentity* frame_identity) {
    if (!source) return active_source_bitmap_locked() != nullptr;
    if (frame_identity &&
        frame_identity->graphics_generation != graphics_generation_) {
        return false;
    }

    const uint64_t capture_epoch =
        frame_identity ? frame_identity->capture_epoch : 0;
    if (frame_identity &&
        source_cache_epoch_ != 0 &&
        source_cache_epoch_ != capture_epoch) {
        source_bitmaps_.clear();
        active_source_bitmap_ = static_cast<size_t>(-1);
        source_width_ = 0;
        source_height_ = 0;
    }
    if (frame_identity) source_cache_epoch_ = capture_epoch;

    for (size_t index = 0; index < source_bitmaps_.size(); ++index) {
        const SourceBitmapEntry& entry = source_bitmaps_[index];
        if (entry.texture.Get() == source &&
            (!frame_identity ||
             (entry.capture_epoch == capture_epoch &&
              entry.slot_index == frame_identity->slot_index))) {
            active_source_bitmap_ = index;
            source_width_ = entry.width;
            source_height_ = entry.height;
            return entry.bitmap != nullptr;
        }
    }

    auto* context = graphics_ ? graphics_->d2d_context() : nullptr;
    if (!context) {
        return false;
    }

    D3D11_TEXTURE2D_DESC source_desc{};
    source->GetDesc(&source_desc);
    if (source_desc.Width == 0 || source_desc.Height == 0 ||
        source_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
        source_desc.MipLevels != 1 || source_desc.ArraySize != 1 ||
        source_desc.SampleDesc.Count != 1) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    HRESULT hr = source->QueryInterface(
        IID_PPV_ARGS(surface.GetAddressOf()));
    if (SUCCEEDED(hr) && !surface) hr = E_NOINTERFACE;
    if (FAILED(hr) || !surface) {
        return false;
    }

    const D2D1_BITMAP_PROPERTIES1 properties =
        D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_IGNORE),
            96.0f,
            96.0f);
    SourceBitmapEntry entry{};
    hr = context->CreateBitmapFromDxgiSurface(
        surface.Get(), &properties, entry.bitmap.GetAddressOf());
    if (FAILED(hr) || !entry.bitmap) {
        return false;
    }
    entry.texture = source;
    entry.capture_epoch = capture_epoch;
    entry.graphics_generation = graphics_generation_;
    entry.slot_index =
        frame_identity ? frame_identity->slot_index : 0;
    entry.width = source_desc.Width;
    entry.height = source_desc.Height;

    if (source_bitmaps_.size() >= 3) {
        source_bitmaps_.erase(source_bitmaps_.begin());
    }
    source_bitmaps_.push_back(std::move(entry));
    active_source_bitmap_ = source_bitmaps_.size() - 1;
    source_width_ = source_desc.Width;
    source_height_ = source_desc.Height;
    return true;
}

bool ThumbnailRenderer::ensure_fallback_bitmap_locked(
    const std::wstring& path) {
    if (path != fallback_image_path_) {
        fallback_bitmap_.Reset();
        fallback_image_path_ = path;
        fallback_load_attempted_ = false;
        reset_fallback_load_retry(path);
    }
    if (path.empty()) {
        fallback_bitmap_.Reset();
        fallback_load_attempted_ = true;
        return false;
    }
    if (fallback_bitmap_) return true;
    // The single-shot failure flag becomes a bounded retry: a transient
    // decode error is retried (immediate, +50 ms, +200 ms) before the
    // image is marked permanently failed. The cost only exists on failure.
    if (!fallback_load_retry_due(path)) return false;
    if (!fallback_load_attempted_) reset_fallback_load_retry(path);
    fallback_load_attempted_ = true;
    note_fallback_load_attempt(path);

    HRESULT hr = S_OK;
    if (!wic_factory_) {
        hr = CoCreateInstance(
            CLSID_WICImagingFactory2,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(wic_factory_.GetAddressOf()));
        if (FAILED(hr)) {
            hr = CoCreateInstance(
                CLSID_WICImagingFactory,
                nullptr,
                CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(wic_factory_.GetAddressOf()));
        }
    }
    if (SUCCEEDED(hr) && !wic_factory_) hr = E_FAIL;

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICBitmapSource> bitmap_source;
    Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(hr) && wic_factory_) {
        hr = wic_factory_->CreateDecoderFromFilename(
            path.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnLoad,
            decoder.GetAddressOf());
    }
    if (SUCCEEDED(hr) && !decoder) hr = E_FAIL;
    if (SUCCEEDED(hr) && decoder) {
        hr = decoder->GetFrame(0, frame.GetAddressOf());
    }
    if (SUCCEEDED(hr) && !frame) hr = E_FAIL;
    if (SUCCEEDED(hr) && frame) {
        UINT image_width = 0;
        UINT image_height = 0;
        hr = frame->GetSize(&image_width, &image_height);
        if (SUCCEEDED(hr) && (image_width == 0 || image_height == 0)) {
            hr = E_FAIL;
        }
        constexpr UINT kMaximumFallbackEdge = 1024;
        if (SUCCEEDED(hr) &&
            (image_width > kMaximumFallbackEdge ||
             image_height > kMaximumFallbackEdge)) {
            const double scale = static_cast<double>(kMaximumFallbackEdge) /
                static_cast<double>((std::max)(image_width, image_height));
            const UINT scaled_width = (std::max)(
                1u, static_cast<UINT>(std::lround(image_width * scale)));
            const UINT scaled_height = (std::max)(
                1u, static_cast<UINT>(std::lround(image_height * scale)));
            hr = wic_factory_->CreateBitmapScaler(scaler.GetAddressOf());
            if (SUCCEEDED(hr) && !scaler) hr = E_FAIL;
            if (SUCCEEDED(hr) && scaler) {
                hr = scaler->Initialize(
                    frame.Get(),
                    scaled_width,
                    scaled_height,
                    WICBitmapInterpolationModeFant);
            }
            if (SUCCEEDED(hr)) bitmap_source = scaler;
        } else if (SUCCEEDED(hr)) {
            bitmap_source = frame;
        }
    }
    if (SUCCEEDED(hr) && !bitmap_source) hr = E_FAIL;
    if (SUCCEEDED(hr) && bitmap_source) {
        hr = wic_factory_->CreateFormatConverter(converter.GetAddressOf());
    }
    if (SUCCEEDED(hr) && !converter) hr = E_FAIL;
    if (SUCCEEDED(hr) && converter) {
        hr = converter->Initialize(
            bitmap_source.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr) && converter) {
        auto* context = graphics_ ? graphics_->d2d_context() : nullptr;
        if (!context) {
            hr = E_FAIL;
        } else {
        const D2D1_BITMAP_PROPERTIES1 properties =
            D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                    D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f,
                96.0f);
        hr = context->CreateBitmapFromWicBitmap(
            converter.Get(),
            &properties,
            fallback_bitmap_.GetAddressOf());
        }
    }

    if (FAILED(hr) || !fallback_bitmap_) {
        fallback_bitmap_.Reset();
        return false;
    }
    return true;
}

void ThumbnailRenderer::draw_text_with_shadow_locked(
    const std::wstring& text,
    const D2D1_RECT_F& rect,
    float alpha,
    DWRITE_TEXT_ALIGNMENT alignment) {
    if (text.empty() || !text_format_ || !text_brush_ ||
        rect.right <= rect.left || rect.bottom <= rect.top) {
        return;
    }

    auto* dwrite_factory = graphics_ ? graphics_->dwrite_factory() : nullptr;
    auto* context = graphics_ ? graphics_->d2d_context() : nullptr;
    if (!dwrite_factory || !context) {
        return;
    }
    HRESULT hr = text_format_->SetTextAlignment(alignment);
    if (FAILED(hr)) {
        return;
    }
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    hr = dwrite_factory->CreateTextLayout(
        text.c_str(),
        static_cast<UINT32>(text.size()),
        text_format_.Get(),
        rect.right - rect.left,
        rect.bottom - rect.top,
        layout.GetAddressOf());
    if (SUCCEEDED(hr) && !layout) hr = E_FAIL;
    if (FAILED(hr) || !layout) {
        return;
    }

    // Halo de neón Vice (magenta suave) por debajo del texto, antes de la
    // sombra negra y el trazo blanco.
    text_brush_->SetColor(D2D1::ColorF(1.0f, 0.176f, 0.471f, 0.50f));
    text_brush_->SetOpacity(alpha * 0.65f);
    context->DrawTextLayout(
        D2D1::Point2F(rect.left + 1.5f, rect.top + 1.5f),
        layout.Get(),
        text_brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
    text_brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.9f));
    text_brush_->SetOpacity(alpha);
    context->DrawTextLayout(
        D2D1::Point2F(rect.left + 1.0f, rect.top + 1.0f),
        layout.Get(),
        text_brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
    text_brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
    context->DrawTextLayout(
        D2D1::Point2F(rect.left, rect.top),
        layout.Get(),
        text_brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void ThumbnailRenderer::draw_placeholder_locked(
    const RECT& content,
    const ThumbnailRenderParams& params,
    float alpha) {
    if (!positive_rect(content) || !border_brush_) return;

    auto* context = graphics_->d2d_context();
    const D2D1_RECT_F bounds = to_rect_f(content);
    const float width = bounds.right - bounds.left;
    const float height = bounds.bottom - bounds.top;
    const float title_bar_height = (std::min)(
        height, (std::clamp)(height * 0.14f, 4.0f, 20.0f));
    const float label_height = (std::min)(
        height, (std::clamp)(height * 0.25f, 12.0f, 38.0f));

    const bool have_custom_image =
        ensure_fallback_bitmap_locked(params.fallback_image_path);
    if (have_custom_image) {
        const D2D1_SIZE_U image_size = fallback_bitmap_->GetPixelSize();
        if (image_size.width > 0 && image_size.height > 0) {
            const float source_aspect =
                static_cast<float>(image_size.width) /
                static_cast<float>(image_size.height);
            const float destination_aspect = width / height;
            float draw_width = width;
            float draw_height = height;
            if (source_aspect > destination_aspect) {
                draw_width = draw_height * source_aspect;
            } else {
                draw_height = draw_width / source_aspect;
            }
            const float left = bounds.left + (width - draw_width) * 0.5f;
            const float top = bounds.top + (height - draw_height) * 0.5f;
            const D2D1_RECT_F cover_destination = D2D1::RectF(
                left, top, left + draw_width, top + draw_height);
            // Ajuste "cover": la imagen sobresale de content; sin clip se
            // derrama hasta el borde del swap chain (las demas ramas dibujan
            // dentro de content).
            context->PushAxisAlignedClip(
                &bounds,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            context->DrawBitmap(
                fallback_bitmap_.Get(),
                &cover_destination,
                alpha,
                D2D1_INTERPOLATION_MODE_LINEAR,
                nullptr);
            context->PopAxisAlignedClip();

            border_brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.30f));
            border_brush_->SetOpacity(alpha);
            context->FillRectangle(
                D2D1::RectF(
                    bounds.left, bounds.top,
                    bounds.right, bounds.top + title_bar_height),
                border_brush_.Get());
        } else {
            border_brush_->SetColor(vice_night());
            border_brush_->SetOpacity(alpha);
            context->FillRectangle(bounds, border_brush_.Get());
        }
    } else {
        border_brush_->SetColor(vice_night());
        border_brush_->SetOpacity(alpha);
        context->FillRectangle(bounds, border_brush_.Get());

        border_brush_->SetColor(vice_magenta());
        border_brush_->SetOpacity(alpha);
        const float outline_inset = (std::min)(
            1.0f,
            (std::max)(
                0.0f,
                (std::min)(width, height) * 0.5f - 0.5f));
        context->DrawRectangle(
            D2D1::RectF(
                bounds.left + outline_inset,
                bounds.top + outline_inset,
                bounds.right - outline_inset,
                bounds.bottom - outline_inset),
            border_brush_.Get(),
            2.0f);

        border_brush_->SetColor(D2D1::ColorF(1.0f, 0.71f, 0.28f, 0.95f));
        border_brush_->SetOpacity(alpha);
        context->DrawLine(
            D2D1::Point2F(bounds.left + 1.0f, bounds.top + title_bar_height),
            D2D1::Point2F(bounds.right - 1.0f, bounds.top + title_bar_height),
            border_brush_.Get(),
            1.0f);

        const float image_padding_x =
            (std::min)(10.0f, (std::max)(1.0f, width * 0.08f));
        const float image_gap_y =
            (std::min)(6.0f, (std::max)(1.0f, height * 0.04f));
        const D2D1_RECT_F image_area = D2D1::RectF(
            bounds.left + image_padding_x,
            bounds.top + title_bar_height + image_gap_y,
            bounds.right - image_padding_x,
            bounds.bottom - label_height - image_gap_y);
        if (image_area.right > image_area.left &&
            image_area.bottom > image_area.top) {
            const float available_edge = (std::min)(
                image_area.right - image_area.left,
                image_area.bottom - image_area.top);
            const float icon_size = (std::min)(
                available_edge,
                (std::max)(12.0f, available_edge * 0.55f));
            const float icon_left =
                (image_area.left + image_area.right - icon_size) * 0.5f;
            const float icon_top =
                (image_area.top + image_area.bottom - icon_size) * 0.5f;
            const float pane_gap = (std::min)(
                icon_size * 0.25f,
                (std::max)(1.0f, icon_size * 0.08f));
            const float pane_size = (icon_size - pane_gap) * 0.5f;
            // Cuatro paneles del glifo en los neones del atardecer Vice.
            const D2D1_COLOR_F pane_colors[] = {
                D2D1::ColorF(1.0f, 0.176f, 0.471f, 1.0f),
                D2D1::ColorF(1.0f, 0.478f, 0.184f, 1.0f),
                D2D1::ColorF(1.0f, 0.710f, 0.278f, 1.0f),
                D2D1::ColorF(0.207f, 0.878f, 0.824f, 1.0f),
            };
            for (int row = 0; row < 2; ++row) {
                for (int column = 0; column < 2; ++column) {
                    const int index = row * 2 + column;
                    const float left =
                        icon_left + column * (pane_size + pane_gap);
                    const float top =
                        icon_top + row * (pane_size + pane_gap);
                    border_brush_->SetColor(pane_colors[index]);
                    border_brush_->SetOpacity(alpha);
                    context->FillRectangle(
                        D2D1::RectF(
                            left, top, left + pane_size, top + pane_size),
                        border_brush_.Get());
                }
            }
        }
    }

    std::wstring label = params.fallback_name.empty()
        ? params.name
        : params.fallback_name;
    if (label.empty()) label = L"Programa";
    if (label.size() > 36) {
        size_t label_keep = 35;
        // No cortar por la mitad un par sustituto UTF-16 (glifo roto).
        if (label_keep > 0 &&
            (label[label_keep - 1] & 0xFC00) == 0xD800) {
            --label_keep;
        }
        label = label.substr(0, label_keep) + L"\x2026";
    }
    const float label_padding_x =
        (std::min)(8.0f, (std::max)(0.5f, width * 0.08f));
    const D2D1_RECT_F label_rect = D2D1::RectF(
        bounds.left + label_padding_x,
        bounds.bottom - label_height,
        bounds.right - label_padding_x,
        bounds.bottom);
    border_brush_->SetColor(D2D1::ColorF(0.03f, 0.01f, 0.07f, 0.62f));
    border_brush_->SetOpacity(alpha);
    context->FillRectangle(label_rect, border_brush_.Get());
    draw_text_with_shadow_locked(
        label,
        label_rect,
        alpha,
        DWRITE_TEXT_ALIGNMENT_CENTER);
}

bool ThumbnailRenderer::render(
    ID3D11Texture2D* source,
    const ThumbnailRenderParams& params,
    const FrameIdentity* frame_identity,
    ID3D11Query* completion_query,
    bool* query_submitted) {
    if (query_submitted) *query_submitted = false;
    if (!valid()) return false;
    present_deferred_ = false;

    {
        std::lock_guard<std::mutex> context_lock(
            graphics_->context_mutex());
        if (!ensure_device_resources_locked()) return false;
    }

    std::wstring display_name;
    if (params.show_name) {
        display_name = params.name;
        if (display_name.size() > 28) {
            size_t name_keep = 27;
            // No cortar por la mitad un par sustituto UTF-16 (glifo roto).
            if (name_keep > 0 &&
                (display_name[name_keep - 1] & 0xFC00) == 0xD800) {
                --name_keep;
            }
            display_name.resize(name_keep);
            display_name += L"\x2026";
        }
    }

    RECT client{};
    if (!GetClientRect(hwnd_, &client)) return false;
    const UINT client_width = static_cast<UINT>(
        (std::max)(1L, client.right - client.left));
    const UINT client_height = static_cast<UINT>(
        (std::max)(1L, client.bottom - client.top));
    if (client_width != client_width_ ||
        client_height != client_height_ ||
        !target_bitmap_) {
        if (!resize(client_width, client_height)) return false;
    }

    HRESULT draw_hr = S_OK;
    HRESULT present_hr = S_OK;
    try {
        std::lock_guard<std::mutex> context_lock(graphics_->context_mutex());
        auto* context = graphics_->d2d_context();
        if (!context || !target_bitmap_) return false;
        if (source) {
            if (!ensure_source_bitmap_locked(source, frame_identity)) {
                return false;
            }
            fallback_bitmap_.Reset();
            fallback_load_attempted_ = false;
        }

        constexpr float alpha = 1.0f;
        context->SetTarget(target_bitmap_.Get());
        const float render_scale_x =
            static_cast<float>(width_) /
            static_cast<float>(client_width_);
        const float render_scale_y =
            static_cast<float>(height_) /
            static_cast<float>(client_height_);
        context->SetTransform(D2D1::Matrix3x2F::Scale(
            render_scale_x, render_scale_y));
        context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        GpuReadScope gpu_read_scope(
            graphics_->immediate_context(),
            completion_query,
            query_submitted);
        context->BeginDraw();
        DrawScope draw_scope(context);
        context->Clear(D2D1::ColorF(0, 0, 0, 0));

        const RECT content = params.content_rect_client;
        const bool have_source_frame =
            active_source_bitmap_locked() &&
            source_width_ > 0 &&
            source_height_ > 0;
        if (have_source_frame && positive_rect(content)) {
            const float content_width =
                static_cast<float>(content.right - content.left);
            const float content_height =
                static_cast<float>(content.bottom - content.top);
            const float source_aspect =
                static_cast<float>(source_width_) /
                static_cast<float>(source_height_);
            const float destination_aspect = content_width / content_height;
            float draw_width = content_width;
            float draw_height = content_height;
            if (source_aspect > destination_aspect) {
                draw_height = draw_width / source_aspect;
            } else {
                draw_width = draw_height * source_aspect;
            }
            const float left =
                static_cast<float>(content.left) +
                (content_width - draw_width) * 0.5f;
            const float top =
                static_cast<float>(content.top) +
                (content_height - draw_height) * 0.5f;
            const D2D1_RECT_F destination = D2D1::RectF(
                left, top, left + draw_width, top + draw_height);
            context->DrawBitmap(
                active_source_bitmap_locked(),
                &destination,
                alpha,
                D2D1_INTERPOLATION_MODE_LINEAR,
                nullptr);
            gpu_read_scope.mark_used();
            // Efecto Vice (GTA VI): barrido CRT + viñeta sobre la señal viva.
            if (border_brush_) {
                draw_vice_overlay(
                    context,
                    border_brush_.Get(),
                    to_rect_f(content),
                    alpha);
            }
        } else if (positive_rect(content)) {
            draw_placeholder_locked(content, params, alpha);
        }

        if (positive_rect(content)) {
            const float half_min = (std::min)(
                (content.right - content.left) * 0.5f,
                (content.bottom - content.top) * 0.5f);
            const float requested_border_inset = params.show_border
                ? static_cast<float>(
                      (std::max)(0, params.border_thickness)) + 1.0f
                : 0.0f;
            const float inset = (std::min)(
                requested_border_inset,
                (std::max)(0.0f, half_min - 0.5f));
            const D2D1_RECT_F outline = D2D1::RectF(
                content.left + inset,
                content.top + inset,
                content.right - inset,
                content.bottom - inset);

            if (params.show_frame && params.frame_thickness > 0) {
                const float thickness =
                    static_cast<float>(params.frame_thickness);
                border_brush_->SetColor(argb_to_d2d(params.frame_color));
                border_brush_->SetOpacity(alpha);
                const D2D1_RECT_F frame = D2D1::RectF(
                    outline.left - thickness * 0.5f,
                    outline.top - thickness * 0.5f,
                    outline.right + thickness * 0.5f,
                    outline.bottom + thickness * 0.5f);
                // Halo de neón (edición Vice): bloom del propio color del
                // marco en tres pasadas crecientes antes del trazo nítido.
                const bool brackets =
                    params.frame_style ==
                        ThumbnailFrameStyle::CornerBrackets;
                for (int pass = 0; pass < 3; ++pass) {
                    const float grow = thickness * (0.8f + 1.1f * pass);
                    const D2D1_RECT_F halo = D2D1::RectF(
                        frame.left - grow, frame.top - grow,
                        frame.right + grow, frame.bottom + grow);
                    border_brush_->SetOpacity(
                        alpha * (0.08f + 0.07f * pass));
                    if (brackets) {
                        context->DrawRectangle(
                            halo, border_brush_.Get(),
                            thickness + 2.0f * pass);
                    } else {
                        context->DrawRoundedRectangle(
                            D2D1::RoundedRect(
                                halo, 8.0f + grow, 8.0f + grow),
                            border_brush_.Get(),
                            thickness + 2.0f * pass);
                    }
                }
                border_brush_->SetOpacity(alpha);
                if (params.frame_style ==
                    ThumbnailFrameStyle::CornerBrackets) {
                    const float length = (std::clamp)(
                        (std::min)(frame.right - frame.left,
                                   frame.bottom - frame.top) * 0.18f,
                        10.0f, 36.0f);
                    const D2D1_POINT_2F points[][2] = {
                        {{frame.left, frame.top + length}, {frame.left, frame.top}},
                        {{frame.left, frame.top}, {frame.left + length, frame.top}},
                        {{frame.right - length, frame.top}, {frame.right, frame.top}},
                        {{frame.right, frame.top}, {frame.right, frame.top + length}},
                        {{frame.left, frame.bottom - length}, {frame.left, frame.bottom}},
                        {{frame.left, frame.bottom}, {frame.left + length, frame.bottom}},
                        {{frame.right - length, frame.bottom}, {frame.right, frame.bottom}},
                        {{frame.right, frame.bottom}, {frame.right, frame.bottom - length}},
                    };
                    for (const auto& segment : points) {
                        context->DrawLine(
                            segment[0], segment[1],
                            border_brush_.Get(), thickness);
                    }
                } else if (params.frame_style ==
                           ThumbnailFrameStyle::Studio) {
                    context->DrawRoundedRectangle(
                        D2D1::RoundedRect(frame, 8.0f, 8.0f),
                        border_brush_.Get(), thickness);
                    const float rail = (std::min)(
                        5.0f, (std::max)(2.0f, thickness + 1.0f));
                    context->FillRectangle(
                        D2D1::RectF(
                            frame.left + 12.0f,
                            frame.top - rail * 0.5f,
                            frame.right - 12.0f,
                            frame.top + rail * 0.5f),
                        border_brush_.Get());
                    border_brush_->SetOpacity(alpha * 0.55f);
                    context->DrawLine(
                        D2D1::Point2F(frame.left + 16.0f, frame.bottom - 7.0f),
                        D2D1::Point2F(frame.left + 42.0f, frame.bottom - 7.0f),
                        border_brush_.Get(), 2.0f);
                } else {
                    context->DrawRectangle(
                        frame, border_brush_.Get(), thickness);
                }
            }

            if (params.show_border && params.border_thickness > 0) {
                border_brush_->SetColor(argb_to_d2d(params.border_color));
                border_brush_->SetOpacity(alpha);
                context->DrawRectangle(
                    outline,
                    border_brush_.Get(),
                    static_cast<float>(params.border_thickness));
            }

            if (params.selected) {
                // Selección Vice: anillo de neón magenta→naranja cuyo brillo
                // respira (el TID_SELECTION_GLOW de ThumbnailWindow pide los
                // repintados Overlay que animan este pulso).
                const float pulse = vice_pulse(GetTickCount64());
                border_brush_->SetColor(mix_color(
                    vice_magenta(), vice_orange(), pulse));
                const D2D1_RECT_F ring = D2D1::RectF(
                    outline.left - 4.0f, outline.top - 4.0f,
                    outline.right + 4.0f, outline.bottom + 4.0f);
                border_brush_->SetOpacity(
                    alpha * (0.10f + 0.16f * pulse));
                context->DrawRoundedRectangle(
                    D2D1::RoundedRect(ring, 10.0f, 10.0f),
                    border_brush_.Get(),
                    5.0f);
                border_brush_->SetOpacity(
                    alpha * (0.55f + 0.45f * pulse));
                context->DrawRoundedRectangle(
                    D2D1::RoundedRect(ring, 10.0f, 10.0f),
                    border_brush_.Get(),
                    2.0f);
                border_brush_->SetOpacity(alpha);
                context->DrawRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(
                            outline.left - 1.0f, outline.top - 1.0f,
                            outline.right + 1.0f, outline.bottom + 1.0f),
                        8.0f, 8.0f),
                    border_brush_.Get(),
                    1.5f);
            }
        }

        if (params.show_close && positive_rect(params.close_rect)) {
            const D2D1_RECT_F close = to_rect_f(params.close_rect);
            const float close_inset = (std::min)(
                4.0f,
                (std::max)(
                    0.0f,
                    (std::min)(close.right - close.left,
                               close.bottom - close.top) * 0.5f - 0.25f));
            // Cierre Vice: placa circular de noche + X con halo magenta.
            const float close_cx = (close.left + close.right) * 0.5f;
            const float close_cy = (close.top + close.bottom) * 0.5f;
            const float close_radius =
                (close.right - close.left) * 0.5f;
            if (close_radius > 0.0f) {
                border_brush_->SetColor(D2D1::ColorF(
                    0.04f, 0.02f, 0.09f, 0.88f));
                border_brush_->SetOpacity(alpha);
                context->FillEllipse(
                    D2D1::Ellipse(
                        D2D1::Point2F(close_cx, close_cy),
                        close_radius, close_radius),
                    border_brush_.Get());
            }
            const D2D1_POINT_2F close_a = D2D1::Point2F(
                close.left + close_inset, close.top + close_inset);
            const D2D1_POINT_2F close_b = D2D1::Point2F(
                close.right - close_inset, close.bottom - close_inset);
            const D2D1_POINT_2F close_c = D2D1::Point2F(
                close.right - close_inset, close.top + close_inset);
            const D2D1_POINT_2F close_d = D2D1::Point2F(
                close.left + close_inset, close.bottom - close_inset);
            border_brush_->SetColor(vice_magenta());
            border_brush_->SetOpacity(alpha * 0.55f);
            context->DrawLine(close_a, close_b, border_brush_.Get(), 4.2f);
            context->DrawLine(close_c, close_d, border_brush_.Get(), 4.2f);
            close_brush_->SetOpacity(alpha);
            context->DrawLine(close_a, close_b, close_brush_.Get(), 1.8f);
            context->DrawLine(close_c, close_d, close_brush_.Get(), 1.8f);
        }

        if (have_source_frame && params.show_name &&
            positive_rect(params.name_rect)) {
            D2D1_RECT_F rect = to_rect_f(params.name_rect);
            rect.left += 6.0f;
            rect.right = (std::max)(rect.left, rect.right - 6.0f);
            draw_text_with_shadow_locked(
                display_name,
                rect,
                alpha,
                DWRITE_TEXT_ALIGNMENT_LEADING);
        }

        if (params.show_ram && !params.ram.empty() &&
            positive_rect(params.ram_rect)) {
            draw_text_with_shadow_locked(
                params.ram,
                to_rect_f(params.ram_rect),
                alpha,
                DWRITE_TEXT_ALIGNMENT_LEADING);
        }

        draw_hr = context->EndDraw();
        draw_scope.complete();
        gpu_read_scope.complete();
        context->SetTarget(nullptr);
        if (draw_hr == D2DERR_RECREATE_TARGET) {
            release_device_resources_locked();
        }
    } catch (...) {
        return false;
    }

    if (draw_hr == D2DERR_RECREATE_TARGET) {
        return false;
    }
    if (FAILED(draw_hr)) {
        graphics_->report_device_error(draw_hr);
        return false;
    }
    {
        std::lock_guard<std::mutex> context_lock(
            graphics_->context_mutex());
        present_hr = swap_chain_->Present(
            0, DXGI_PRESENT_DO_NOT_WAIT);
    }
    if (present_hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        present_deferred_ = true;
        return true;
    }
    if (present_hr == DXGI_STATUS_OCCLUDED) {
        has_presented_content_ = true;
        return true;
    }
    if (FAILED(present_hr)) {
        graphics_->report_device_error(present_hr);
        return false;
    }
    has_presented_content_ = true;
    return true;
}

bool ThumbnailRenderer::retry_present() {
    if (!valid() || !target_bitmap_) return false;
    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> context_lock(
            graphics_->context_mutex());
        hr = swap_chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    }
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        present_deferred_ = true;
        return true;
    }
    present_deferred_ = false;
    if (hr == DXGI_STATUS_OCCLUDED) {
        has_presented_content_ = true;
        return true;
    }
    if (FAILED(hr)) {
        graphics_->report_device_error(hr);
        return false;
    }
    has_presented_content_ = true;
    return true;
}

}
