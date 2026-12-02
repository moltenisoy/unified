#include "ThumbnailRenderer.h"

#include "GraphicsDevice.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <utility>

namespace stage {

namespace {

int normalize_render_scale_percent(int value) {
    switch (value) {
    case 50:
    case 75:
    case 100:
        return value;
    default:
        return 100;
    }
}

}

ThumbnailRenderer::~ThumbnailRenderer() {
    shutdown();
}

bool ThumbnailRenderer::initialize(
    HWND hwnd,
    std::shared_ptr<GraphicsDevice> graphics,
    int render_scale_percent) {
    shutdown();
    if (!hwnd || !IsWindow(hwnd) || !graphics || !graphics->valid()) {
        return false;
    }

    hwnd_ = hwnd;
    graphics_ = std::move(graphics);
    graphics_generation_ = graphics_->generation();
    render_scale_percent_ = normalize_render_scale_percent(render_scale_percent);

    RECT client{};
    if (!GetClientRect(hwnd_, &client)) {
        shutdown();
        return false;
    }
    client_width_ =
        static_cast<UINT>((std::max)(1L, client.right - client.left));
    client_height_ =
        static_cast<UINT>((std::max)(1L, client.bottom - client.top));
    width_ = (std::max)(
        1u, static_cast<UINT>(MulDiv(
            static_cast<int>(client_width_),
            render_scale_percent_, 100)));
    height_ = (std::max)(
        1u, static_cast<UINT>(MulDiv(
            static_cast<int>(client_height_),
            render_scale_percent_, 100)));

    if (!create_swap_chain_and_visual()) {
        shutdown();
        return false;
    }

    initialized_ = true;
    return true;
}

bool ThumbnailRenderer::create_swap_chain_and_visual() {
    auto* dxgi_factory = graphics_->dxgi_factory();
    auto* d3d_device = graphics_->d3d_device();
    auto* dcomp_device = graphics_->dcomp_device();
    if (!dxgi_factory || !d3d_device || !dcomp_device) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = 0;

    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> context_lock(
            graphics_->context_mutex());
        hr = dxgi_factory->CreateSwapChainForComposition(
            d3d_device, &desc, nullptr,
            swap_chain_.GetAddressOf());
    }
    if (FAILED(hr) || !swap_chain_) {
        return false;
    }

    hr = dcomp_device->CreateTargetForHwnd(
        hwnd_, TRUE, composition_target_.GetAddressOf());
    if (FAILED(hr) || !composition_target_) {
        return false;
    }

    hr = dcomp_device->CreateVisual(root_visual_.GetAddressOf());
    if (FAILED(hr) || !root_visual_) {
        return false;
    }
    hr = dcomp_device->CreateScaleTransform(
        scale_transform_.GetAddressOf());
    if (FAILED(hr) || !scale_transform_) {
        return false;
    }
    hr = dcomp_device->CreateRectangleClip(
        rectangle_clip_.GetAddressOf());
    if (FAILED(hr) || !rectangle_clip_) {
        return false;
    }
    hr = dcomp_device->CreateEffectGroup(effect_group_.GetAddressOf());
    if (FAILED(hr) || !effect_group_) {
        return false;
    }
    hr = dcomp_device->CreateRotateTransform3D(
        carousel_rotate_transform_.GetAddressOf());
    if (FAILED(hr) || !carousel_rotate_transform_) {
        return false;
    }
    hr = carousel_rotate_transform_->SetAxisX(0.0f);
    if (SUCCEEDED(hr)) hr = carousel_rotate_transform_->SetAxisY(1.0f);
    if (SUCCEEDED(hr)) hr = carousel_rotate_transform_->SetAxisZ(0.0f);
    if (SUCCEEDED(hr)) {
        hr = effect_group_->SetTransform3D(
            carousel_rotate_transform_.Get());
    }
    if (FAILED(hr)) return false;

    hr = root_visual_->SetContent(swap_chain_.Get());
    if (SUCCEEDED(hr)) {
        hr = composition_target_->SetRoot(root_visual_.Get());
    }
    if (FAILED(hr)) {
        return false;
    }
    hr = root_visual_->SetClip(rectangle_clip_.Get());
    if (FAILED(hr)) {
        return false;
    }
    hr = root_visual_->SetEffect(effect_group_.Get());
    if (FAILED(hr)) {
        return false;
    }
    if (!update_visual_scale(false)) {
        return false;
    }
    if (!update_carousel_perspective(false)) {
        return false;
    }
    if (!graphics_->commit_composition()) return false;

    std::lock_guard<std::mutex> context_lock(graphics_->context_mutex());
    return ensure_device_resources_locked();
}

