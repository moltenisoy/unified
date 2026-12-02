#include "GraphicsDevice.h"
#include <dcomp.h>
#include <dxgi1_2.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <array>
#include <mutex>
#include <utility>

namespace stage {

namespace {

// 0x887A0068 (Windows 8+): GPU retirada fisicamente o driver actualizado.
// El SDK con el que compila este proyecto no declara la constante.
#ifndef DXGI_ERROR_DEVICE_EVICTED
#define DXGI_ERROR_DEVICE_EVICTED ((HRESULT)0x887A0068L)
#endif

bool is_device_lost_hresult(HRESULT hr) {
    return hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG ||
           hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR ||
           hr == DXGI_ERROR_DEVICE_EVICTED;
}

// Marca la ventana de la parada global: mientras vive, los accesores crudos
// de GraphicsDevice assertan en debug si otro hilo los consulta.
class StopTheWorldScope {
public:
    explicit StopTheWorldScope(std::atomic<bool>& flag) : flag_(flag) {
        flag_.store(true, std::memory_order_release);
    }
    ~StopTheWorldScope() { flag_.store(false, std::memory_order_release); }

    StopTheWorldScope(const StopTheWorldScope&) = delete;
    StopTheWorldScope& operator=(const StopTheWorldScope&) = delete;

private:
    std::atomic<bool>& flag_;
};

}

GraphicsDevice::~GraphicsDevice() {
    shutdown();
}

bool GraphicsDevice::initialize() {
    StopTheWorldScope stop_the_world(stop_the_world_);
    std::scoped_lock lock(state_mutex_, context_mutex_);
    if (d3d_device_ && immediate_context_ && dxgi_device_ && dxgi_factory_ &&
        d2d_factory_ && d2d_device_ && d2d_context_ && dwrite_factory_ &&
        dcomp_device_ && winrt_device_ && !device_lost_) {
        return true;
    }

    dcomp_device_.Reset();
    dwrite_factory_.Reset();
    d2d_context_.Reset();
    d2d_device_.Reset();
    d2d_factory_.Reset();
    dxgi_factory_.Reset();
    dxgi_device_.Reset();
    d3d_device_.Reset();
    immediate_context_.Reset();
    winrt_device_ = nullptr;
    device_lost_ = false;
    device_removed_reason_ = S_OK;

    constexpr std::array<D3D_FEATURE_LEVEL, 4> feature_levels{
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    auto create = [&](D3D_DRIVER_TYPE driver, UINT create_flags,
                      Microsoft::WRL::ComPtr<ID3D11Device>& device,
                      Microsoft::WRL::ComPtr<ID3D11DeviceContext>& context,
                      D3D_FEATURE_LEVEL& chosen_level) {
        device.Reset();
        context.Reset();
        chosen_level = D3D_FEATURE_LEVEL_10_0;
        return D3D11CreateDevice(
            nullptr,
            driver,
            nullptr,
            create_flags,
            feature_levels.data(),
            static_cast<UINT>(feature_levels.size()),
            D3D11_SDK_VERSION,
            device.GetAddressOf(),
            &chosen_level,
            context.GetAddressOf());
    };

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL feature_level{};
    HRESULT hr = create(D3D_DRIVER_TYPE_HARDWARE, flags, device, context,
                        feature_level);

#ifdef _DEBUG


    if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
        hr = create(D3D_DRIVER_TYPE_HARDWARE,
                    flags & ~D3D11_CREATE_DEVICE_DEBUG,
                    device, context, feature_level);
    }
#endif

    if (FAILED(hr)) {
        UINT warp_flags = flags;
#ifdef _DEBUG
        warp_flags &= ~D3D11_CREATE_DEVICE_DEBUG;
#endif
        hr = create(D3D_DRIVER_TYPE_WARP, warp_flags, device, context,
                    feature_level);
    }

    if (FAILED(hr) || !device || !context) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    hr = device.As(&dxgi_device);
    if (FAILED(hr) || !dxgi_device) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    hr = dxgi_device->GetAdapter(adapter.GetAddressOf());
    if (FAILED(hr) || !adapter) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgi_factory;
    hr = adapter->GetParent(IID_PPV_ARGS(dxgi_factory.GetAddressOf()));
    if (FAILED(hr) || !dxgi_factory) {
        return false;
    }

    D2D1_FACTORY_OPTIONS d2d_options{};
#ifdef _DEBUG
    d2d_options.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2d_factory;
    hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_MULTI_THREADED,
        __uuidof(ID2D1Factory1),
        &d2d_options,
        reinterpret_cast<void**>(d2d_factory.GetAddressOf()));
    if (FAILED(hr) || !d2d_factory) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID2D1Device> d2d_device;
    hr = d2d_factory->CreateDevice(dxgi_device.Get(),
                                   d2d_device.GetAddressOf());
    if (FAILED(hr) || !d2d_device) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2d_context;
    hr = d2d_device->CreateDeviceContext(
        D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2d_context.GetAddressOf());
    if (FAILED(hr) || !d2d_context) {
        return false;
    }
    d2d_context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    d2d_context->SetDpi(96.0f, 96.0f);
    d2d_context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_factory;
    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite_factory.GetAddressOf()));
    if (FAILED(hr) || !dwrite_factory) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDCompositionDevice> dcomp_device;
    hr = DCompositionCreateDevice(
        dxgi_device.Get(),
        __uuidof(IDCompositionDevice),
        reinterpret_cast<void**>(dcomp_device.GetAddressOf()));
    if (FAILED(hr) || !dcomp_device) {
        return false;
    }

    Microsoft::WRL::ComPtr<IInspectable> inspectable;
    hr = CreateDirect3D11DeviceFromDXGIDevice(
        dxgi_device.Get(), inspectable.GetAddressOf());
    if (FAILED(hr) || !inspectable) {
        return false;
    }

    d3d_device_ = std::move(device);
    immediate_context_ = std::move(context);
    dxgi_device_ = std::move(dxgi_device);
    dxgi_factory_ = std::move(dxgi_factory);
    d2d_factory_ = std::move(d2d_factory);
    d2d_device_ = std::move(d2d_device);
    d2d_context_ = std::move(d2d_context);
    dwrite_factory_ = std::move(dwrite_factory);
    dcomp_device_ = std::move(dcomp_device);
    winrt_device_ = {
        inspectable.Detach(), winrt::take_ownership_from_abi
    };
    ++generation_;
    return true;
}

