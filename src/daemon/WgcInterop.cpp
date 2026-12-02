#include "WgcInterop.h"
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl/client.h>

namespace stage {

using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;

GraphicsCaptureItem create_capture_item_for_window(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return nullptr;
    }

    try {
        auto interop = winrt::get_activation_factory<GraphicsCaptureItem,
                                                     IGraphicsCaptureItemInterop>();
        if (!interop) {
            return nullptr;
        }
        GraphicsCaptureItem item{ nullptr };
        const HRESULT hr = interop->CreateForWindow(
            hwnd,
            winrt::guid_of<GraphicsCaptureItem>(),
            winrt::put_abi(item));
        if (FAILED(hr) || !item) {
            return nullptr;
        }
        return item;
    } catch (...) {
    }
    return nullptr;
}

Microsoft::WRL::ComPtr<ID3D11Texture2D> get_dxgi_texture_from_surface(
    const IDirect3DSurface& surface) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (!surface) return texture;

    Microsoft::WRL::ComPtr<
        ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>
        dxgi_access;
    auto* inspectable = reinterpret_cast<IInspectable*>(winrt::get_abi(surface));
    if (!inspectable) return texture;

    HRESULT hr = inspectable->QueryInterface(
        IID_PPV_ARGS(dxgi_access.GetAddressOf()));
    if (FAILED(hr) || !dxgi_access) {
        return {};
    }

    hr = dxgi_access->GetInterface(
        __uuidof(ID3D11Texture2D),
        reinterpret_cast<void**>(texture.GetAddressOf()));
    if (FAILED(hr) || !texture) {
        texture.Reset();
    }
    return texture;
}

}
