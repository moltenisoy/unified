#pragma once

#include "common/Config.h"

#include <windows.h>

#include <memory>

namespace stage {

class GraphicsDevice;

class ImmersiveCarouselEvents {
public:
    virtual ~ImmersiveCarouselEvents() = default;
    virtual void on_immersive_activate(HWND source) = 0;
    virtual void on_immersive_device_lost() = 0;
};

class ImmersiveCarousel {
public:
    ImmersiveCarousel(
        HINSTANCE instance,
        HWND controller_window,
        std::shared_ptr<GraphicsDevice> graphics,
        ImmersiveCarouselEvents* events);
    ~ImmersiveCarousel();

    ImmersiveCarousel(const ImmersiveCarousel&) = delete;
    ImmersiveCarousel& operator=(const ImmersiveCarousel&) = delete;
    ImmersiveCarousel(ImmersiveCarousel&&) = delete;
    ImmersiveCarousel& operator=(ImmersiveCarousel&&) = delete;

    void set_config(const Config& config);
    bool show();
    void hide();
    void shutdown();
    bool visible() const;
    void navigate(int direction);
    void activate_selected();
    bool point_in_overlay(POINT point) const;
    void refresh_windows();
    void remove_source(HWND source, uint64_t owner_id = 0);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace stage