void GraphicsDevice::shutdown() {
    StopTheWorldScope stop_the_world(stop_the_world_);
    std::scoped_lock lock(state_mutex_, context_mutex_);
    if (d2d_context_) d2d_context_->SetTarget(nullptr);
    if (immediate_context_) immediate_context_->Flush();
    winrt_device_ = nullptr;
    dcomp_device_.Reset();
    dwrite_factory_.Reset();
    d2d_context_.Reset();
    d2d_device_.Reset();
    d2d_factory_.Reset();
    dxgi_factory_.Reset();
    dxgi_device_.Reset();
    immediate_context_.Reset();
    d3d_device_.Reset();
    device_lost_ = false;
    device_removed_reason_ = S_OK;
}

bool GraphicsDevice::valid() const {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    return d3d_device_ && immediate_context_ && dxgi_device_ && dxgi_factory_ &&
           d2d_factory_ && d2d_device_ && d2d_context_ && dwrite_factory_ &&
           dcomp_device_ && winrt_device_ && !device_lost_;
}

void GraphicsDevice::mark_device_lost_locked(HRESULT hr) const {
    if (!device_lost_) {
        device_lost_ = true;
        device_removed_reason_ = hr;
    }
}

bool GraphicsDevice::device_lost() const {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (device_lost_) return true;
    if (!d3d_device_) return false;

    const HRESULT reason = d3d_device_->GetDeviceRemovedReason();
    if (FAILED(reason)) {
        mark_device_lost_locked(reason);
    }
    return device_lost_;
}

HRESULT GraphicsDevice::device_removed_reason() const {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (device_lost_) return device_removed_reason_;
    if (!d3d_device_) return E_FAIL;
    return d3d_device_->GetDeviceRemovedReason();
}

uint64_t GraphicsDevice::generation() const {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    return generation_;
}

bool GraphicsDevice::commit_composition() {
    IDCompositionDevice* device = nullptr;
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (device_lost_ || !dcomp_device_) return false;
        device = dcomp_device_.Get();
        device->AddRef();
    }
    const HRESULT hr = device->Commit();
    device->Release();
    if (FAILED(hr)) {
        report_device_error(hr);
        return false;
    }
    return true;
}

bool GraphicsDevice::report_device_error(HRESULT hr) {
    if (!is_device_lost_hresult(hr)) return false;
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    mark_device_lost_locked(hr);
    return true;
}

}
