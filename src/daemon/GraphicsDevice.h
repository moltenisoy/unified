
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <cstdint>
#include <mutex>
#include <atomic>
#include <cassert>

namespace stage {


class GraphicsDevice {
public:
    GraphicsDevice() = default;
    ~GraphicsDevice();

    GraphicsDevice(const GraphicsDevice&) = delete;
    GraphicsDevice& operator=(const GraphicsDevice&) = delete;
    GraphicsDevice(GraphicsDevice&&) = delete;
    GraphicsDevice& operator=(GraphicsDevice&&) = delete;

    bool initialize();
    void shutdown();

    bool valid() const;
    bool device_lost() const;
    HRESULT device_removed_reason() const;


    // Contrato stop-the-world: estos accesores devuelven punteros crudos sin
    // tomar state_mutex_ ni una referencia fuerte, de modo que solo son
    // seguros mientras ningun otro hilo pueda estar dentro de initialize() o
    // shutdown() (el protocolo de parada global del daemon los ampara). El
    // assert de debug dispara si se invocan durante una reconstruccion del
    // device; en release el contrato se mantiene sin coste.
    ID3D11Device* d3d_device() const {
        assert(!teardown_in_progress());
        return d3d_device_.Get();
    }
    ID3D11DeviceContext* immediate_context() const {
        assert(!teardown_in_progress());
        return immediate_context_.Get();
    }
    IDXGIFactory2* dxgi_factory() const {
        assert(!teardown_in_progress());
        return dxgi_factory_.Get();
    }
    ID2D1DeviceContext* d2d_context() const {
        assert(!teardown_in_progress());
        return d2d_context_.Get();
    }
    IDWriteFactory* dwrite_factory() const {
        assert(!teardown_in_progress());
        return dwrite_factory_.Get();
    }
    IDCompositionDevice* dcomp_device() const {
        assert(!teardown_in_progress());
        return dcomp_device_.Get();
    }
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice
        winrt_device() const {
        assert(!teardown_in_progress());
        return winrt_device_;
    }

    // Acceso seguro para usos futuros desde hilos ajenos a la parada global
    // (p.ej. el hilo WGC): devuelve una referencia fuerte tomada bajo
    // state_mutex_, de modo que el ComPtr mantiene la interfaz viva aunque
    // otro hilo llame a shutdown() despues.
    Microsoft::WRL::ComPtr<ID3D11Device> device_locked() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return d3d_device_;
    }

    std::mutex& context_mutex() { return context_mutex_; }
    uint64_t generation() const;
    bool commit_composition();


    bool report_device_error(HRESULT hr);

private:
    void mark_device_lost_locked(HRESULT hr) const;

    // Tripwire de la parada global: true mientras initialize()/shutdown()
    // estan reconstruyendo o liberando las interfaces. Solo lectura barata
    // para los asserts de los accesores crudos.
    bool teardown_in_progress() const {
        return stop_the_world_.load(std::memory_order_acquire);
    }

    mutable std::atomic<bool> stop_the_world_{ false };
    mutable std::mutex state_mutex_;
    std::mutex context_mutex_;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate_context_;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device_;
    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgi_factory_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2d_factory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2d_device_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2d_context_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_factory_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcomp_device_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice
        winrt_device_{ nullptr };
    uint64_t generation_ = 0;
    mutable bool device_lost_ = false;
    mutable HRESULT device_removed_reason_ = S_OK;
};

}