bool ThumbnailRenderer::update_visual_scale(bool commit) {
    if (!graphics_ || !graphics_->dcomp_device() ||
        !root_visual_ || !scale_transform_ || !rectangle_clip_ ||
        width_ == 0 || height_ == 0 ||
        client_width_ == 0 || client_height_ == 0) {
        return false;
    }

    const float scale_x =
        static_cast<float>(client_width_) / static_cast<float>(width_);
    const float scale_y =
        static_cast<float>(client_height_) / static_cast<float>(height_);
    HRESULT hr = scale_transform_->SetScaleX(scale_x);
    if (SUCCEEDED(hr)) hr = scale_transform_->SetScaleY(scale_y);
    if (SUCCEEDED(hr)) {
        hr = root_visual_->SetTransform(scale_transform_.Get());
    }
    if (SUCCEEDED(hr)) {
        hr = rectangle_clip_->SetLeft(0.0f);
    }
    if (SUCCEEDED(hr)) {
        hr = rectangle_clip_->SetTop(0.0f);
    }
    if (SUCCEEDED(hr)) {
        hr = rectangle_clip_->SetRight(
            static_cast<float>(width_));
    }
    if (SUCCEEDED(hr)) {
        hr = rectangle_clip_->SetBottom(
            static_cast<float>(height_));
    }
    if (SUCCEEDED(hr) && commit) {
        hr = graphics_->dcomp_device()->Commit();
    }
    if (FAILED(hr)) {
        return false;
    }
    return true;
}

bool ThumbnailRenderer::update_carousel_perspective(bool commit) {
    if (!graphics_ || !graphics_->dcomp_device() ||
        !carousel_rotate_transform_ || client_width_ == 0 ||
        client_height_ == 0) {
        return false;
    }
    const float position = std::clamp(
        carousel_perspective_position_, -1.0f, 1.0f);
    const float angle = -position * 42.0f;
    HRESULT hr = carousel_rotate_transform_->SetCenterX(
        static_cast<float>(client_width_) * 0.5f);
    if (SUCCEEDED(hr)) {
        hr = carousel_rotate_transform_->SetCenterY(
            static_cast<float>(client_height_) * 0.5f);
    }
    if (SUCCEEDED(hr)) hr = carousel_rotate_transform_->SetCenterZ(0.0f);
    if (SUCCEEDED(hr)) hr = carousel_rotate_transform_->SetAngle(angle);
    if (SUCCEEDED(hr) && commit) {
        hr = graphics_->dcomp_device()->Commit();
    }
    if (FAILED(hr)) {
        graphics_->report_device_error(hr);
        return false;
    }
    return true;
}

bool ThumbnailRenderer::create_device_resources_locked() {
    auto* context = graphics_->d2d_context();
    auto* dwrite_factory = graphics_->dwrite_factory();
    if (!context || !dwrite_factory) {
        return false;
    }

    HRESULT hr = context->CreateSolidColorBrush(
        D2D1::ColorF(1, 1, 1, 1), border_brush_.GetAddressOf());
    if (SUCCEEDED(hr)) {
        hr = context->CreateSolidColorBrush(
            D2D1::ColorF(1, 1, 1, 1), text_brush_.GetAddressOf());
    }
    if (SUCCEEDED(hr)) {
        hr = context->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 0.25f, 0.25f, 1.0f),
            close_brush_.GetAddressOf());
    }
    if (FAILED(hr) || !border_brush_ || !text_brush_ || !close_brush_) {
        return false;
    }

    hr = dwrite_factory->CreateTextFormat(
        L"Segoe UI",
        nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        11.0f,
        L"es-ES",
        text_format_.GetAddressOf());
    if (FAILED(hr) || !text_format_) {
        return false;
    }
    hr = text_format_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (SUCCEEDED(hr)) {
        hr = text_format_->SetParagraphAlignment(
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (FAILED(hr)) {
        return false;
    }
    return true;
}

bool ThumbnailRenderer::create_target_bitmap_locked() {
    if (!swap_chain_ || !graphics_ || width_ == 0 || height_ == 0) {
        return false;
    }

    auto* context = graphics_->d2d_context();
    if (!context) return false;
    context->SetTarget(nullptr);
    target_bitmap_.Reset();

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    HRESULT hr = swap_chain_->GetBuffer(
        0, IID_PPV_ARGS(surface.GetAddressOf()));
    if (FAILED(hr) || !surface) {
        return false;
    }

    const D2D1_BITMAP_PROPERTIES1 properties =
        D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f);
    hr = context->CreateBitmapFromDxgiSurface(
        surface.Get(), &properties, target_bitmap_.GetAddressOf());
    if (FAILED(hr) || !target_bitmap_) {
        return false;
    }
    return true;
}

