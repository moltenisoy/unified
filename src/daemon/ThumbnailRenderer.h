#pragma once

#include "FrameMailboxModel.h"
#include "common/Config.h"

#include <windows.h>
#include <d3d11.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace stage {

class GraphicsDevice;

struct ThumbnailRenderParams {
    RECT content_rect_client{};
    RECT close_rect{};
    RECT name_rect{};
    RECT ram_rect{};

    bool show_border = false;
    int border_thickness = 0;
    uint32_t border_color = 0;

    bool show_frame = false;
    int frame_thickness = 0;
    uint32_t frame_color = 0;
    ThumbnailFrameStyle frame_style = ThumbnailFrameStyle::Minimal;

    bool show_name = false;
    std::wstring name;
    std::wstring fallback_name;
    std::wstring fallback_image_path;

    bool show_ram = false;
    std::wstring ram;

    bool show_close = false;
    bool selected = false;
};

class ThumbnailRenderer {
public:
    ThumbnailRenderer() = default;
    ~ThumbnailRenderer();

    ThumbnailRenderer(const ThumbnailRenderer&) = delete;
    ThumbnailRenderer& operator=(const ThumbnailRenderer&) = delete;
    ThumbnailRenderer(ThumbnailRenderer&&) = delete;
    ThumbnailRenderer& operator=(ThumbnailRenderer&&) = delete;


    bool initialize(HWND hwnd,
                    std::shared_ptr<GraphicsDevice> graphics,
                    int render_scale_percent = 100);
    void shutdown();
    bool resize(UINT width, UINT height, bool commit = true);
    bool reserve_backbuffer(
        UINT width,
        UINT height,
        bool commit = false);
    bool set_visual_size(
        UINT width,
        UINT height,
        bool commit = false,
        bool* changed = nullptr);
    bool set_opacity(
        float opacity,
        bool commit = false,
        bool* changed = nullptr);
    bool set_carousel_perspective(
        float position,
        bool commit = false,
        bool* changed = nullptr);
    bool retry_present();
    bool set_render_scale(int render_scale_percent);
    void clear_source_cache();


    bool render(ID3D11Texture2D* source,
                const ThumbnailRenderParams& params,
                const FrameIdentity* frame_identity = nullptr,
                ID3D11Query* completion_query = nullptr,
                bool* query_submitted = nullptr);

    bool valid() const;
    bool present_deferred() const { return present_deferred_; }
    bool has_presented_content() const {
        return has_presented_content_;
    }
    UINT source_width() const { return source_width_; }
    UINT source_height() const { return source_height_; }

private:
    bool create_swap_chain_and_visual();
    bool update_visual_scale(bool commit);
    bool update_carousel_perspective(bool commit);
    bool create_target_bitmap_locked();
    bool ensure_device_resources_locked();
    bool ensure_source_bitmap_locked(
        ID3D11Texture2D* source,
        const FrameIdentity* frame_identity);
    bool ensure_fallback_bitmap_locked(const std::wstring& path);
    bool create_device_resources_locked();
    void release_target_locked();
    void release_device_resources_locked();
    void draw_text_with_shadow_locked(
        const std::wstring& text,
        const D2D1_RECT_F& rect,
        float alpha,
        DWRITE_TEXT_ALIGNMENT alignment);
    void draw_placeholder_locked(
        const RECT& content,
        const ThumbnailRenderParams& params,
        float alpha);

    struct SourceBitmapEntry {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        uint64_t capture_epoch = 0;
        uint64_t graphics_generation = 0;
        size_t slot_index = 0;
        UINT width = 0;
        UINT height = 0;
    };

    ID2D1Bitmap1* active_source_bitmap_locked() const;

    HWND hwnd_ = nullptr;
    std::shared_ptr<GraphicsDevice> graphics_;
    uint64_t graphics_generation_ = 0;
    UINT client_width_ = 0;
    UINT client_height_ = 0;
    UINT width_ = 0;
    UINT height_ = 0;
    int render_scale_percent_ = 100;
    float visual_opacity_ = 1.0f;
    float carousel_perspective_position_ = 0.0f;
    bool present_deferred_ = false;
    bool has_presented_content_ = false;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> composition_target_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> root_visual_;
    Microsoft::WRL::ComPtr<IDCompositionScaleTransform> scale_transform_;
    Microsoft::WRL::ComPtr<IDCompositionRectangleClip> rectangle_clip_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> effect_group_;
    Microsoft::WRL::ComPtr<IDCompositionRotateTransform3D>
        carousel_rotate_transform_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> target_bitmap_;
    std::vector<SourceBitmapEntry> source_bitmaps_;
    size_t active_source_bitmap_ = static_cast<size_t>(-1);
    uint64_t source_cache_epoch_ = 0;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_factory_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> fallback_bitmap_;
    std::wstring fallback_image_path_;
    bool fallback_load_attempted_ = false;
    UINT source_width_ = 0;
    UINT source_height_ = 0;

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> border_brush_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> text_brush_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> close_brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> text_format_;

    bool initialized_ = false;
};

}
