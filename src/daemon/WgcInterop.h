#pragma once

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

namespace stage {


[[nodiscard]]
winrt::Windows::Graphics::Capture::GraphicsCaptureItem
create_capture_item_for_window(HWND hwnd);


[[nodiscard]]
Microsoft::WRL::ComPtr<ID3D11Texture2D> get_dxgi_texture_from_surface(
    const winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface& surface);

}