bool ThumbnailRenderer::ensure_device_resources_locked() {
    if (target_bitmap_ && border_brush_ && text_brush_ &&
        close_brush_ && text_format_) {
        return true;
    }
    release_device_resources_locked();
    if (!create_device_resources_locked() ||
        !create_target_bitmap_locked()) {
        release_device_resources_locked();
        return false;
    }
    return true;
}

bool ThumbnailRenderer::resize(
    UINT width,
    UINT height,
    bool commit) {
    if (!initialized_ || !graphics_ || !graphics_->valid() || !swap_chain_) {
        return false;
    }
    const UINT client_width = (std::max)(1u, width);
    const UINT client_height = (std::max)(1u, height);
    const UINT render_width = (std::max)(
        1u, static_cast<UINT>(MulDiv(
            static_cast<int>(client_width),
            render_scale_percent_, 100)));
    const UINT render_height = (std::max)(
        1u, static_cast<UINT>(MulDiv(
            static_cast<int>(client_height),
            render_scale_percent_, 100)));
    if (client_width == client_width_ &&
        client_height == client_height_ &&
        render_width == width_ && render_height == height_ &&
        target_bitmap_) {
        return true;
    }

    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> context_lock(graphics_->context_mutex());
        release_target_locked();
        hr = swap_chain_->ResizeBuffers(
            2, render_width, render_height,
            DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (SUCCEEDED(hr)) {
            client_width_ = client_width;
            client_height_ = client_height;
            width_ = render_width;
            height_ = render_height;
            if (!create_target_bitmap_locked()) hr = E_FAIL;
        }
    }
    if (FAILED(hr)) {
        graphics_->report_device_error(hr);
        return false;
    }
    has_presented_content_ = false;
    return update_visual_scale(commit);
}

bool ThumbnailRenderer::reserve_backbuffer(
    UINT width,
    UINT height,
    bool commit) {
    if (!initialized_ || !graphics_ || !graphics_->valid() || !swap_chain_) {
        return false;
    }
    const UINT render_width = (std::max)(
        1u, static_cast<UINT>(MulDiv(
            static_cast<int>((std::max)(1u, width)),
            render_scale_percent_, 100)));
    const UINT render_height = (std::max)(
        1u, static_cast<UINT>(MulDiv(
            static_cast<int>((std::max)(1u, height)),
            render_scale_percent_, 100)));
    if (render_width == width_ &&
        render_height == height_ &&
        target_bitmap_) {
        return true;
    }

    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> context_lock(graphics_->context_mutex());
        release_target_locked();
        hr = swap_chain_->ResizeBuffers(
            2, render_width, render_height,
            DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (SUCCEEDED(hr)) {
            width_ = render_width;
            height_ = render_height;
            if (!create_target_bitmap_locked()) hr = E_FAIL;
        }
    }
    if (FAILED(hr)) {
        graphics_->report_device_error(hr);
        return false;
    }
    has_presented_content_ = false;
    return update_visual_scale(commit);
}

bool ThumbnailRenderer::set_visual_size(
    UINT width,
    UINT height,
    bool commit,
    bool* changed) {
    if (changed) *changed = false;
    if (!initialized_ || !graphics_ || !graphics_->valid() ||
        !swap_chain_) {
        return false;
    }
    const UINT client_width = (std::max)(1u, width);
    const UINT client_height = (std::max)(1u, height);
    if (client_width == client_width_ &&
        client_height == client_height_) {
        return true;
    }
    const UINT previous_width = client_width_;
    const UINT previous_height = client_height_;
    client_width_ = client_width;
    client_height_ = client_height;
    if (!update_visual_scale(commit)) {
        // Rollback al estilo set_carousel_perspective: sin él, la escala
        // visual quedaría obsoleta de forma permanente para los tamaños
        // previos.
        client_width_ = previous_width;
        client_height_ = previous_height;
        update_visual_scale(false);
        return false;
    }
    if (changed) *changed = true;
    return true;
}

bool ThumbnailRenderer::set_opacity(
    float opacity,
    bool commit,
    bool* changed) {
    if (changed) *changed = false;
    if (!initialized_ || !graphics_ || !graphics_->valid() ||
        !effect_group_) {
        return false;
    }
    const float normalized = std::isfinite(opacity)
        ? std::clamp(opacity, 0.0f, 1.0f)
        : 1.0f;
    if (std::abs(normalized - visual_opacity_) < 0.0001f) {
        return true;
    }
    HRESULT hr = effect_group_->SetOpacity(normalized);
    const bool opacity_applied = SUCCEEDED(hr);
    if (opacity_applied && commit) {
        hr = graphics_->dcomp_device()->Commit();
    }
    if (FAILED(hr)) {
        graphics_->report_device_error(hr);
        if (opacity_applied) {
            // Rollback al estilo set_carousel_perspective/set_visual_size:
            // sin él, la opacidad del visual quedaría nueva mientras
            // visual_opacity_ conserva el valor viejo y una llamada
            // posterior con el mismo valor saldría por el early-return sin
            // reaplicar.
            effect_group_->SetOpacity(visual_opacity_);
        }
        return false;
    }
    visual_opacity_ = normalized;
    if (changed) *changed = true;
    return true;
}

bool ThumbnailRenderer::set_carousel_perspective(
    float position,
    bool commit,
    bool* changed) {
    if (changed) *changed = false;
    if (!initialized_ || !graphics_ || !graphics_->valid() ||
        !carousel_rotate_transform_) {
        return false;
    }
    const float normalized = std::isfinite(position)
        ? std::clamp(position, -1.0f, 1.0f)
        : 0.0f;
    if (std::abs(normalized - carousel_perspective_position_) < 0.0001f) {
        return true;
    }
    const float previous = carousel_perspective_position_;
    carousel_perspective_position_ = normalized;
    if (!update_carousel_perspective(commit)) {
        carousel_perspective_position_ = previous;
        update_carousel_perspective(false);
        return false;
    }
    if (changed) *changed = true;
    return true;
}

bool ThumbnailRenderer::set_render_scale(int render_scale_percent) {
    const int normalized = normalize_render_scale_percent(render_scale_percent);
    if (normalized == render_scale_percent_) return true;
    const int previous = render_scale_percent_;
    render_scale_percent_ = normalized;
    if (resize(client_width_, client_height_)) {
        return true;
    }
    render_scale_percent_ = previous;
    resize(client_width_, client_height_);
    return false;
}

void ThumbnailRenderer::release_target_locked() {
    if (graphics_ && graphics_->d2d_context()) {
        graphics_->d2d_context()->SetTarget(nullptr);
    }
    target_bitmap_.Reset();
    has_presented_content_ = false;
}

void ThumbnailRenderer::release_device_resources_locked() {
    release_target_locked();
    source_bitmaps_.clear();
    active_source_bitmap_ = static_cast<size_t>(-1);
    source_cache_epoch_ = 0;
    fallback_bitmap_.Reset();
    wic_factory_.Reset();
    fallback_image_path_.clear();
    fallback_load_attempted_ = false;
    source_width_ = 0;
    source_height_ = 0;
    text_format_.Reset();
    close_brush_.Reset();
    text_brush_.Reset();
    border_brush_.Reset();
}

void ThumbnailRenderer::clear_source_cache() {
    if (!graphics_) return;
    std::lock_guard<std::mutex> context_lock(
        graphics_->context_mutex());
    source_bitmaps_.clear();
    active_source_bitmap_ = static_cast<size_t>(-1);
    source_cache_epoch_ = 0;
    source_width_ = 0;
    source_height_ = 0;
}

void ThumbnailRenderer::shutdown() {
    if (graphics_) {
        {
            std::lock_guard<std::mutex> context_lock(
                graphics_->context_mutex());
            release_device_resources_locked();
        }
        HRESULT cleanup_hr = S_OK;
        auto remember_cleanup_error = [&cleanup_hr](HRESULT hr) {
            if (FAILED(hr) && SUCCEEDED(cleanup_hr)) cleanup_hr = hr;
        };
        if (composition_target_) {
            remember_cleanup_error(composition_target_->SetRoot(nullptr));
        }
        if (root_visual_) {
            remember_cleanup_error(root_visual_->SetContent(nullptr));
        }
        if (auto* dcomp_device = graphics_->dcomp_device()) {
            remember_cleanup_error(dcomp_device->Commit());
        }
        if (FAILED(cleanup_hr)) {
            graphics_->report_device_error(cleanup_hr);
        }
    }

    root_visual_.Reset();
    scale_transform_.Reset();
    rectangle_clip_.Reset();
    effect_group_.Reset();
    carousel_rotate_transform_.Reset();
    composition_target_.Reset();
    swap_chain_.Reset();
    graphics_.reset();
    hwnd_ = nullptr;
    graphics_generation_ = 0;
    client_width_ = 0;
    client_height_ = 0;
    width_ = 0;
    height_ = 0;
    render_scale_percent_ = 100;
    visual_opacity_ = 1.0f;
    present_deferred_ = false;
    has_presented_content_ = false;
    initialized_ = false;
}

bool ThumbnailRenderer::valid() const {
    return initialized_ && hwnd_ && graphics_ && graphics_->valid() &&
           graphics_->generation() == graphics_generation_ &&
           swap_chain_ && composition_target_ && root_visual_ &&
           scale_transform_ && rectangle_clip_ && effect_group_;
}

}
