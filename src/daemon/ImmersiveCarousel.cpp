#include "ImmersiveCarousel.h"

#include "GraphicsDevice.h"
#include "WgcCaptureSession.h"
#include "common/RamCounter.h"
#include "common/WindowEnumerator.h"
#include "common/Win32Util.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windowsx.h>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace stage {
namespace {

constexpr wchar_t kImmersiveClass[] = L"StageImmersiveCarouselWindow";
constexpr UINT_PTR kRenderTimer = 0x5349;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kFieldOfViewDegrees = 39.2f;
constexpr float kTransitionSeconds = 0.30f;
// Owner ids are allocated from the high half of the 64-bit space so they can
// never collide with the capture-owner ids used by the classic thumbnails.
// The counter only grows: an id is released when its source leaves the
// carousel and it is not reusable because sessions cache by owner, so the
// 2^48 margin makes collisions impractical.
constexpr uint64_t kInitialImmersiveOwnerId = 1ULL << 48;
std::atomic_uint64_t g_next_immersive_owner{kInitialImmersiveOwnerId};

struct Vertex {
    XMFLOAT3 position;
    XMFLOAT2 uv;
    XMFLOAT4 color;
};

struct SceneConstants {
    XMFLOAT4X4 view_projection;
};

struct Point3 {
    float x{};
    float y{};
    float z{};
};

struct Pose {
    float angle{};
    float center_x{};
    float center_z{};
    float width{};
    float height{};
    float depth{};
};

struct DrawBatch {
    UINT first{};
    UINT count{};
    ID3D11ShaderResourceView* texture{};
};

struct HitCard {
    std::array<POINT, 4> polygon{};
    size_t item_index{};
    float depth{};
    bool close_button{};
};

void append_quad(
    std::vector<Vertex>& vertices,
    Point3 top_left,
    Point3 top_right,
    Point3 bottom_right,
    Point3 bottom_left,
    const XMFLOAT4& color) {
    const Vertex tl{{top_left.x, top_left.y, top_left.z}, {0.0f, 0.0f}, color};
    const Vertex tr{{top_right.x, top_right.y, top_right.z}, {1.0f, 0.0f}, color};
    const Vertex br{{bottom_right.x, bottom_right.y, bottom_right.z}, {1.0f, 1.0f}, color};
    const Vertex bl{{bottom_left.x, bottom_left.y, bottom_left.z}, {0.0f, 1.0f}, color};
    vertices.insert(vertices.end(), {tl, tr, br, tl, br, bl});
}

// Cuadrilátero con un color por vértice: el interpolador del pixel shader
// produce el degradado (marcos de neón de la edición Vice, GTA VI).
void append_quad_gradient(
    std::vector<Vertex>& vertices,
    Point3 top_left,
    Point3 top_right,
    Point3 bottom_right,
    Point3 bottom_left,
    const XMFLOAT4& top_left_color,
    const XMFLOAT4& top_right_color,
    const XMFLOAT4& bottom_right_color,
    const XMFLOAT4& bottom_left_color) {
    const Vertex tl{
        {top_left.x, top_left.y, top_left.z},
        {0.0f, 0.0f}, top_left_color};
    const Vertex tr{
        {top_right.x, top_right.y, top_right.z},
        {1.0f, 0.0f}, top_right_color};
    const Vertex br{
        {bottom_right.x, bottom_right.y, bottom_right.z},
        {1.0f, 1.0f}, bottom_right_color};
    const Vertex bl{
        {bottom_left.x, bottom_left.y, bottom_left.z},
        {0.0f, 1.0f}, bottom_left_color};
    vertices.insert(vertices.end(), {tl, tr, br, tl, br, bl});
}

Point3 card_point(
    const Pose& pose,
    float horizontal,
    float vertical,
    float depth = 0.0f) {
    const float cosine = std::cos(pose.angle);
    const float sine = std::sin(pose.angle);
    return {
        pose.center_x + horizontal * cosine - depth * sine,
        vertical,
        pose.center_z + horizontal * sine + depth * cosine,
    };
}

bool point_in_convex_quad(const std::array<POINT, 4>& polygon, POINT point) {
    long long positive = 0;
    long long negative = 0;
    for (size_t index = 0; index < polygon.size(); ++index) {
        const POINT a = polygon[index];
        const POINT b = polygon[(index + 1) % polygon.size()];
        const long long cross =
            static_cast<long long>(b.x - a.x) * (point.y - a.y) -
            static_cast<long long>(b.y - a.y) * (point.x - a.x);
        positive += cross > 0;
        negative += cross < 0;
    }
    return positive == 0 || negative == 0;
}

uint64_t source_key(HWND hwnd, DWORD pid) {
    return (static_cast<uint64_t>(
                reinterpret_cast<std::uintptr_t>(hwnd)) & 0xFFFFFFFFu)
        << 32 | pid;
}

void exclude_from_capture(HWND window) {
    if (!window) return;
    if (!SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE)) {
        SetWindowDisplayAffinity(window, WDA_MONITOR);
    }
}

// Identidad completa del frame ya copiado en display_texture: el fallback A3
// la compara para no repetir la CopyResource con el mismo frame otra vez.
bool same_frame_identity(
    const FrameIdentity& left, const FrameIdentity& right) {
    return left.session_id == right.session_id &&
           left.capture_epoch == right.capture_epoch &&
           left.graphics_generation == right.graphics_generation &&
           left.frame_generation == right.frame_generation;
}

BOOL CALLBACK probe_window_proc(HWND, LPARAM) { return TRUE; }

// WindowEnumerator::enumerate() devuelve un vector vacío tanto cuando falla
// EnumWindows como cuando el escritorio realmente no tiene ventanas
// elegibles; una pasada de sondeo sin filtros distingue el fallo transitorio
// del vacío real.
bool window_enumeration_succeeds() {
    return EnumWindows(probe_window_proc, 0) != FALSE;
}

// Reintentos de carga de las imágenes de fondo/fallback: inmediato, +50 ms,
// +200 ms. Un fallo transitorio de disco no debe dejar la imagen caída
// hasta reiniciar el daemon; el coste solo existe mientras sigue fallando.
constexpr int kTextureLoadMaxAttempts = 3;

uint32_t texture_retry_delay_ms(int failed_attempts) {
    return failed_attempts <= 1 ? 50u : 200u;
}

// Fase 0..1 de la respiración de neón de la edición Vice (ciclo 2,4 s):
// alimenta el pulso del sol del atardecer procedural y del marco de la
// tarjeta centrada.
float vice_breath(ULONGLONG now_ms) {
    constexpr double kTwoPi = 6.28318530717958647692;
    const double phase =
        static_cast<double>(now_ms % 2400) / 2400.0;
    return static_cast<float>(
        0.5 + 0.5 * std::sin(phase * kTwoPi));
}

// Detiene una sesión WGC fuera del hilo UI: el stop síncrono puede bloquear
// en el cierre del writer gate y ese mismo hilo es dueño de los hooks LL, así
// que las sesiones que ya no se van a reutilizar se detienen siempre en el
// pool de threads (mismo patrón que stop_capture_async de ThumbnailWindow).
void stop_capture_deferred(std::shared_ptr<WgcCaptureSession> session) {
    if (!session) return;
    struct StopWork {
        std::shared_ptr<WgcCaptureSession> session;
    };
    std::unique_ptr<StopWork> work =
        std::make_unique<StopWork>(StopWork{std::move(session)});
    if (!TrySubmitThreadpoolCallback(
            [](PTP_CALLBACK_INSTANCE instance, void* context) {
                auto* raw = static_cast<StopWork*>(context);
                if (!raw) return;
                std::unique_ptr<StopWork> owned(raw);
                CallbackMayRunLong(instance);
                bool apartment_initialized = false;
                try {
                    winrt::init_apartment(
                        winrt::apartment_type::multi_threaded);
                    apartment_initialized = true;
                } catch (...) {
                }
                try {
                    owned->session->stop();
                } catch (...) {
                }
                if (apartment_initialized) {
                    winrt::uninit_apartment();
                }
            },
            work.get(),
            nullptr)) {
        // Envío al pool fallido: último recurso síncrono para no filtrar la
        // sesión activa.
        work->session->stop();
    } else {
        work.release();
    }
}

}  // namespace

struct ImmersiveCarousel::Impl {
    struct Item {
        WindowInfo source{};
        uint64_t owner_id{};
        std::shared_ptr<WgcCaptureSession> capture;
        uint64_t consumed_generation{};
        // Identity of the frame last copied into display_texture; guards
        // the A3 fallback against re-copying the very same frame.
        FrameIdentity copied_frame_identity_{};
        ComPtr<ID3D11Texture2D> display_texture;
        ComPtr<ID3D11ShaderResourceView> display_view;
        SIZE display_size{};

        uint64_t ram_text_ms_ = 0;
        std::wstring overlay_name_text_;
        std::wstring overlay_ram_text_;
        ComPtr<ID3D11Texture2D> overlay_name_texture_;
        ComPtr<ID3D11ShaderResourceView> overlay_name_view_;
        ComPtr<ID3D11Texture2D> overlay_ram_texture_;
        ComPtr<ID3D11ShaderResourceView> overlay_ram_view_;
        SIZE overlay_name_px_{};
        SIZE overlay_ram_px_{};
        uint64_t overlay_generation_ = 0;

        void stop_capture() {
            // Sesión descartada para siempre (ítem que sale del carrusel):
            // el stop se difiere al pool porque el síncrono puede bloquear en
            // el cierre del writer gate y congelar al hilo UI.
            if (capture) stop_capture_deferred(std::move(capture));
            consumed_generation = 0;
        }

        // Releases every GPU resource owned by this item. Textures are
        // recreated lazily the next time the card is drawn.
        void release_resources() {
            display_view.Reset();
            display_texture.Reset();
            display_size = {};
            copied_frame_identity_ = {};
            overlay_name_view_.Reset();
            overlay_name_texture_.Reset();
            overlay_name_text_.clear();
            overlay_name_px_ = {};
            overlay_ram_view_.Reset();
            overlay_ram_texture_.Reset();
            overlay_ram_text_.clear();
            overlay_ram_px_ = {};
            overlay_generation_ = 0;
            ram_text_ms_ = 0;
        }
    };

    struct OverlayRect {
        float x0 = 0.0f;
        float y0 = 0.0f;
        float x1 = 0.0f;
        float y1 = 0.0f;
        bool valid = false;
    };

    struct OverlayPack {
        OverlayRect name;
        OverlayRect ram;
        OverlayRect close;
    };

    struct VisibleCard {
        size_t item_index{};
        float slot{};
        Pose pose{};
    };

    // Sesión WGC aparcada junto con la ventana de notificación para la que
    // fue creada. WgcCaptureSession no expone sus HWND de notificación, así
    // que se registra aquí al aparcar: si ensure_window() destruyó y recreó
    // la ventana (p. ej. create_gpu_resources falló), una sesión aparcada
    // reiniciada postearía frames/control a un HWND muerto. take_parked()
    // descarta esas sesiones; recrearlas con la ventana actual es el camino
    // seguro.
    struct ParkedCapture {
        std::shared_ptr<WgcCaptureSession> session;
        HWND notify_hwnd{};
    };

    Impl(
        HINSTANCE instance,
        HWND controller_window,
        std::shared_ptr<GraphicsDevice> graphics,
        ImmersiveCarouselEvents* events)
        : instance(instance),
          controller_window(controller_window),
          graphics(std::move(graphics)),
          events(events) {}

    ~Impl() { shutdown(); }

    static LRESULT CALLBACK window_proc(
        HWND window,
        UINT message,
        WPARAM wparam,
        LPARAM lparam) {
        Impl* self = reinterpret_cast<Impl*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = create ? static_cast<Impl*>(create->lpCreateParams) : nullptr;
            SetWindowLongPtrW(
                window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self) self->window = window;
        }
        if (!self) return DefWindowProcW(window, message, wparam, lparam);

        switch (message) {
            case WM_TIMER:
                if (wparam == kRenderTimer) self->tick_and_render();
                return 0;
            case WM_STAGE_WGC_FRAME:
                // Igual que el camino clásico (ThumbnailWindowInteraction):
                // wparam transporta el session_id y los mensajes huérfanos
                // de sesiones ya retiradas se descartan para no provocar
                // renders espurios.
                if (self->has_capture_session(
                        static_cast<uint64_t>(wparam))) {
                    self->render_requested = true;
                }
                return 0;
            case WM_STAGE_WGC_CLOSED:
                self->remove_source(
                    reinterpret_cast<HWND>(wparam),
                    static_cast<uint64_t>(lparam));
                return 0;
            case WM_STAGE_DEVICE_LOST:
                if (self->events) self->events->on_immersive_device_lost();
                // El swap chain/render target actuales pertenecen al
                // dispositivo muerto: marcar el pipeline como no listo para
                // que el próximo ensure_window() lo reconstruya en lugar de
                // reutilizarlo (ensure_window es el único lector de
                // gpu_ready).
                self->gpu_ready = false;
                return 0;
            case WM_MOUSEWHEEL:
                self->navigate(
                    GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? -1 : 1);
                return 0;
            case WM_LBUTTONDOWN:
                self->dragging = true;
                self->drag_start_x = GET_X_LPARAM(lparam);
                self->drag_start_y = GET_Y_LPARAM(lparam);
                self->drag_current_x = self->drag_start_x;
                SetCapture(window);
                return 0;
            case WM_MOUSEMOVE:
                if (self->dragging) {
                    self->drag_current_x = GET_X_LPARAM(lparam);
                }
                return 0;
            case WM_LBUTTONUP:
                self->finish_drag(
                    {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                return 0;
            case WM_CAPTURECHANGED:
                self->dragging = false;
                return 0;
            case WM_LBUTTONDBLCLK:
                self->activate_at({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                BeginPaint(window, &paint);
                EndPaint(window, &paint);
                self->render_requested = true;
                return 0;
            }
            case WM_NCDESTROY:
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                self->window = nullptr;
                return DefWindowProcW(window, message, wparam, lparam);
            default:
                return DefWindowProcW(window, message, wparam, lparam);
        }
    }

    bool register_window_class() const {
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.style = CS_DBLCLKS;
        window_class.lpfnWndProc = &Impl::window_proc;
        window_class.hInstance = instance;
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hbrBackground = nullptr;
        window_class.lpszClassName = kImmersiveClass;
        const ATOM atom = RegisterClassExW(&window_class);
        return atom != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }

    bool ensure_window() {
        if (window && IsWindow(window)) {
            if (gpu_ready) return true;
            // GPU no listo (fallo parcial en un intento anterior): se
            // reintenta el pipeline en cada invocación para que un show()
            // posterior pueda recuperar el overlay.
        } else {
            window = nullptr;
            if (!register_window_class()) return false;
            window = CreateWindowExW(
                WS_EX_TOOLWINDOW |
                    WS_EX_TOPMOST |
                    WS_EX_NOACTIVATE |
                    WS_EX_NOREDIRECTIONBITMAP,
                kImmersiveClass,
                L"Stage - Vista inmersiva",
                WS_POPUP,
                0, 0, 1, 1,
                nullptr, nullptr, instance, this);
            if (!window) return false;
            exclude_from_capture(window);
        }
        // La ventana solo se considera utilizable con el pipeline completo
        // (shaders + swap chain + render target): sin él quedaría un popup
        // fullscreen topmost ciego que traga ratón y tecla Win.
        discard_partial_pipeline();
        gpu_ready = create_gpu_resources();
        if (!gpu_ready) {
            // Pipeline aún roto: no se muestra el overlay y se destruye la
            // ventana vacía para no dejar el popup tragaclicks instalado.
            if (window) {
                DestroyWindow(window);
                window = nullptr;
            }
            return false;
        }
        return true;
    }

    // Descarta los restos de un create_gpu_resources() fallido (p. ej. un
    // target de composición ya creado para la ventana) para que el reintento
    // no herede objetos parciales que harían fallar CreateTargetForHwnd.
    void discard_partial_pipeline() {
        render_target.Reset();
        depth_view.Reset();
        composition_visual.Reset();
        composition_target.Reset();
        swap_chain.Reset();
    }

    bool compile_shader(
        const char* source,
        const char* entry,
        const char* target,
        ComPtr<ID3DBlob>* bytecode) const {
        ComPtr<ID3DBlob> errors;
        const UINT flags =
            D3DCOMPILE_ENABLE_STRICTNESS |
            D3DCOMPILE_OPTIMIZATION_LEVEL3;
        const HRESULT result = D3DCompile(
            source,
            strlen(source),
            nullptr,
            nullptr,
            nullptr,
            entry,
            target,
            flags,
            0,
            bytecode->GetAddressOf(),
            errors.GetAddressOf());
        if (FAILED(result) && errors) {
            OutputDebugStringA(
                static_cast<const char*>(errors->GetBufferPointer()));
        }
        return SUCCEEDED(result);
    }

    bool create_gpu_resources() {
        if (!graphics || !graphics->valid() || !window) return false;
        if (swap_chain && vertex_shader && pixel_shader) return true;

        static constexpr char shader_source[] = R"(
cbuffer Scene : register(b0) { row_major float4x4 viewProjection; };
struct VSInput { float3 position : POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };
struct PSInput { float4 position : SV_POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };
PSInput VSMain(VSInput input) {
    PSInput output;
    output.position = mul(float4(input.position, 1.0f), viewProjection);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}
Texture2D cardTexture : register(t0);
SamplerState cardSampler : register(s0);
float4 PSMain(PSInput input) : SV_TARGET {
    float4 sampled = cardTexture.Sample(cardSampler, input.uv);
    float4 result = sampled * input.color;
    result.rgb *= input.color.a;
    // Scanline CRT sutil de la edicion Vice (GTA VI): oscurece una de cada
    // dos franjas de 2 px; remata la textura de neon del atardecer.
    float scan = 1.0 - 0.045 * step(1.0, fmod(floor(input.position.y * 0.5), 2.0));
    result.rgb *= scan;
    clip(result.a - 0.005f);
    return result;
}
)";
        ComPtr<ID3DBlob> vertex_code;
        ComPtr<ID3DBlob> pixel_code;
        if (!compile_shader(shader_source, "VSMain", "vs_5_0", &vertex_code) ||
            !compile_shader(shader_source, "PSMain", "ps_5_0", &pixel_code)) {
            return false;
        }
        ID3D11Device* device = graphics->d3d_device();
        if (!device ||
            FAILED(device->CreateVertexShader(
                vertex_code->GetBufferPointer(),
                vertex_code->GetBufferSize(),
                nullptr,
                &vertex_shader)) ||
            FAILED(device->CreatePixelShader(
                pixel_code->GetBufferPointer(),
                pixel_code->GetBufferSize(),
                nullptr,
                &pixel_shader))) {
            return false;
        }

        const D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,
             offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
             offsetof(Vertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
             offsetof(Vertex, color), D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        if (FAILED(device->CreateInputLayout(
                elements,
                ARRAYSIZE(elements),
                vertex_code->GetBufferPointer(),
                vertex_code->GetBufferSize(),
                &input_layout))) {
            return false;
        }

        D3D11_BUFFER_DESC vertex_description{};
        vertex_description.ByteWidth = sizeof(Vertex) * 512;
        vertex_description.Usage = D3D11_USAGE_DYNAMIC;
        vertex_description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vertex_description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateBuffer(
                &vertex_description, nullptr, &vertex_buffer))) {
            return false;
        }
        D3D11_BUFFER_DESC constant_description{};
        constant_description.ByteWidth = sizeof(SceneConstants);
        constant_description.Usage = D3D11_USAGE_DEFAULT;
        constant_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(
                &constant_description, nullptr, &constant_buffer))) {
            return false;
        }

        D3D11_SAMPLER_DESC sampler_description{};
        sampler_description.Filter = D3D11_FILTER_ANISOTROPIC;
        sampler_description.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler_description.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler_description.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler_description.MaxAnisotropy = 8;
        sampler_description.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(
                &sampler_description, &sampler))) {
            return false;
        }

        D3D11_BLEND_DESC blend_description{};
        blend_description.RenderTarget[0].BlendEnable = TRUE;
        blend_description.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        blend_description.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blend_description.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blend_description.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blend_description.RenderTarget[0].DestBlendAlpha =
            D3D11_BLEND_INV_SRC_ALPHA;
        blend_description.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blend_description.RenderTarget[0].RenderTargetWriteMask =
            D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(
                &blend_description, &blend_state))) {
            return false;
        }

        D3D11_RASTERIZER_DESC raster_description{};
        raster_description.FillMode = D3D11_FILL_SOLID;
        raster_description.CullMode = D3D11_CULL_NONE;
        raster_description.DepthClipEnable = TRUE;
        raster_description.MultisampleEnable = TRUE;
        if (FAILED(device->CreateRasterizerState(
                &raster_description, &rasterizer))) {
            return false;
        }

        const UINT32 white = 0xFFFFFFFFu;
        D3D11_TEXTURE2D_DESC white_description{};
        white_description.Width = 1;
        white_description.Height = 1;
        white_description.MipLevels = 1;
        white_description.ArraySize = 1;
        white_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        white_description.SampleDesc.Count = 1;
        white_description.Usage = D3D11_USAGE_IMMUTABLE;
        white_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA white_data{&white, sizeof(white), sizeof(white)};
        ComPtr<ID3D11Texture2D> white_texture;
        if (FAILED(device->CreateTexture2D(
                &white_description, &white_data, &white_texture)) ||
            FAILED(device->CreateShaderResourceView(
                white_texture.Get(), nullptr, &white_view))) {
            return false;
        }
        return create_swap_chain();
    }

    bool create_swap_chain() {
        if (!graphics || !graphics->valid() || !window) return false;
        RECT client{};
        GetClientRect(window, &client);
        const UINT width = static_cast<UINT>(std::max(client.right, 1L));
        const UINT height = static_cast<UINT>(std::max(client.bottom, 1L));

        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Width = width;
        description.Height = height;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = 2;
        description.Scaling = DXGI_SCALING_STRETCH;
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(graphics->dxgi_factory()->CreateSwapChainForComposition(
                graphics->d3d_device(),
                &description,
                nullptr,
                &swap_chain))) {
            return false;
        }
        IDCompositionDevice* composition = graphics->dcomp_device();
        if (!composition ||
            FAILED(composition->CreateTargetForHwnd(
                window, TRUE, &composition_target)) ||
            FAILED(composition->CreateVisual(&composition_visual)) ||
            FAILED(composition_visual->SetContent(swap_chain.Get())) ||
            FAILED(composition_target->SetRoot(composition_visual.Get())) ||
            FAILED(composition->Commit())) {
            return false;
        }
        return create_targets(width, height);
    }

    bool create_targets(UINT width, UINT height) {
        render_target.Reset();
        depth_view.Reset();
        ComPtr<ID3D11Texture2D> back_buffer;
        ID3D11Device* device = graphics ? graphics->d3d_device() : nullptr;
        if (!swap_chain || !device ||
            FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))) ||
            FAILED(device->CreateRenderTargetView(
                back_buffer.Get(), nullptr, &render_target))) {
            return false;
        }
        D3D11_TEXTURE2D_DESC depth_description{};
        depth_description.Width = width;
        depth_description.Height = height;
        depth_description.MipLevels = 1;
        depth_description.ArraySize = 1;
        depth_description.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        depth_description.SampleDesc.Count = 1;
        depth_description.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> depth;
        if (FAILED(device->CreateTexture2D(
                &depth_description, nullptr, &depth)) ||
            FAILED(device->CreateDepthStencilView(
                depth.Get(), nullptr, &depth_view))) {
            return false;
        }
        viewport = {
            0.0f, 0.0f,
            static_cast<float>(width),
            static_cast<float>(height),
            0.0f, 1.0f,
        };
        return true;
    }

    bool resize_swap_chain(UINT width, UINT height) {
        if (!swap_chain || width == 0 || height == 0) return false;
        std::lock_guard<std::mutex> context_lock(graphics->context_mutex());
        graphics->immediate_context()->OMSetRenderTargets(0, nullptr, nullptr);
        render_target.Reset();
        depth_view.Reset();
        if (FAILED(swap_chain->ResizeBuffers(
                0, width, height, DXGI_FORMAT_UNKNOWN, 0))) {
            return false;
        }
        return create_targets(width, height);
    }

    bool show() {
        if (visible) return true;
        if (!ensure_window()) return false;
        position_on_active_monitor();
        refresh_items();
        if (items.empty()) return false;
        selected_index = std::min(selected_index, items.size() - 1);
        visible = true;
        transition = 0.0f;
        direction = 0;
        animating = false;
        pending_steps_ = 0;
        last_frame_time = std::chrono::steady_clock::now();
        sync_visible_captures();
        SetWindowPos(
            window, HWND_TOPMOST,
            overlay_rect.left,
            overlay_rect.top,
            overlay_rect.right - overlay_rect.left,
            overlay_rect.bottom - overlay_rect.top,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetTimer(window, kRenderTimer, 16, nullptr);
        render_requested = true;
        tick_and_render();
        return true;
    }

    void hide() {
        if (window) {
            KillTimer(window, kRenderTimer);
            ShowWindow(window, SW_HIDE);
        }
        visible = false;
        animating = false;
        direction = 0;
        transition = 0.0f;
        pending_steps_ = 0;
        for (Item& item : items) {
            // Park the sessions so quickly re-opening reuses them, and free
            // textures so hidden cycles recycle GPU memory.
            park_capture(item);
            item.release_resources();
        }
    }

    void shutdown() {
        if (shutting_down) return;
        shutting_down = true;
        // Las capturas vivas las pararía hide() con un stop síncrono por
        // sesión; en el apagado nadie las reutiliza, así que el stop se
        // difiere al pool y el hilo UI no espera. Las aparcadas ya están
        // detenidas (park_capture las detiene al aparcarlas): su stop es un
        // no-op barato.
        for (Item& item : items) {
            if (item.capture) stop_capture_deferred(std::move(item.capture));
        }
        for (auto& parked : parked_captures_) {
            if (parked.second.session) parked.second.session->stop();
        }
        parked_captures_.clear();
        hide();
        items.clear();
        last_hits.clear();
        if (graphics && graphics->immediate_context()) {
            std::lock_guard<std::mutex> context_lock(graphics->context_mutex());
            graphics->immediate_context()->ClearState();
            graphics->immediate_context()->Flush();
        }
        depth_view.Reset();
        render_target.Reset();
        composition_visual.Reset();
        composition_target.Reset();
        swap_chain.Reset();
        white_view.Reset();
        wic_factory_.Reset();
        background_texture.Reset();
        background_view.Reset();
        background_cache_path_.clear();
        background_load_attempts_ = 0;
        background_retry_after_ms_ = 0;
        background_size = {};
        vice_backdrop_view.Reset();
        vice_backdrop_size = {};
        vice_backdrop_failed_ = false;
        vice_glow_view.Reset();
        last_ambient_ms_ = 0;
        card_fallback_view.Reset();
        card_fallback_cache_path_.clear();
        card_fallback_attempts_ = 0;
        card_fallback_retry_after_ms_ = 0;
        card_fallback_size = {};
        rasterizer.Reset();
        blend_state.Reset();
        sampler.Reset();
        constant_buffer.Reset();
        vertex_buffer.Reset();
        input_layout.Reset();
        pixel_shader.Reset();
        vertex_shader.Reset();
        if (window) {
            DestroyWindow(window);
            window = nullptr;
        }
    }

    void position_on_active_monitor() {
        POINT cursor{};
        if (!GetCursorPos(&cursor)) cursor = {0, 0};
        const HMONITOR monitor = MonitorFromPoint(
            cursor, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(monitor, &info)) {
            info.rcMonitor = {
                0, 0,
                GetSystemMetrics(SM_CXSCREEN),
                GetSystemMetrics(SM_CYSCREEN),
            };
        }
        overlay_rect = info.rcMonitor;
        const UINT width = static_cast<UINT>(
            std::max(1L, overlay_rect.right - overlay_rect.left));
        const UINT height = static_cast<UINT>(
            std::max(1L, overlay_rect.bottom - overlay_rect.top));
        if (viewport.Width != width || viewport.Height != height) {
            SetWindowPos(
                window, nullptr,
                overlay_rect.left,
                overlay_rect.top,
                static_cast<int>(width),
                static_cast<int>(height),
                SWP_NOACTIVATE | SWP_NOZORDER);
            resize_swap_chain(width, height);
        }
    }

    int wrapped_index(int index) const {
        const int count = static_cast<int>(items.size());
        return count == 0 ? 0 : (index % count + count) % count;
    }

    float eased_transition() const {
        const float value = std::clamp(transition, 0.0f, 1.0f);
        return value * value * (3.0f - 2.0f * value);
    }

    void navigate(int requested_direction) {
        if (!visible || items.size() <= 1 || requested_direction == 0) {
            return;
        }
        const int step = requested_direction > 0 ? 1 : -1;
        if (animating) {
            // Queueable steps are capped so a fast wheel burst never jumps
            // more than three cards per transition.
            pending_steps_ = std::clamp(pending_steps_ + step, -3, 3);
            return;
        }
        direction = step;
        transition = 0.0f;
        animating = true;
        last_frame_time = std::chrono::steady_clock::now();
        sync_visible_captures();
        render_requested = true;
    }

    void finish_drag(POINT point) {
        if (!dragging) return;
        const int delta = drag_current_x - drag_start_x;
        dragging = false;
        if (GetCapture() == window) ReleaseCapture();
        if (std::abs(delta) >= 60) {
            // A drag commits at most one full step: navigate() starts the
            // transition (or queues it with the ±3 clamp when already
            // animating). Pre-queuing here as well made every still drag
            // advance two cards.
            navigate(delta < 0 ? 1 : -1);
            return;
        }
        // Clic simple sin arrastre: cierra la ventana si el punto cae sobre
        // la X (la activación del cuerpo sigue siendo doble clic).
        close_at(point);
    }

    // Cierra la ventana si el punto cae sobre la X visible más próxima,
    // aplicando la misma precedencia que activate_at: la X solo gana si está
    // por delante de cualquier cuerpo de tarjeta bajo el cursor.
    void close_at(POINT point) {
        if (!visible) return;
        const HitCard* close_match = nullptr;
        const HitCard* body_match = nullptr;
        for (const HitCard& card : last_hits) {
            if (!point_in_convex_quad(card.polygon, point)) continue;
            if (card.close_button) {
                if (!close_match || card.depth < close_match->depth) {
                    close_match = &card;
                }
            } else if (!body_match || card.depth < body_match->depth) {
                body_match = &card;
            }
        }
        if (!close_match || (body_match && body_match->depth < close_match->depth)) {
            return;
        }
        if (close_match->item_index >= items.size()) return;
        const Item& item = items[close_match->item_index];
        // Misma semantica que activate_at/on_thumb_request_close: no se
        // retira la tarjeta si WM_CLOSE se entrego (el destino puede
        // cancelar el cierre y refresh_windows() la re-añadiria como item
        // nuevo, con parpadeo). El cierre real llega por
        // WM_STAGE_WGC_CLOSED (window_proc) o refresh_items().
        bool remove = false;
        if (item.source.hwnd && IsWindow(item.source.hwnd)) {
            if (!PostMessageW(item.source.hwnd, WM_CLOSE, 0, 0)) {
                remove = !IsWindow(item.source.hwnd);
            } else {
                // Registro para que el WM_LBUTTONDBLCLK inmediatamente
                // posterior (doble clic sobre la X) no entregue un segundo
                // WM_CLOSE al mismo destino.
                last_close_post_hwnd_ = item.source.hwnd;
                last_close_post_ms_ = GetTickCount64();
            }
        } else if (item.source.hwnd) {
            remove = true;
        }
        if (remove) {
            remove_source(item.source.hwnd, item.owner_id);
        }
    }

    void activate_at(POINT point) {
        if (!visible || !events) return;
        // Two separate passes: the closest close button and the closest card
        // body. The close button can only win if it is nearer (smaller
        // center_z) than every body under the cursor, which prevents the X of
        // a distant card from stealing a click that belongs to an overlapping
        // front card.
        const HitCard* close_match = nullptr;
        const HitCard* body_match = nullptr;
        for (const HitCard& card : last_hits) {
            if (!point_in_convex_quad(card.polygon, point)) continue;
            if (card.close_button) {
                if (!close_match || card.depth < close_match->depth) {
                    close_match = &card;
                }
            } else {
                if (!body_match || card.depth < body_match->depth) {
                    body_match = &card;
                }
            }
        }
        const HitCard* match = nullptr;
        if (close_match && body_match) {
            // Empate de profundidad: gana la X (comparte center_z con su
            // cuerpo y se dibuja por delante), coherente con close_at.
            match = close_match->depth <= body_match->depth
                ? close_match
                : body_match;
        } else {
            match = close_match ? close_match : body_match;
        }
        if (!match || match->item_index >= items.size()) return;
        const HWND source = items[match->item_index].source.hwnd;
        if (match->close_button) {
            // Misma semantica que on_thumb_request_close: el destino puede
            // cancelar el cierre (dialogo de guardar cambios) y retirar ya
            // la tarjeta provocaria el parpadeo de re-alta como item nuevo
            // (owner_id y sesion WGC nuevas, animacion de entrada) en el
            // siguiente refresh_windows(). El cierre real elimina la
            // tarjeta por WM_STAGE_WGC_CLOSED (enrutado en window_proc) o
            // por refresh_items(); aqui solo se retira un origen muerto.
            bool remove = false;
            if (source && IsWindow(source)) {
                const ULONGLONG now = GetTickCount64();
                // El doble clic llega como WM_LBUTTONDBLCLK segun
                // GetDoubleClickTime() (configurable por el usuario y puede
                // superar los 500 ms base): la ventana de dedupe sigue ese
                // valor, con suelo/techo para no expirar antes que el propio
                // doble clic del sistema ni alargar el dedupe en exceso.
                DWORD dedupe_ms = GetDoubleClickTime();
                if (dedupe_ms < 500) dedupe_ms = 500;
                if (dedupe_ms > 1000) dedupe_ms = 1000;
                if (source == last_close_post_hwnd_ &&
                    now - last_close_post_ms_ < dedupe_ms) {
                    // Doble clic sobre la X: el WM_LBUTTONUP previo ya pasó
                    // por close_at() y entregó el WM_CLOSE. Un segundo cierre
                    // del mismo origen dentro de la ventana de doble clic se
                    // deduplica (el destino puede cancelar el primero con un
                    // diálogo y dos mensajes encadenados lo confundirían).
                    return;
                }
                if (!PostMessageW(source, WM_CLOSE, 0, 0)) {
                    remove = !IsWindow(source);
                } else {
                    last_close_post_hwnd_ = source;
                    last_close_post_ms_ = now;
                }
            } else if (source) {
                remove = true;
            }
            if (remove) {
                remove_source(
                    source, items[match->item_index].owner_id);
            }
            return;
        }
        if (source && IsWindow(source)) events->on_immersive_activate(source);
    }

    // True when session_id belongs to one of the live captures feeding the
    // carousel; used to drop orphan WM_STAGE_WGC_FRAME messages.
    bool has_capture_session(uint64_t session_id) const {
        if (session_id == 0) return false;
        for (const Item& item : items) {
            if (item.capture &&
                item.capture->session_id() == session_id) {
                return true;
            }
        }
        return false;
    }

    void refresh_items() {
        const HWND selected_source =
            selected_index < items.size() ? items[selected_index].source.hwnd : nullptr;
        auto windows = WindowEnumerator::enumerate(
            nullptr, config.processes.ignored);
        if (windows.empty()) {
            // An empty result is ambiguous. A failed EnumWindows is a
            // transient error, so the previous items are kept and a
            // momentary failure never blanks the overlay. A real empty
            // desktop is a success with zero windows: the ghost items with
            // dead sources must go instead of persisting until some window
            // reappears.
            if (!window_enumeration_succeeds()) return;
            for (Item& item : items) item.stop_capture();
            items.clear();
            last_hits.clear();
            selected_index = 0;
            prune_parked_captures();
            if (visible) hide();
            return;
        }
        std::vector<Item> refreshed;
        refreshed.reserve(windows.size());
        std::unordered_map<uint64_t, size_t> existing_index;
        existing_index.reserve(items.size());
        for (size_t index = 0; index < items.size(); ++index) {
            existing_index.emplace(
                source_key(items[index].source.hwnd,
                           items[index].source.pid),
                index);
        }
        for (WindowInfo& source : windows) {
            // The source can die between the enumeration and this pass;
            // items are only refreshed for windows that still exist.
            if (!source.hwnd || !IsWindow(source.hwnd)) continue;
            const auto found = existing_index.find(
                source_key(source.hwnd, source.pid));
            if (found != existing_index.end()) {
                // Moved items keep their capture session and last consumed
                // generation, so retained cards never lose their WGC stream.
                Item retained = std::move(items[found->second]);
                retained.source = std::move(source);
                refreshed.push_back(std::move(retained));
            } else {
                Item item{};
                item.source = std::move(source);
                item.owner_id = g_next_immersive_owner.fetch_add(
                    1, std::memory_order_relaxed);
                refreshed.push_back(std::move(item));
            }
        }
        for (Item& item : items) item.stop_capture();
        items = std::move(refreshed);
        // Ídem remove_source: los item_index de last_hits apuntan ahora a
        // otras tarjetas; limpiarlos y pedir un render para reconstruirlos.
        last_hits.clear();
        if (visible) render_requested = true;
        // Sessions parked for owners that no longer have an item can never
        // be taken back (owner ids are not reused): prune them so a
        // long-lived daemon does not accumulate stopped captures.
        prune_parked_captures();
        if (items.empty()) {
            selected_index = 0;
            if (visible) hide();
            return;
        }
        const auto selected = std::find_if(
            items.begin(), items.end(), [selected_source](const Item& item) {
                return item.source.hwnd == selected_source;
            });
        selected_index = selected != items.end()
            ? static_cast<size_t>(std::distance(items.begin(), selected))
            : std::min(selected_index, items.size() - 1);
        if (visible) sync_visible_captures();
    }

    // Descarta las texturas de nombre/RAM cacheadas: el estilo (placa
    // opaca vs. etiqueta flotante) va horneado en la textura.
    void invalidate_overlay_label_caches() {
        for (Item& item : items) {
            item.overlay_name_view_.Reset();
            item.overlay_name_texture_.Reset();
            item.overlay_name_text_.clear();
            item.overlay_name_px_ = {};
            item.overlay_ram_view_.Reset();
            item.overlay_ram_texture_.Reset();
            item.overlay_ram_text_.clear();
            item.overlay_ram_px_ = {};
        }
    }

    void remove_source(HWND source, uint64_t owner_id) {
        auto found = std::find_if(
            items.begin(), items.end(), [source, owner_id](const Item& item) {
                return item.source.hwnd == source &&
                       (owner_id == 0 || item.owner_id == owner_id);
            });
        if (found == items.end()) return;
        found->stop_capture();
        found->release_resources();
        parked_captures_.erase(found->owner_id);
        items.erase(found);
        // last_hits queda con índices desplazados hasta el próximo render:
        // limpiarlo para que un clic en la ventana de 16 ms no apunte a otra
        // tarjeta (WM_CLOSE a la ventana equivocada).
        last_hits.clear();
        if (items.empty()) {
            hide();
            return;
        }
        selected_index = std::min(selected_index, items.size() - 1);
        transition = 0.0f;
        direction = 0;
        animating = false;
        pending_steps_ = 0;
        sync_visible_captures();
        render_requested = true;
    }

    // Proporción ancho/alto de la miniatura capturada del ítem. La tarjeta
    // se adapta a esta proporción (no al revés): mientras no llegue el primer
    // frame se usa el rect del origen, y una proporción degenerada cae a 16:9.
    float item_aspect(const Item& item) const {
        if (item.display_size.cx > 0 && item.display_size.cy > 0) {
            return static_cast<float>(item.display_size.cx) /
                   static_cast<float>(item.display_size.cy);
        }
        const RECT& rect = item.source.rect;
        if (rect.right > rect.left && rect.bottom > rect.top) {
            return static_cast<float>(rect.right - rect.left) /
                   static_cast<float>(rect.bottom - rect.top);
        }
        return 16.0f / 9.0f;
    }

    std::vector<VisibleCard> visible_cards() const {
        std::vector<VisibleCard> candidates;
        if (items.empty() || viewport.Height <= 0.0f) return candidates;
        candidates.reserve(5);
        const float scene_scale = viewport.Height / 1080.0f;
        const float nominal = static_cast<float>(std::clamp(
            config.thumb.size, 280, 420));
        const float base_width = nominal * 1.28f * scene_scale;
        // Techo de alto y ancho por tarjeta: la figura sigue la proporción de
        // su miniatura, así que ventanas verticales crecen en alto y hay que
        // acotarlas para que no desborden el viewport (ni ensanchen hasta
        // tapar a las vecinas).
        const float max_card_height = viewport.Height * 0.62f;
        const float max_card_width = viewport.Width * 0.42f;
        const float distance = 1000.0f * scene_scale;
        constexpr float step = 39.0f * kPi / 180.0f;
        const float movement = direction * eased_transition();
        for (int offset = -2; offset <= 2; ++offset) {
            const float slot = static_cast<float>(offset) - movement;
            const float angle = slot * step;
            const size_t item_index = static_cast<size_t>(wrapped_index(
                static_cast<int>(selected_index) + offset));
            const Item& item = items[item_index];
            const float aspect =
                (std::clamp)(item_aspect(item), 0.25f, 4.0f);
            float card_width = base_width;
            float card_height = card_width / aspect;
            if (card_height > max_card_height) {
                card_height = max_card_height;
                card_width = card_height * aspect;
            }
            if (card_width > max_card_width) {
                card_width = max_card_width;
                card_height = card_width / aspect;
            }
            const float radius = card_width * 1.93f;
            const float depth = std::max(7.0f, card_width * 0.024f);
            candidates.push_back({
                item_index,
                slot,
                {
                    angle,
                    radius * std::sin(angle),
                    distance + radius * (1.0f - std::cos(angle)),
                    card_width,
                    card_height,
                    depth,
                },
            });
        }
        std::stable_sort(
            candidates.begin(), candidates.end(),
            [](const VisibleCard& left, const VisibleCard& right) {
                return std::abs(left.slot) < std::abs(right.slot);
            });
        std::set<size_t> selected_items;
        std::vector<VisibleCard> visible_cards;
        visible_cards.reserve(std::min<size_t>(3, items.size()));
        for (const VisibleCard& card : candidates) {
            if (!selected_items.insert(card.item_index).second) continue;
            visible_cards.push_back(card);
            if (visible_cards.size() == std::min<size_t>(3, items.size())) break;
        }
        return visible_cards;
    }

    // Stops a live capture and parks the session so it can be restarted for
    // the same owner instead of being reallocated from scratch.
    void park_capture(Item& item) {
        if (!item.capture || !item.capture->running()) {
            item.capture.reset();
            item.consumed_generation = 0;
            return;
        }
        // Este stop debe seguir siendo síncrono: la sesión aparcada se
        // reinicia con start() al volver a ser visible, y arrancarla mientras
        // un stop diferido sigue en vuelo correría contra su cola final
        // (retiro de época). Acotarlo requiere acotar el cierre del writer
        // gate dentro de WgcCaptureSession::stop().
        item.capture->stop();
        ParkedCapture parked;
        parked.session = std::move(item.capture);
        parked.notify_hwnd = window;
        parked_captures_[item.owner_id] = std::move(parked);
        item.consumed_generation = 0;
    }

    std::shared_ptr<WgcCaptureSession> take_parked(uint64_t owner_id) {
        auto found = parked_captures_.find(owner_id);
        if (found == parked_captures_.end()) return nullptr;
        std::shared_ptr<WgcCaptureSession> session =
            std::move(found->second.session);
        const HWND notify_hwnd = found->second.notify_hwnd;
        parked_captures_.erase(found);
        if (notify_hwnd != window) {
            // La ventana se recreó desde que la sesión se aparó: su HWND de
            // notificación apunta a una ventana destruida y reiniciarla
            // perdería frames/control. Se descarta (stop diferido al pool,
            // como el resto de sesiones no reutilizadas) y el llamador crea
            // una nueva sesión con la ventana actual.
            stop_capture_deferred(std::move(session));
            return nullptr;
        }
        return session;
    }

    // Drops parked sessions whose owner no longer has an item in the
    // carousel. Owner ids are never reused, so an entry without a matching
    // item could never be taken back and would keep a stopped WGC session
    // (and its GPU mailbox) alive for the whole life of the daemon. Parked
    // sessions are already stopped; the deferred stop only covers entries
    // that are still transitioning and is a cheap no-op otherwise.
    void prune_parked_captures() {
        if (parked_captures_.empty()) return;
        std::set<uint64_t> live_owners;
        for (const Item& item : items) live_owners.insert(item.owner_id);
        for (auto parked = parked_captures_.begin();
             parked != parked_captures_.end();) {
            if (live_owners.count(parked->first) == 0) {
                stop_capture_deferred(parked->second.session);
                parked = parked_captures_.erase(parked);
            } else {
                ++parked;
            }
        }
    }

    void sync_visible_captures() {
        if (!visible) return;
        const std::vector<VisibleCard> cards = visible_cards();
        std::set<size_t> desired;
        for (const VisibleCard& card : cards) desired.insert(card.item_index);
        for (size_t index = 0; index < items.size(); ++index) {
            Item& item = items[index];
            if (desired.find(index) == desired.end()) {
                // M2: recycle GPU textures when the card leaves the visible
                // set and keep the session parked for quick reactivation.
                park_capture(item);
                item.release_resources();
                continue;
            }
            if (item.capture && item.capture->running()) continue;
            // A2: reuse a parked session instead of allocating and starting a
            // completely new WgcCaptureSession on every transition.
            item.capture = take_parked(item.owner_id);
            if (!item.capture) {
                item.capture = std::make_shared<WgcCaptureSession>(
                    item.source.hwnd,
                    item.source.pid,
                    item.owner_id,
                    graphics,
                    window,
                    window);
            }
            item.consumed_generation = 0;
            if (!item.capture->start()) {
                item.capture.reset();
                parked_captures_.erase(item.owner_id);
            }
        }
    }

    bool ensure_display_texture(Item& item, ID3D11Texture2D* source) {
        if (!graphics || !source) return false;
        D3D11_TEXTURE2D_DESC source_description{};
        source->GetDesc(&source_description);
        if (source_description.Width == 0 || source_description.Height == 0) {
            return false;
        }
        if (item.display_texture) {
            D3D11_TEXTURE2D_DESC current{};
            item.display_texture->GetDesc(&current);
            if (current.Width == source_description.Width &&
                current.Height == source_description.Height &&
                current.Format == source_description.Format) {
                return true;
            }
        }
        item.display_view.Reset();
        item.display_texture.Reset();
        D3D11_TEXTURE2D_DESC description = source_description;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        description.CPUAccessFlags = 0;
        description.MiscFlags = 0;
        if (FAILED(graphics->d3d_device()->CreateTexture2D(
                &description, nullptr, &item.display_texture)) ||
            FAILED(graphics->d3d_device()->CreateShaderResourceView(
                item.display_texture.Get(), nullptr, &item.display_view))) {
            item.display_texture.Reset();
            item.display_view.Reset();
            return false;
        }
        item.display_size = {
            static_cast<LONG>(description.Width),
            static_cast<LONG>(description.Height),
        };
        return true;
    }

    void update_visible_frames(const std::vector<VisibleCard>& cards) {
        for (const VisibleCard& card : cards) {
            if (card.item_index >= items.size()) continue;
            Item& item = items[card.item_index];
            if (!item.capture) continue;
            item.capture->acknowledge_frame_notification();
            bool gpu_busy = false;
            WgcFrameLease lease = item.capture->acquire_latest_frame(
                item.consumed_generation, true, &gpu_busy);
            if (!lease && !gpu_busy) {
                // A3: a frame that arrived between two fast navigation steps
                // can be older than consumed_generation; fall back to the
                // latest frame so the card never freezes on stale content.
                lease = item.capture->acquire_latest_frame(
                    item.consumed_generation, false, &gpu_busy);
                if (lease && item.display_texture &&
                    same_frame_identity(
                        item.copied_frame_identity_, lease.identity())) {
                    // The fallback only exists to recover content that is
                    // not on the card yet (e.g. an epoch reset left the
                    // latest generation behind consumed_generation). When
                    // the latest frame is exactly the one already baked
                    // into display_texture, re-copying it on every
                    // animation tick would burn a full-resolution
                    // CopyResource per card at 60 Hz with no new frames.
                    lease.complete_gpu_read(false);
                    continue;
                }
            }
            if (!lease) continue;
            bool query_submitted = false;
            {
                std::lock_guard<std::mutex> context_lock(
                    graphics->context_mutex());
                if (ensure_display_texture(item, lease.texture())) {
                    ID3D11DeviceContext* context =
                        graphics->immediate_context();
                    context->CopyResource(
                        item.display_texture.Get(), lease.texture());
                    if (lease.completion_query()) {
                        context->End(lease.completion_query());
                        query_submitted = true;
                    }
                }
            }
            if (item.display_texture) {
                item.display_size = lease.size();
                item.consumed_generation =
                    lease.identity().frame_generation;
                item.copied_frame_identity_ = lease.identity();
            }
            lease.complete_gpu_read(query_submitted);
            if (item.capture->has_unconsumed_frame(
                    item.consumed_generation)) {
                item.capture->post_frame_notification_if_needed();
            }
        }
    }

    void append_card_body(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches,
        const Pose& pose) const {
        const float half_width = pose.width * 0.5f;
        const float half_height = pose.height * 0.5f;
        const Point3 ftl = card_point(pose, -half_width, half_height);
        const Point3 ftr = card_point(pose, half_width, half_height);
        const Point3 fbr = card_point(pose, half_width, -half_height);
        const Point3 fbl = card_point(pose, -half_width, -half_height);
        const Point3 btl = card_point(pose, -half_width, half_height, pose.depth);
        const Point3 btr = card_point(pose, half_width, half_height, pose.depth);
        const Point3 bbr = card_point(pose, half_width, -half_height, pose.depth);
        const Point3 bbl = card_point(pose, -half_width, -half_height, pose.depth);
        const UINT first = static_cast<UINT>(vertices.size());
        // Cuerpo Vice (GTA VI): bloque de noche violeta con cantos que
        // riman con el atardecer (arriba magenta neón, abajo sombra).
        append_quad(vertices, btl, btr, bbr, bbl, {0.045f, 0.025f, 0.09f, 1.0f});
        append_quad(vertices, ftl, ftr, btr, btl, {0.55f, 0.22f, 0.62f, 1.0f});
        append_quad(vertices, fbl, bbl, bbr, fbr, {0.07f, 0.04f, 0.12f, 1.0f});
        append_quad(vertices, ftl, btl, bbl, fbl, {0.35f, 0.15f, 0.45f, 1.0f});
        append_quad(vertices, ftr, fbr, bbr, btr, {0.24f, 0.10f, 0.34f, 1.0f});
        append_quad(vertices, ftl, ftr, fbr, fbl, {0.065f, 0.035f, 0.115f, 1.0f});
        batches.push_back({first, 36, white_view.Get()});
    }

    void append_card_image(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches,
        const Pose& pose,
        const Item& item,
        float alpha = 1.0f,
        bool reflection = false) const {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view =
            item.display_view;
        LONG width = item.display_size.cx;
        LONG height = item.display_size.cy;
        bool cover = false;
        if (!view) {
            if (!card_fallback_view) return;
            view = card_fallback_view;
            width = card_fallback_size.cx;
            height = card_fallback_size.cy;
            cover = true;
        }
        // La figura adopta la proporción de la miniatura, así que la imagen
        // cubre la cara frontal completa: no debe quedar superficie de la
        // figura a la vista (antes había un margen interior fijo).
        const float available_width = pose.width;
        const float available_height = pose.height;
        const double source_aspect = width > 0 && height > 0
            ? static_cast<double>(width) / static_cast<double>(height)
            : 16.0 / 9.0;
        const double available_aspect =
            static_cast<double>(available_width) / available_height;
        float image_width = available_width;
        float image_height = available_height;
        bool base_cover = cover;
        if (!base_cover) {
            if (source_aspect > available_aspect) {
                image_height =
                    static_cast<float>(image_width / source_aspect);
            } else {
                image_width =
                    static_cast<float>(image_height * source_aspect);
            }
        }
        const float half_width = image_width * 0.5f;
        const float half_height = image_height * 0.5f;
        auto point = [&](float horizontal, float vertical) {
            Point3 result = card_point(
                pose, horizontal, vertical, -0.8f);
            if (reflection) {
                const float baseline = -pose.height * 0.62f;
                result.y = baseline * 2.0f - result.y;
            }
            return result;
        };
        const UINT first = static_cast<UINT>(vertices.size());
        if (base_cover &&
            source_aspect != available_aspect) {
            float u0 = 0.0f;
            float u1 = 1.0f;
            float v0 = 0.0f;
            float v1 = 1.0f;
            if (source_aspect > available_aspect) {
                const float crop = static_cast<float>(
                    available_aspect / source_aspect);
                u0 = (1.0f - crop) * 0.5f;
                u1 = 1.0f - u0;
            } else {
                const float crop = static_cast<float>(
                    source_aspect / available_aspect);
                v0 = (1.0f - crop) * 0.5f;
                v1 = 1.0f - v0;
            }
            // UV alineadas con append_quad/backdrop: v=0 arriba, v=1 abajo
            // (antes iban invertidas y la imagen fallback salia boca abajo).
            const Vertex tl{{
                                point(-half_width, half_height).x,
                                point(-half_width, half_height).y,
                                point(-half_width, half_height).z,
                            },
                            {u0, v0},
                            {1.0f, 1.0f, 1.0f, alpha}};
            const Vertex tr{{point(half_width, half_height).x,
                             point(half_width, half_height).y,
                             point(half_width, half_height).z},
                            {u1, v0},
                            {1.0f, 1.0f, 1.0f, alpha}};
            const Vertex br{{point(half_width, -half_height).x,
                             point(half_width, -half_height).y,
                             point(half_width, -half_height).z},
                            {u1, v1},
                            {1.0f, 1.0f, 1.0f, alpha}};
            const Vertex bl{{point(-half_width, -half_height).x,
                             point(-half_width, -half_height).y,
                             point(-half_width, -half_height).z},
                            {u0, v1},
                            {1.0f, 1.0f, 1.0f, alpha}};
            vertices.insert(vertices.end(), {tl, tr, br, tl, br, bl});
        } else {
            append_quad(
                vertices,
                point(-half_width, half_height),
                point(half_width, half_height),
                point(half_width, -half_height),
                point(-half_width, -half_height),
                {1.0f, 1.0f, 1.0f, alpha});
        }
        batches.push_back({first, 6, view.Get()});
    }

    bool ensure_card_fallback_texture_locked() {
        const std::wstring& path = config.thumb.fallback_image_path;
        if (path != card_fallback_cache_path_) {
            card_fallback_view.Reset();
            card_fallback_attempts_ = 0;
            card_fallback_retry_after_ms_ = 0;
            card_fallback_cache_path_ = path;
        }
        if (path.empty()) return false;
        if (card_fallback_view) return true;
        // A failed load is retried with a short backoff (immediate, +50 ms,
        // +200 ms) before the texture is left permanently fallen; the cost
        // only exists while the load keeps failing.
        if (card_fallback_attempts_ >= kTextureLoadMaxAttempts) {
            return false;
        }
        const ULONGLONG now = GetTickCount64();
        if (card_fallback_attempts_ > 0 &&
            now < card_fallback_retry_after_ms_) {
            return false;
        }
        ++card_fallback_attempts_;
        card_fallback_retry_after_ms_ =
            now + texture_retry_delay_ms(card_fallback_attempts_);
        auto* context = graphics ? graphics->d2d_context() : nullptr;
        if (!context) return false;
        if (!wic_factory_) {
            HRESULT hr = CoCreateInstance(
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
            if (FAILED(hr)) return false;
        }
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapSource> bitmap_source;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(wic_factory_->CreateDecoderFromFilename(
                path.c_str(),
                nullptr,
                GENERIC_READ,
                WICDecodeMetadataCacheOnLoad,
                &decoder)) ||
            !decoder ||
            FAILED(decoder->GetFrame(0, &frame)) ||
            !frame) {
            return false;
        }
        UINT image_width = 0;
        UINT image_height = 0;
        if (FAILED(frame->GetSize(&image_width, &image_height)) ||
            image_width == 0 || image_height == 0) {
            return false;
        }
        constexpr UINT kMaximumFallbackEdge = 1024;
        if (image_width > kMaximumFallbackEdge ||
            image_height > kMaximumFallbackEdge) {
            const double scale = static_cast<double>(kMaximumFallbackEdge) /
                static_cast<double>((std::max)(image_width, image_height));
            const UINT scaled_width = (std::max)(
                1u, static_cast<UINT>(std::lround(image_width * scale)));
            const UINT scaled_height = (std::max)(
                1u, static_cast<UINT>(std::lround(image_height * scale)));
            if (SUCCEEDED(wic_factory_->CreateBitmapScaler(&scaler)) &&
                scaler &&
                SUCCEEDED(scaler->Initialize(
                    frame.Get(), scaled_width, scaled_height,
                    WICBitmapInterpolationModeFant))) {
                bitmap_source = scaler;
            }
        }
        if (!bitmap_source) bitmap_source = frame;
        if (FAILED(wic_factory_->CreateFormatConverter(&converter)) ||
            !converter ||
            FAILED(converter->Initialize(
                bitmap_source.Get(),
                GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone,
                nullptr,
                0.0,
                WICBitmapPaletteTypeCustom))) {
            return false;
        }
        ComPtr<ID2D1Bitmap1> bitmap;
        const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f);
        if (FAILED(context->CreateBitmapFromWicBitmap(
                converter.Get(), &properties, &bitmap)) ||
            !bitmap) {
            return false;
        }
        ComPtr<IDXGISurface> surface;
        if (FAILED(bitmap->GetSurface(&surface)) || !surface) return false;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(surface.As(&texture)) || !texture) return false;
        if (FAILED(graphics->d3d_device()->CreateShaderResourceView(
                texture.Get(), nullptr, &card_fallback_view))) {
            return false;
        }
        card_fallback_size = {static_cast<LONG>(image_width),
                              static_cast<LONG>(image_height)};
        return true;
    }

    void append_selection_frame(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches,
        const Pose& pose) const {
        const float half_width = pose.width * 0.5f;
        const float half_height = pose.height * 0.5f;
        const float thickness = std::max(4.0f, pose.width * 0.012f);
        constexpr float front_offset = -1.5f;
        // Marco Vice (GTA VI): cuatro barras en degradado magenta→naranja
        // (el PS interpola el color por vértice) más un halo exterior
        // translúcido cuyo brillo respira con el reloj; la vista repinta
        // en cada tick mientras el atardecer está activo.
        const float breath = vice_breath(GetTickCount64());
        const float halo_alpha = 0.14f + 0.10f * breath;
        const XMFLOAT4 magenta{1.0f, 0.176f, 0.471f, 1.0f};
        const XMFLOAT4 orange{1.0f, 0.478f, 0.184f, 1.0f};
        const XMFLOAT4 halo_magenta{
            1.0f, 0.176f, 0.471f, halo_alpha};
        const XMFLOAT4 halo_orange{
            1.0f, 0.478f, 0.184f, halo_alpha};
        auto point = [&](float horizontal, float vertical) {
            return card_point(pose, horizontal, vertical, front_offset);
        };

        // Halo: marco desplazado hacia fuera con los mismos degradados en
        // versión translúcida (bloom de neón).
        {
            const float g = thickness * 1.8f;
            const UINT first = static_cast<UINT>(vertices.size());
            append_quad_gradient(
                vertices,
                point(-half_width - g, half_height + g),
                point(half_width + g, half_height + g),
                point(half_width + g, half_height + g - thickness),
                point(-half_width - g, half_height + g - thickness),
                halo_magenta, halo_orange, halo_orange, halo_magenta);
            append_quad_gradient(
                vertices,
                point(-half_width - g, -half_height + g - thickness),
                point(half_width + g, -half_height + g - thickness),
                point(half_width + g, -half_height - g),
                point(-half_width - g, -half_height - g),
                halo_orange, halo_magenta, halo_magenta, halo_orange);
            append_quad_gradient(
                vertices,
                point(-half_width - g, half_height + g - thickness),
                point(-half_width - g + thickness, half_height + g - thickness),
                point(-half_width - g + thickness, -half_height + g - thickness),
                point(-half_width - g, -half_height + g - thickness),
                halo_magenta, halo_magenta, halo_orange, halo_orange);
            append_quad_gradient(
                vertices,
                point(half_width + g - thickness, half_height + g - thickness),
                point(half_width + g, half_height + g - thickness),
                point(half_width + g, -half_height + g - thickness),
                point(half_width + g - thickness, -half_height + g - thickness),
                halo_orange, halo_orange, halo_magenta, halo_magenta);
            batches.push_back({first, 24, white_view.Get()});
        }

        // Trazo nítido: los cuatro lados recorren el degradado del
        // atardecer (magenta arriba-izquierda, naranja abajo-derecha).
        {
            const UINT first = static_cast<UINT>(vertices.size());
            append_quad_gradient(vertices,
                point(-half_width, half_height), point(half_width, half_height),
                point(half_width, half_height - thickness),
                point(-half_width, half_height - thickness),
                magenta, orange, orange, magenta);
            append_quad_gradient(vertices,
                point(-half_width, -half_height + thickness),
                point(half_width, -half_height + thickness),
                point(half_width, -half_height), point(-half_width, -half_height),
                orange, magenta, magenta, orange);
            append_quad_gradient(vertices,
                point(-half_width, half_height - thickness),
                point(-half_width + thickness, half_height - thickness),
                point(-half_width + thickness, -half_height + thickness),
                point(-half_width, -half_height + thickness),
                magenta, magenta, orange, orange);
            append_quad_gradient(vertices,
                point(half_width - thickness, half_height - thickness),
                point(half_width, half_height - thickness),
                point(half_width, -half_height + thickness),
                point(half_width - thickness, -half_height + thickness),
                orange, orange, magenta, magenta);
            batches.push_back({first, 24, white_view.Get()});
        }
    }

    OverlayRect classic_space_overlay(
        float left,
        float top,
        float right,
        float bottom,
        float pose_width,
        float pose_height) const {
        return {
            left - pose_width * 0.5f,
            pose_height * 0.5f - bottom,
            right - pose_width * 0.5f,
            pose_height * 0.5f - top,
            true,
        };
    }

    // Ancho de la banda del nombre: flotando (sin placa) puede ser más ancho
    // que la figura para que nombres largos quepan en menos líneas.
    float name_band_width(float pose_width) const {
        return config.immersive.floating_labels
            ? pose_width * 1.6f
            : pose_width;
    }

    // Líneas reales que ocupa el nombre en su banda (1..2): decide el alto
    // de la banda y la posición de la RAM. Medición con DirectWrite usando
    // la misma relación ancho/fuente de la textura final.
    int measure_name_lines(
        const std::wstring& text,
        float band_width_units,
        float font_units) const {
        auto* dwrite = graphics ? graphics->dwrite_factory() : nullptr;
        if (!dwrite || text.empty() || band_width_units <= 0.0f) return 1;
        ComPtr<IDWriteTextFormat> format;
        if (FAILED(dwrite->CreateTextFormat(
                L"Segoe UI",
                nullptr,
                DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,
                font_units,
                L"es-ES",
                &format)) ||
            !format) {
            return 1;
        }
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite->CreateTextLayout(
                text.c_str(),
                static_cast<UINT32>(text.size()),
                format.Get(),
                band_width_units,
                10000.0f,
                &layout)) ||
            !layout) {
            return 1;
        }
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(layout->GetMetrics(&metrics))) return 1;
        return (std::clamp)(
            static_cast<int>(metrics.lineCount), 1, 2);
    }

    OverlayPack build_overlay_layout(const Pose& pose, int name_lines = 1) const {
        OverlayPack pack;
        const float pose_width = (std::max)(1.0f, pose.width);
        const float pose_height = (std::max)(1.0f, pose.height);
        const float scale = pose_width / 220.0f;
        const float gap = 4.0f * scale;
        // Espaciado ampliado (a pedido del usuario): el nombre queda más
        // separado de la figura y la RAM más separada todavía del nombre;
        // cada línea de nombre tiene su propio alto para que ninguna línea
        // quede cortada.
        const float name_gap = 8.0f * scale;
        const float ram_gap = name_gap + 3.0f * scale;
        const float close_size = 18.0f * scale;
        const float name_line = 21.0f * scale;  // fuente 14, interlineado 1.5
        const int lines = (std::clamp)(name_lines, 1, 2);
        const float name_height = name_line * static_cast<float>(lines);
        const float ram_width = 92.0f * scale;
        const float ram_height = 20.0f * scale;

        const bool show_close = config.thumb.show_close_btn;
        const bool show_name = config.thumb.show_name;
        const bool show_ram = config.thumb.show_ram_counter;

        // Disposición fija del modo inmersivo (a pedido del usuario):
        //   X      — arriba de la figura, centrada (no al costado).
        //   Nombre — banda bajo la figura, más ancha si flota (sin placa),
        //            con alto para las líneas reales del texto.
        //   RAM    — banda centrada bajo el nombre con el gap ampliado; si
        //            el nombre está oculto, ocupa su lugar junto a la figura.
        if (show_close) {
            pack.close = classic_space_overlay(
                (pose_width - close_size) * 0.5f, -close_size - gap,
                (pose_width + close_size) * 0.5f, -gap,
                pose_width, pose_height);
        }
        if (show_name) {
            const float band_width = name_band_width(pose_width);
            const float band_left =
                (pose_width - band_width) * 0.5f;
            pack.name = classic_space_overlay(
                band_left, pose_height + name_gap,
                band_left + band_width,
                pose_height + name_gap + name_height,
                pose_width, pose_height);
        }
        if (show_ram) {
            const float ram_top = show_name
                ? pose_height + name_gap + name_height + ram_gap
                : pose_height + name_gap;
            pack.ram = classic_space_overlay(
                (pose_width - ram_width) * 0.5f, ram_top,
                (pose_width + ram_width) * 0.5f, ram_top + ram_height,
                pose_width, pose_height);
        }
        return pack;
    }

    bool make_overlay_texture_locked(
        const std::wstring& text,
        UINT pixel_width,
        UINT pixel_height,
        float font_pixels,
        bool plate,
        bool top_align,
        ComPtr<ID3D11Texture2D>* out_texture,
        ComPtr<ID3D11ShaderResourceView>* out_view) const {
        auto* context = graphics ? graphics->d2d_context() : nullptr;
        auto* dwrite = graphics ? graphics->dwrite_factory() : nullptr;
        if (!context || !dwrite || pixel_width == 0 || pixel_height == 0) {
            return false;
        }
        out_texture->Reset();
        out_view->Reset();
        ComPtr<ID2D1Bitmap1> bitmap;
        const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f);
        if (FAILED(context->CreateBitmap(
                D2D1::SizeU(pixel_width, pixel_height),
                nullptr,
                0,
                &properties,
                &bitmap))) {
            return false;
        }
        ComPtr<ID2D1Image> previous_target;
        context->GetTarget(&previous_target);
        context->SetTarget(bitmap.Get());
        context->BeginDraw();
        context->Clear(D2D1::ColorF(0, 0, 0, 0));
        if (plate) {
            ComPtr<ID2D1SolidColorBrush> panel_brush;
            if (SUCCEEDED(context->CreateSolidColorBrush(
                    D2D1::ColorF(0, 0, 0, 0.55f), &panel_brush))) {
                context->FillRectangle(
                    D2D1::RectF(0, 0, (float)pixel_width, (float)pixel_height),
                    panel_brush.Get());
            }
        }
        ComPtr<IDWriteTextFormat> format;
        HRESULT hr = dwrite->CreateTextFormat(
            L"Segoe UI",
            nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            font_pixels,
            L"es-ES",
            &format);
        if (SUCCEEDED(hr) && format) {
            format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            // Interlineado uniforme 1.5x: los nombres que ocupan dos líneas
            // no quedan cortados y respiran entre sí. El nombre se alinea a
            // la parte superior de su banda (puede ocupar varias líneas);
            // el resto se centra.
            format->SetParagraphAlignment(
                top_align
                    ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR
                    : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            format->SetLineSpacing(
                DWRITE_LINE_SPACING_METHOD_UNIFORM,
                font_pixels * 1.5f,
                font_pixels * 1.2f);
            ComPtr<IDWriteTextLayout> layout;
            hr = dwrite->CreateTextLayout(
                text.c_str(),
                static_cast<UINT32>(text.size()),
                format.Get(),
                static_cast<float>(pixel_width),
                static_cast<float>(pixel_height),
                &layout);
            if (SUCCEEDED(hr) && layout) {
                ComPtr<ID2D1SolidColorBrush> brush;
                if (SUCCEEDED(context->CreateSolidColorBrush(
                        D2D1::ColorF(0, 0, 0, 0.82f), &brush))) {
                    context->DrawTextLayout(
                        D2D1::Point2F(1.0f, 1.0f),
                        layout.Get(),
                        brush.Get(),
                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
                    context->DrawTextLayout(
                        D2D1::Point2F(0.0f, 0.0f),
                        layout.Get(),
                        brush.Get(),
                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
        }
        context->EndDraw();
        context->SetTarget(previous_target.Get());

        ComPtr<IDXGISurface> surface;
        if (FAILED(bitmap->GetSurface(&surface)) || !surface) return false;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(surface.As(&texture)) || !texture) return false;
        *out_texture = texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(graphics->d3d_device()->CreateShaderResourceView(
                texture.Get(), nullptr, &view))) {
            return false;
        }
        *out_view = std::move(view);
        return true;
    }

    bool ensure_overlay_texture_locked(
        std::wstring& cached_text,
        SIZE& cached_pixels,
        ComPtr<ID3D11Texture2D>& texture,
        ComPtr<ID3D11ShaderResourceView>& view,
        const std::wstring& text,
        const OverlayRect& rect,
        float font_pixels,
        bool top_align) const {
        constexpr float kSamples = 2.0f;
        if (!rect.valid || text.empty()) {
            cached_text.clear();
            cached_pixels = {};
            texture.Reset();
            view.Reset();
            return false;
        }
        const UINT pixel_width = (std::max)(
            1u, static_cast<UINT>(std::lround(
                (rect.x1 - rect.x0) * kSamples)));
        const UINT pixel_height = (std::max)(
            1u, static_cast<UINT>(std::lround(
                (rect.y1 - rect.y0) * kSamples)));
        if (texture && view && cached_text == text &&
            cached_pixels.cx == static_cast<LONG>(pixel_width) &&
            cached_pixels.cy == static_cast<LONG>(pixel_height)) {
            return true;
        }
        if (make_overlay_texture_locked(
                text, pixel_width, pixel_height,
                font_pixels * kSamples,
                !config.immersive.floating_labels,
                top_align,
                &texture, &view)) {
            cached_text = text;
            cached_pixels = {static_cast<LONG>(pixel_width),
                             static_cast<LONG>(pixel_height)};
            return true;
        }
        texture.Reset();
        view.Reset();
        cached_text.clear();
        cached_pixels = {};
        return false;
    }

    void append_overlay_texture(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches,
        const Pose& pose,
        const OverlayRect& rect,
        float depth,
        ID3D11ShaderResourceView* view,
        float alpha = 1.0f) const {
        if (!view || !rect.valid) return;
        const UINT first = static_cast<UINT>(vertices.size());
        append_quad(
            vertices,
            card_point(pose, rect.x0, rect.y1, depth),
            card_point(pose, rect.x1, rect.y1, depth),
            card_point(pose, rect.x1, rect.y0, depth),
            card_point(pose, rect.x0, rect.y0, depth),
            {1.0f, 1.0f, 1.0f, alpha});
        batches.push_back({first, 6, view});
    }

    void append_close_x(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches,
        const Pose& pose,
        const OverlayRect& rect,
        float alpha = 1.0f) const {
        if (!rect.valid) return;
        const float center_x = (rect.x0 + rect.x1) * 0.5f;
        const float center_y = (rect.y0 + rect.y1) * 0.5f;
        const float extent = (std::min)(rect.x1 - rect.x0, rect.y1 - rect.y0);
        const float arm = extent * 0.26f;
        const float thickness = (std::max)(2.0f, extent * 0.10f);
        constexpr float kDepth = -1.7f;
        const float directions[2][2] = {
            {0.70710678f, 0.70710678f},
            {0.70710678f, -0.70710678f},
        };
        for (const auto& direction : directions) {
            const float dx = direction[0] * arm;
            const float dy = direction[1] * arm;
            const float px = -direction[1] * thickness * 0.5f;
            const float py = direction[0] * thickness * 0.5f;
            const Point3 p0 = card_point(
                pose, center_x - dx, center_y - dy, kDepth);
            const Point3 p1 = card_point(
                pose, center_x + dx, center_y + dy, kDepth);
            const Point3 p0a = card_point(
                pose, center_x - dx + px, center_y - dy + py, kDepth);
            const Point3 p0b = card_point(
                pose, center_x - dx - px, center_y - dy - py, kDepth);
            const Point3 p1a = card_point(
                pose, center_x + dx + px, center_y + dy + py, kDepth);
            const Point3 p1b = card_point(
                pose, center_x + dx - px, center_y + dy - py, kDepth);
            const UINT first = static_cast<UINT>(vertices.size());
            append_quad(
                vertices, p0a, p1a, p1b, p0b,
                {0.0f, 0.0f, 0.0f, 0.75f * alpha});
            batches.push_back({first, 6, white_view.Get()});
            const UINT second = static_cast<UINT>(vertices.size());
            append_quad(
                vertices,
                card_point(pose, center_x - dx * 0.92f,
                           center_y - dy * 0.92f, -1.75f),
                card_point(pose, center_x + dx * 0.92f,
                           center_y + dy * 0.92f, -1.75f),
                card_point(pose, center_x + dx * 0.92f - px * 0.6f,
                           center_y + dy * 0.92f - py * 0.6f, -1.75f),
                card_point(pose, center_x - dx * 0.92f - px * 0.6f,
                           center_y - dy * 0.92f - py * 0.6f, -1.75f),
                {1.0f, 0.28f, 0.24f, alpha});
            batches.push_back({second, 6, white_view.Get()});
        }
    }

    bool ensure_background_texture_locked() {
        const std::wstring& path = config.immersive.background_image_path;
        if (path != background_cache_path_) {
            background_view.Reset();
            background_texture.Reset();
            background_cache_path_ = path;
            background_load_attempts_ = 0;
            background_retry_after_ms_ = 0;
        }
        if (path.empty()) return false;
        if (background_view) return true;
        // A failed load is retried with a short backoff (immediate, +50 ms,
        // +200 ms) before the texture is left permanently fallen; the cost
        // only exists while the load keeps failing.
        if (background_load_attempts_ >= kTextureLoadMaxAttempts) {
            return false;
        }
        const ULONGLONG now = GetTickCount64();
        if (background_load_attempts_ > 0 &&
            now < background_retry_after_ms_) {
            return false;
        }
        ++background_load_attempts_;
        background_retry_after_ms_ =
            now + texture_retry_delay_ms(background_load_attempts_);

        auto* context = graphics ? graphics->d2d_context() : nullptr;
        if (!context) return false;
        if (!wic_factory_) {
            HRESULT hr = CoCreateInstance(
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
            if (FAILED(hr)) return false;
        }
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapSource> bitmap_source;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(wic_factory_->CreateDecoderFromFilename(
                path.c_str(),
                nullptr,
                GENERIC_READ,
                WICDecodeMetadataCacheOnLoad,
                &decoder)) ||
            !decoder ||
            FAILED(decoder->GetFrame(0, &frame)) ||
            !frame) {
            return false;
        }
        UINT image_width = 0;
        UINT image_height = 0;
        if (FAILED(frame->GetSize(&image_width, &image_height)) ||
            image_width == 0 || image_height == 0) {
            return false;
        }
        constexpr UINT kMaximumBackdropEdge = 3840;
        if (image_width > kMaximumBackdropEdge ||
            image_height > kMaximumBackdropEdge) {
            const double scale = (double)kMaximumBackdropEdge /
                (double)(std::max)(image_width, image_height);
            const UINT scaled_width = (std::max)(
                1u, (UINT)std::lround(image_width * scale));
            const UINT scaled_height = (std::max)(
                1u, (UINT)std::lround(image_height * scale));
            if (SUCCEEDED(wic_factory_->CreateBitmapScaler(&scaler)) &&
                scaler &&
                SUCCEEDED(scaler->Initialize(
                    frame.Get(), scaled_width, scaled_height,
                    WICBitmapInterpolationModeFant))) {
                bitmap_source = scaler;
            }
        }
        if (!bitmap_source) bitmap_source = frame;
        if (FAILED(wic_factory_->CreateFormatConverter(&converter)) ||
            !converter ||
            FAILED(converter->Initialize(
                bitmap_source.Get(),
                GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone,
                nullptr,
                0.0,
                WICBitmapPaletteTypeCustom))) {
            return false;
        }
        ComPtr<ID2D1Bitmap1> bitmap;
        const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f);
        if (FAILED(context->CreateBitmapFromWicBitmap(
                converter.Get(), &properties, &bitmap)) ||
            !bitmap) {
            return false;
        }
        ComPtr<IDXGISurface> surface;
        if (FAILED(bitmap->GetSurface(&surface)) || !surface) return false;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(surface.As(&texture)) || !texture) return false;
        if (FAILED(graphics->d3d_device()->CreateShaderResourceView(
                texture.Get(), nullptr, &background_view))) {
            return false;
        }
        background_texture = texture;
        background_size = {static_cast<LONG>(image_width),
                           static_cast<LONG>(image_height)};
        return true;
    }

    // -----------------------------------------------------------------------
    // Atardecer Vice (GTA VI) procedural: cuando el usuario no configura una
    // imagen de fondo, la vista inmersiva estrena un cielo propio generado
    // con D2D — degradado noche→magenta→naranja, sol retro de rayas sobre el
    // horizonte, estrellas y reflejo en el agua — más una textura radial que
    // hace respirar el halo del sol en cada frame.
    // -----------------------------------------------------------------------

    bool bitmap_to_view_locked(
        const ComPtr<ID2D1Bitmap1>& bitmap,
        ComPtr<ID3D11ShaderResourceView>* out_view,
        SIZE* out_size) const {
        if (!bitmap || !out_view) return false;
        ComPtr<IDXGISurface> surface;
        if (FAILED(bitmap->GetSurface(&surface)) || !surface) return false;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(surface.As(&texture)) || !texture) return false;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(graphics->d3d_device()->CreateShaderResourceView(
                texture.Get(), nullptr, &view))) {
            return false;
        }
        const D2D1_SIZE_U pixels = bitmap->GetPixelSize();
        *out_view = std::move(view);
        if (out_size) {
            *out_size = {
                static_cast<LONG>(pixels.width),
                static_cast<LONG>(pixels.height)};
        }
        return true;
    }

    // PRNG determinista (splitmix32): las estrellas y el reflejo no cambian
    // entre generaciones y no se arrastra estado entre ejecuciones.
    static uint32_t vice_rand(uint32_t& seed) {
        seed += 0x9E3779B9u;
        uint32_t z = seed;
        z = (z ^ (z >> 16)) * 0x21F0AAADu;
        z = (z ^ (z >> 15)) * 0x735A2D97u;
        return (z ^ (z >> 15)) & 0x7FFFFFFFu;
    }

    bool make_vice_backdrop_locked() {
        auto* context = graphics ? graphics->d2d_context() : nullptr;
        if (!context) return false;
        constexpr UINT kBackdropWidth = 1024;
        constexpr UINT kBackdropHeight = 576;
        constexpr float kWidth = static_cast<float>(kBackdropWidth);
        constexpr float kHeight = static_cast<float>(kBackdropHeight);
        // Horizonte al 74% de la altura; el sol cabalga sobre él.
        constexpr float kHorizon = kHeight * 0.74f;

        ComPtr<ID2D1Bitmap1> bitmap;
        const D2D1_BITMAP_PROPERTIES1 target_properties =
            D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                    D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f,
                96.0f);
        if (FAILED(context->CreateBitmap(
                D2D1::SizeU(kBackdropWidth, kBackdropHeight),
                nullptr,
                0,
                &target_properties,
                &bitmap)) ||
            !bitmap) {
            return false;
        }

        ComPtr<ID2D1Image> previous_target;
        context->GetTarget(&previous_target);
        context->SetTarget(bitmap.Get());
        context->BeginDraw();

        // Cielo: degradado vertical noche→violeta→magenta→naranja con el
        // mar nocturno justo debajo del horizonte.
        {
            ComPtr<ID2D1GradientStopCollection> sky_stops;
            const D2D1_GRADIENT_STOP stops[] = {
                {0.00f, D2D1::ColorF(0.055f, 0.020f, 0.130f, 1.0f)},
                {0.34f, D2D1::ColorF(0.170f, 0.055f, 0.300f, 1.0f)},
                {0.55f, D2D1::ColorF(0.480f, 0.090f, 0.380f, 1.0f)},
                {0.68f, D2D1::ColorF(0.910f, 0.230f, 0.330f, 1.0f)},
                {0.74f, D2D1::ColorF(1.000f, 0.478f, 0.184f, 1.0f)},
                {0.745f, D2D1::ColorF(0.070f, 0.030f, 0.120f, 1.0f)},
                {1.00f, D2D1::ColorF(0.030f, 0.012f, 0.060f, 1.0f)},
            };
            if (SUCCEEDED(context->CreateGradientStopCollection(
                    stops,
                    ARRAYSIZE(stops),
                    D2D1_GAMMA_2_2,
                    D2D1_EXTEND_MODE_CLAMP,
                    &sky_stops)) &&
                sky_stops) {
                ComPtr<ID2D1LinearGradientBrush> sky;
                if (SUCCEEDED(context->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(0.0f, 0.0f),
                            D2D1::Point2F(0.0f, kHeight)),
                        sky_stops.Get(),
                        &sky)) &&
                    sky) {
                    context->FillRectangle(
                        D2D1::RectF(0, 0, kWidth, kHeight), sky.Get());
                }
            }
        }

        // Sol retro: disco con degradado cálido en un bitmap aparte, rayas
        // recortadas con PrimitiveBlend MIN (alpha 0) y composición final
        // sobre el cielo con su halo radial.
        {
            constexpr UINT kSunEdge = 256;
            ComPtr<ID2D1Bitmap1> sun;
            if (SUCCEEDED(context->CreateBitmap(
                    D2D1::SizeU(kSunEdge, kSunEdge),
                    nullptr,
                    0,
                    &target_properties,
                    &sun)) &&
                sun) {
                ComPtr<ID2D1Image> previous_sun_target;
                context->GetTarget(&previous_sun_target);
                context->SetTarget(sun.Get());
                context->BeginDraw();
                ComPtr<ID2D1GradientStopCollection> sun_stops;
                const D2D1_GRADIENT_STOP stops[] = {
                    {0.00f, D2D1::ColorF(1.000f, 0.878f, 0.541f, 1.0f)},
                    {0.52f, D2D1::ColorF(1.000f, 0.541f, 0.239f, 1.0f)},
                    {1.00f, D2D1::ColorF(1.000f, 0.353f, 0.227f, 1.0f)},
                };
                if (SUCCEEDED(context->CreateGradientStopCollection(
                        stops,
                        ARRAYSIZE(stops),
                        D2D1_GAMMA_2_2,
                        D2D1_EXTEND_MODE_CLAMP,
                        &sun_stops)) &&
                    sun_stops) {
                    ComPtr<ID2D1LinearGradientBrush> disc;
                    if (SUCCEEDED(context->CreateLinearGradientBrush(
                            D2D1::LinearGradientBrushProperties(
                                D2D1::Point2F(0.0f, 0.0f),
                                D2D1::Point2F(0.0f, static_cast<float>(kSunEdge))),
                            sun_stops.Get(),
                            &disc)) &&
                        disc) {
                        context->FillEllipse(
                            D2D1::Ellipse(
                                D2D1::Point2F(
                                    kSunEdge * 0.5f, kSunEdge * 0.5f),
                                kSunEdge * 0.5f - 1.0f,
                                kSunEdge * 0.5f - 1.0f),
                            disc.Get());
                    }
                }
                // Rayas cada vez más gruesas hacia abajo (sol retro).
                ComPtr<ID2D1SolidColorBrush> cut;
                if (SUCCEEDED(context->CreateSolidColorBrush(
                        D2D1::ColorF(0, 0, 0, 0), &cut)) &&
                    cut) {
                    context->SetPrimitiveBlend(
                        D2D1_PRIMITIVE_BLEND_MIN);
                    float y = kSunEdge * 0.52f;
                    float gap = 3.0f;
                    while (y < static_cast<float>(kSunEdge)) {
                        context->FillRectangle(
                            D2D1::RectF(
                                0, y, static_cast<float>(kSunEdge), y + gap),
                            cut.Get());
                        y += gap * 2.6f;
                        gap += 1.5f;
                    }
                    context->SetPrimitiveBlend(
                        D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
                }
                context->EndDraw();
                context->SetTarget(previous_sun_target.Get());

                // Halo radial detrás del sol sobre el cielo.
                ComPtr<ID2D1GradientStopCollection> glow_stops;
                const D2D1_GRADIENT_STOP halo_stops[] = {
                    {0.00f, D2D1::ColorF(1.0f, 0.42f, 0.20f, 0.55f)},
                    {0.55f, D2D1::ColorF(1.0f, 0.32f, 0.24f, 0.20f)},
                    {1.00f, D2D1::ColorF(1.0f, 0.30f, 0.24f, 0.0f)},
                };
                if (SUCCEEDED(context->CreateGradientStopCollection(
                        halo_stops,
                        ARRAYSIZE(halo_stops),
                        D2D1_GAMMA_2_2,
                        D2D1_EXTEND_MODE_CLAMP,
                        &glow_stops)) &&
                    glow_stops) {
                    const float glow_radius = kHeight * 0.42f;
                    ComPtr<ID2D1RadialGradientBrush> glow;
                    if (SUCCEEDED(context->CreateRadialGradientBrush(
                            D2D1::RadialGradientBrushProperties(
                                D2D1::Point2F(kWidth * 0.5f, kHorizon),
                                D2D1::Point2F(0, 0),
                                glow_radius,
                                glow_radius),
                            glow_stops.Get(),
                            &glow)) &&
                        glow) {
                        context->FillEllipse(
                            D2D1::Ellipse(
                                D2D1::Point2F(kWidth * 0.5f, kHorizon),
                                glow_radius,
                                glow_radius),
                            glow.Get());
                    }
                }
                // Disco: dos tercios sobre el horizonte, un tercio sumergido.
                const float sun_diameter = kHeight * 0.34f;
                const D2D1_RECT_F sun_destination = D2D1::RectF(
                    kWidth * 0.5f - sun_diameter * 0.5f,
                    kHorizon - sun_diameter * 0.66f,
                    kWidth * 0.5f + sun_diameter * 0.5f,
                    kHorizon + sun_diameter * 0.34f);
                context->DrawBitmap(sun.Get(), &sun_destination);
            }
        }

        // Mar nocturno: repintar bajo el horizonte para tapar el sol
        // sumergido y luego dibujar el reflejo.
        {
            ComPtr<ID2D1GradientStopCollection> sea_stops;
            const D2D1_GRADIENT_STOP stops[] = {
                {0.00f, D2D1::ColorF(0.070f, 0.030f, 0.120f, 1.0f)},
                {1.00f, D2D1::ColorF(0.030f, 0.012f, 0.060f, 1.0f)},
            };
            if (SUCCEEDED(context->CreateGradientStopCollection(
                    stops,
                    ARRAYSIZE(stops),
                    D2D1_GAMMA_2_2,
                    D2D1_EXTEND_MODE_CLAMP,
                    &sea_stops)) &&
                sea_stops) {
                ComPtr<ID2D1LinearGradientBrush> sea;
                if (SUCCEEDED(context->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(0.0f, kHorizon),
                            D2D1::Point2F(0.0f, kHeight)),
                        sea_stops.Get(),
                        &sea)) &&
                    sea) {
                    context->FillRectangle(
                        D2D1::RectF(0, kHorizon, kWidth, kHeight),
                        sea.Get());
                }
            }
            // Reflejo: trazos naranjas que se disipan bajo el sol.
            ComPtr<ID2D1SolidColorBrush> streak;
            if (SUCCEEDED(context->CreateSolidColorBrush(
                    D2D1::ColorF(1.0f, 0.478f, 0.184f, 1.0f), &streak)) &&
                streak) {
                uint32_t seed = 0x9E3779B9u;
                for (int i = 0; i < 16; ++i) {
                    const float y =
                        kHorizon + 3.0f + i * 7.0f;
                    const float fade =
                        0.42f * (1.0f - static_cast<float>(i) / 16.0f);
                    const float half_width =
                        (16.0f - static_cast<float>(i)) * 4.0f *
                        (0.55f + static_cast<float>(vice_rand(seed) % 100) /
                                      160.0f);
                    const float center =
                        kWidth * 0.5f +
                        (static_cast<float>(
                             static_cast<int>(vice_rand(seed) % 100) - 50) *
                         0.6f);
                    streak->SetColor(D2D1::ColorF(
                        1.0f, 0.478f, 0.184f, fade));
                    context->FillRectangle(
                        D2D1::RectF(
                            center - half_width, y,
                            center + half_width, y + 2.0f),
                        streak.Get());
                }
            }
        }

        // Estrellas en el cielo alto.
        {
            ComPtr<ID2D1SolidColorBrush> star;
            if (SUCCEEDED(context->CreateSolidColorBrush(
                    D2D1::ColorF(1, 1, 1, 1), &star)) &&
                star) {
                uint32_t seed = 0x85EBCA6Bu;
                for (int i = 0; i < 120; ++i) {
                    const float x = static_cast<float>(
                        vice_rand(seed) % kBackdropWidth);
                    const float y = static_cast<float>(
                        vice_rand(seed) % (kBackdropHeight * 4 / 10));
                    const float size =
                        1.0f + static_cast<float>(vice_rand(seed) % 100) /
                                    66.0f;
                    const float alpha =
                        0.22f + static_cast<float>(vice_rand(seed) % 100) /
                                     150.0f;
                    star->SetColor(D2D1::ColorF(
                        0.95f, 0.90f, 1.0f, alpha));
                    context->FillRectangle(
                        D2D1::RectF(x, y, x + size, y + size),
                        star.Get());
                }
            }
        }

        context->EndDraw();
        context->SetTarget(previous_target.Get());

        ComPtr<ID3D11ShaderResourceView> view;
        SIZE size{};
        if (!bitmap_to_view_locked(bitmap, &view, &size)) {
            return false;
        }
        vice_backdrop_view = std::move(view);
        vice_backdrop_size = size;
        return true;
    }

    bool make_vice_glow_locked() {
        auto* context = graphics ? graphics->d2d_context() : nullptr;
        if (!context) return false;
        constexpr UINT kGlowEdge = 256;
        ComPtr<ID2D1Bitmap1> bitmap;
        const D2D1_BITMAP_PROPERTIES1 properties =
            D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                    D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f,
                96.0f);
        if (FAILED(context->CreateBitmap(
                D2D1::SizeU(kGlowEdge, kGlowEdge),
                nullptr,
                0,
                &properties,
                &bitmap)) ||
            !bitmap) {
            return false;
        }
        ComPtr<ID2D1Image> previous_target;
        context->GetTarget(&previous_target);
        context->SetTarget(bitmap.Get());
        context->BeginDraw();
        ComPtr<ID2D1GradientStopCollection> stops_collection;
        const D2D1_GRADIENT_STOP stops[] = {
            {0.00f, D2D1::ColorF(1.0f, 0.62f, 0.30f, 0.85f)},
            {0.45f, D2D1::ColorF(1.0f, 0.45f, 0.25f, 0.32f)},
            {1.00f, D2D1::ColorF(1.0f, 0.45f, 0.25f, 0.0f)},
        };
        if (SUCCEEDED(context->CreateGradientStopCollection(
                stops,
                ARRAYSIZE(stops),
                D2D1_GAMMA_2_2,
                D2D1_EXTEND_MODE_CLAMP,
                &stops_collection)) &&
            stops_collection) {
            ComPtr<ID2D1RadialGradientBrush> glow;
            if (SUCCEEDED(context->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties(
                        D2D1::Point2F(
                            kGlowEdge * 0.5f, kGlowEdge * 0.5f),
                        D2D1::Point2F(0, 0),
                        kGlowEdge * 0.5f,
                        kGlowEdge * 0.5f),
                    stops_collection.Get(),
                    &glow)) &&
                glow) {
                context->FillRectangle(
                    D2D1::RectF(
                        0, 0,
                        static_cast<float>(kGlowEdge),
                        static_cast<float>(kGlowEdge)),
                    glow.Get());
            }
        }
        context->EndDraw();
        context->SetTarget(previous_target.Get());
        ComPtr<ID3D11ShaderResourceView> view;
        if (!bitmap_to_view_locked(bitmap, &view, nullptr)) {
            return false;
        }
        vice_glow_view = std::move(view);
        return true;
    }

    void ensure_vice_backdrop_locked() {
        // La imagen del usuario (si la hay) tiene prioridad.
        if (background_view) return;
        if (vice_backdrop_view) {
            if (!vice_glow_view) make_vice_glow_locked();
            return;
        }
        if (vice_backdrop_failed_) return;
        if (make_vice_backdrop_locked()) {
            make_vice_glow_locked();
        } else {
            // Generación fallida (sin contexto D2D, memoria): no reintentar
            // en cada frame; la vista cae al color de fondo del clear.
            vice_backdrop_failed_ = true;
        }
    }

    void append_vice_backdrop(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches) const {
        if (!vice_backdrop_view) return;
        const float backdrop_depth = 1600.0f;
        const float focal = viewport.Height /
            (2.0f * std::tan(kFieldOfViewDegrees * kPi / 360.0f));
        const float half_x = viewport.Width * 0.5f * backdrop_depth / focal;
        const float half_y = viewport.Height * 0.5f * backdrop_depth / focal;
        const float alpha = static_cast<float>(std::clamp(
            config.immersive.background_opacity, 0.0, 1.0));

        // Recorte por aspecto (como la imagen del usuario): en pantallas
        // anchas se recorta el cielo a los lados; en pantallas altas se
        // ancla el recorte al horizonte para que el sol nunca salga de
        // encuadre.
        float u0 = 0.0f;
        float u1 = 1.0f;
        float v0 = 0.0f;
        float v1 = 1.0f;
        if (vice_backdrop_size.cx > 0 && vice_backdrop_size.cy > 0 &&
            viewport.Width > 0.0f && viewport.Height > 0.0f) {
            const float image_aspect =
                (float)vice_backdrop_size.cx / (float)vice_backdrop_size.cy;
            const float screen_aspect = viewport.Width / viewport.Height;
            if (image_aspect > screen_aspect) {
                const float crop = screen_aspect / image_aspect;
                u0 = (1.0f - crop) * 0.5f;
                u1 = 1.0f - u0;
            } else {
                const float crop = image_aspect / screen_aspect;
                v1 = 0.96f;
                v0 = v1 - crop;
                if (v0 < 0.0f) v0 = 0.0f;
            }
        }
        const Vertex tl{
            {-half_x, half_y, backdrop_depth}, {u0, v0},
            {1.0f, 1.0f, 1.0f, alpha}};
        const Vertex tr{
            {half_x, half_y, backdrop_depth}, {u1, v0},
            {1.0f, 1.0f, 1.0f, alpha}};
        const Vertex br{
            {half_x, -half_y, backdrop_depth}, {u1, v1},
            {1.0f, 1.0f, 1.0f, alpha}};
        const Vertex bl{
            {-half_x, -half_y, backdrop_depth}, {u0, v1},
            {1.0f, 1.0f, 1.0f, alpha}};
        const UINT first = static_cast<UINT>(vertices.size());
        vertices.insert(vertices.end(), {tl, tr, br, tl, br, bl});
        batches.push_back({first, 6, vice_backdrop_view.Get()});

        // Halo del sol que respira: textura radial naranja centrada en el
        // sol visible del atardecer (centro del disco sobre el horizonte),
        // con la posición mapeada al mismo recorte UV del fondo.
        if (!vice_glow_view || u1 <= u0 || v1 <= v0) return;
        const float glow_depth = backdrop_depth - 12.0f;
        const float glow_half = half_y * 0.85f;
        const float sun_u = (0.5f - u0) / (u1 - u0);
        const float sun_v = (0.615f - v0) / (v1 - v0);
        const float sun_x = -half_x + sun_u * 2.0f * half_x;
        const float sun_y = half_y - sun_v * 2.0f * half_y;
        const float pulse = vice_breath(GetTickCount64());
        const float glow_alpha = 0.22f + 0.16f * pulse;
        const Vertex gtl{
            {sun_x - glow_half, sun_y + glow_half * 0.75f, glow_depth},
            {0.0f, 0.0f},
            {1.0f, 1.0f, 1.0f, glow_alpha}};
        const Vertex gtr{
            {sun_x + glow_half, sun_y + glow_half * 0.75f, glow_depth},
            {1.0f, 0.0f},
            {1.0f, 1.0f, 1.0f, glow_alpha}};
        const Vertex gbr{
            {sun_x + glow_half, sun_y - glow_half * 0.75f, glow_depth},
            {1.0f, 1.0f},
            {1.0f, 1.0f, 1.0f, glow_alpha}};
        const Vertex gbl{
            {sun_x - glow_half, sun_y - glow_half * 0.75f, glow_depth},
            {0.0f, 1.0f},
            {1.0f, 1.0f, 1.0f, glow_alpha}};
        const UINT glow_first = static_cast<UINT>(vertices.size());
        vertices.insert(vertices.end(), {gtl, gtr, gbr, gtl, gbr, gbl});
        batches.push_back({glow_first, 6, vice_glow_view.Get()});
    }

    void append_backdrop_quad(
        std::vector<Vertex>& vertices,
        std::vector<DrawBatch>& batches) const {
        if (!background_view) return;
        const float backdrop_depth = 1600.0f;
        const float focal = viewport.Height /
            (2.0f * std::tan(kFieldOfViewDegrees * kPi / 360.0f));
        const float half_x = viewport.Width * 0.5f * backdrop_depth / focal;
        const float half_y = viewport.Height * 0.5f * backdrop_depth / focal;
        float u0 = 0.0f;
        float u1 = 1.0f;
        float v0 = 0.0f;
        float v1 = 1.0f;
        if (background_size.cx > 0 && background_size.cy > 0 &&
            viewport.Width > 0.0f && viewport.Height > 0.0f) {
            const float image_aspect =
                (float)background_size.cx / (float)background_size.cy;
            const float screen_aspect = viewport.Width / viewport.Height;
            if (image_aspect > screen_aspect) {
                const float crop = screen_aspect / image_aspect;
                u0 = (1.0f - crop) * 0.5f;
                u1 = 1.0f - u0;
            } else {
                const float crop = image_aspect / screen_aspect;
                v0 = (1.0f - crop) * 0.5f;
                v1 = 1.0f - v0;
            }
        }
        const float alpha = static_cast<float>(std::clamp(
            config.immersive.background_opacity, 0.0, 1.0));
        const Vertex tl{{-half_x, half_y, backdrop_depth}, {u0, v0},
                        {1.0f, 1.0f, 1.0f, alpha}};
        const Vertex tr{{half_x, half_y, backdrop_depth}, {u1, v0},
                        {1.0f, 1.0f, 1.0f, alpha}};
        const Vertex br{{half_x, -half_y, backdrop_depth}, {u1, v1},
                        {1.0f, 1.0f, 1.0f, alpha}};
        const Vertex bl{{-half_x, -half_y, backdrop_depth}, {u0, v1},
                        {1.0f, 1.0f, 1.0f, alpha}};
        const UINT first = static_cast<UINT>(vertices.size());
        vertices.insert(vertices.end(), {tl, tr, br, tl, br, bl});
        batches.push_back({first, 6, background_view.Get()});
    }

    POINT project_point(const Point3& point) const {
        const float focal = viewport.Height /
            (2.0f * std::tan(kFieldOfViewDegrees * kPi / 360.0f));
        const float safe_z = std::max(1.0f, point.z);
        return {
            static_cast<LONG>(std::lround(
                viewport.Width * 0.5f + focal * point.x / safe_z)),
            static_cast<LONG>(std::lround(
                viewport.Height * 0.5f - focal * point.y / safe_z)),
        };
    }

    HitCard make_hit_card(const VisibleCard& card) const {
        const float half_width = card.pose.width * 0.5f;
        const float half_height = card.pose.height * 0.5f;
        return {
            {
                project_point(card_point(card.pose, -half_width, half_height)),
                project_point(card_point(card.pose, half_width, half_height)),
                project_point(card_point(card.pose, half_width, -half_height)),
                project_point(card_point(card.pose, -half_width, -half_height)),
            },
            card.item_index,
            card.pose.center_z,
        };
    }

    void tick_and_render() {
        if (!visible || !graphics || !graphics->valid()) return;
        const auto now = std::chrono::steady_clock::now();
        const float delta_seconds = std::clamp(
            std::chrono::duration<float>(now - last_frame_time).count(),
            0.0f, 0.05f);
        last_frame_time = now;
        if (animating) {
            transition += delta_seconds / kTransitionSeconds;
            if (transition >= 1.0f) {
                selected_index = static_cast<size_t>(wrapped_index(
                    static_cast<int>(selected_index) + direction));
                transition = 0.0f;
                direction = 0;
                animating = false;
                if (pending_steps_ != 0) {
                    // Chain the queued navigation so fast bursts keep
                    // advancing one card at a time.
                    direction = pending_steps_ > 0 ? 1 : -1;
                    pending_steps_ -= direction;
                    transition = 0.0f;
                    animating = true;
                    sync_visible_captures();
                }
            }
            // At the halfway point the outgoing card is replaced by the
            // incoming one. Synchronizing here keeps exactly three WGC
            // sessions alive throughout the transition.
            sync_visible_captures();
            render_requested = true;
        }
        if (config.immersive.overlays_on_settle) {
            // Alpha de las capas: aparece al asentarse el carrusel (sin
            // animación, sin pasos en cola y sin arrastre en curso) y
            // desaparece al navegar. Con fundido relaja suave; sin él, cambia
            // de golpe.
            const bool settled =
                !animating && pending_steps_ == 0 && !dragging;
            const float target = settled ? 1.0f : 0.0f;
            if (overlay_alpha_ != target) {
                if (config.immersive.overlays_fade) {
                    constexpr float kOverlayFadeSeconds = 0.28f;
                    const float step = delta_seconds / kOverlayFadeSeconds;
                    overlay_alpha_ = target > overlay_alpha_
                        ? std::min(target, overlay_alpha_ + step)
                        : std::max(target, overlay_alpha_ - step);
                } else {
                    overlay_alpha_ = target;
                }
                render_requested = true;
            }
        }
        const ULONGLONG tick = GetTickCount64();
        if (tick - last_refresh_ms >= 1000) {
            last_refresh_ms = tick;
            refresh_items();
            render_requested = true;
        }
        // Atardecer Vice activo: el halo del sol respira, así que la vista
        // mantiene un ritmo de repintado ambiental (~30 fps) aunque nada se
        // mueva; sin él, el render solo ocurre al navegar o cambiar capas.
        if (!render_requested && vice_backdrop_view) {
            if (tick - last_ambient_ms_ >= 33) {
                last_ambient_ms_ = tick;
                render_requested = true;
            }
        }
        if (render_requested) render();
    }

    void render() {
        if (!visible || !render_target || !depth_view || items.empty()) return;
        std::vector<VisibleCard> cards = visible_cards();
        if (cards.empty()) return;
        update_visible_frames(cards);

        const auto selected = std::min_element(
            cards.begin(), cards.end(),
            [](const VisibleCard& left, const VisibleCard& right) {
                return std::abs(left.slot) < std::abs(right.slot);
            });
        const Pose selected_pose = selected->pose;
        const size_t selected_item_index = selected->item_index;
        std::sort(
            cards.begin(), cards.end(),
            [](const VisibleCard& left, const VisibleCard& right) {
                return left.pose.center_z > right.pose.center_z;
            });

        const bool show_name = config.thumb.show_name;
        const bool show_ram = config.thumb.show_ram_counter;
        // Modo "capas al detenerse": nombre/RAM/X no acompañan a las figuras;
        // aparecen solo sobre la tarjeta centrada cuando el carrusel se
        // asienta, con el alpha de fundido (o 1.0 fijo si el modo está apagado).
        const bool settle_mode = config.immersive.overlays_on_settle;
        const float layer_alpha = settle_mode ? overlay_alpha_ : 1.0f;
        const bool layers_active = layer_alpha > 0.01f;
        auto layers_visible_for = [&](const VisibleCard& card) {
            return !settle_mode ||
                (card.item_index == selected_item_index && layers_active);
        };

        struct CardDraw {
            const VisibleCard* card{};
            OverlayPack pack;
            std::wstring name_text;
        };
        std::vector<CardDraw> draws;
        draws.reserve(cards.size());
        for (const VisibleCard& card : cards) {
            Item& item = items[card.item_index];
            std::wstring name_text;
            if (show_name && layers_visible_for(card)) {
                name_text = item.source.title.empty()
                    ? item.source.process
                    : item.source.title;
                // 48 caracteres: con la banda flotante (1.6x del ancho de la
                // figura) cabe en una línea; con placa, en las dos que
                // soporta la banda sin cortar nada.
                if (name_text.size() > 48) {
                    name_text.resize(47);
                    name_text += L"\x2026";
                }
            }
            const float card_scale =
                (std::max)(1.0f, card.pose.width) / 220.0f;
            const int lines = name_text.empty()
                ? 1
                : measure_name_lines(
                    name_text,
                    name_band_width((std::max)(1.0f, card.pose.width)),
                    14.0f * card_scale);
            CardDraw draw{
                &card,
                build_overlay_layout(card.pose, lines),
                std::move(name_text)};
            if (show_ram && layers_visible_for(card)) {
                const ULONGLONG now = GetTickCount64();
                if (item.ram_text_ms_ == 0 ||
                    now - item.ram_text_ms_ >= 1000) {
                    item.ram_text_ms_ = now;
                    // Polled before taking the context mutex: publish_frame
                    // only try_locks it, so OpenProcess/GetProcessMemoryInfo
                    // under the lock makes the daemon drop live frames right
                    // when there is the most rasterization to do.
                    const uint64_t bytes =
                        process_working_set_bytes(item.source.pid);
                    item.overlay_ram_text_ = bytes > 0
                        ? format_ram_value(bytes)
                        : L"\x2014";
                }
            }
            draws.push_back(std::move(draw));
        }

        const bool reflection = config.immersive.reflection_enabled;
        const bool show_close = config.thumb.show_close_btn;

        HRESULT presented = S_OK;
        {
            std::lock_guard<std::mutex> context_lock(
                graphics->context_mutex());
            ensure_background_texture_locked();
            ensure_vice_backdrop_locked();
            ensure_card_fallback_texture_locked();
            for (const CardDraw& draw : draws) {
                if (!layers_visible_for(*draw.card)) continue;
                Item& item = items[draw.card->item_index];
                const float scale = draw.card->pose.width / 220.0f;
                // The text rasterization itself still needs the shared D2D
                // device context, so it stays under the lock; everything
                // that does not depend on it (RAM polling, caption strings)
                // was prepared before taking the mutex.
                if (show_name) {
                    ensure_overlay_texture_locked(
                        item.overlay_name_text_,
                        item.overlay_name_px_,
                        item.overlay_name_texture_,
                        item.overlay_name_view_,
                        draw.name_text,
                        draw.pack.name,
                        14.0f * scale,
                        true);
                }
                if (show_ram) {
                    ensure_overlay_texture_locked(
                        item.overlay_ram_text_,
                        item.overlay_ram_px_,
                        item.overlay_ram_texture_,
                        item.overlay_ram_view_,
                        item.overlay_ram_text_,
                        draw.pack.ram,
                        13.0f * scale,
                        false);
                }
            }

            std::vector<Vertex> vertices;
            std::vector<DrawBatch> batches;
            vertices.reserve(420);
            batches.reserve(48);
            if (background_view) {
                append_backdrop_quad(vertices, batches);
            } else {
                // Sin imagen del usuario: atardecer Vice (GTA VI)
                // procedural con sol que respira.
                append_vice_backdrop(vertices, batches);
            }
            for (const CardDraw& draw : draws) {
                const VisibleCard& card = *draw.card;
                const Item& item = items[card.item_index];
                if (reflection) {
                    append_card_image(
                        vertices, batches, card.pose, item, 0.065f, true);
                }
                append_card_body(vertices, batches, card.pose);
                append_card_image(vertices, batches, card.pose, item);
                if (!layers_visible_for(card)) continue;
                if (show_name && draw.pack.name.valid &&
                    item.overlay_name_view_) {
                    append_overlay_texture(
                        vertices, batches, card.pose, draw.pack.name,
                        -1.5f, item.overlay_name_view_.Get(), layer_alpha);
                }
                if (show_ram && draw.pack.ram.valid &&
                    item.overlay_ram_view_) {
                    append_overlay_texture(
                        vertices, batches, card.pose, draw.pack.ram,
                        -1.55f, item.overlay_ram_view_.Get(), layer_alpha);
                }
                if (show_close && draw.pack.close.valid) {
                    append_close_x(
                        vertices, batches, card.pose, draw.pack.close,
                        layer_alpha);
                }
            }
            if (config.immersive.show_border) {
                append_selection_frame(vertices, batches, selected_pose);
            }

            ID3D11DeviceContext* context = graphics->immediate_context();
            if (!context || vertices.empty()) return;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(
                    vertex_buffer.Get(), 0,
                    D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                return;
            }
            memcpy(
                mapped.pData,
                vertices.data(),
                vertices.size() * sizeof(Vertex));
            context->Unmap(vertex_buffer.Get(), 0);

            const float aspect = viewport.Width / viewport.Height;
            const XMMATRIX view = XMMatrixLookAtLH(
                XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f),
                XMVectorSet(0.0f, 0.0f, 1000.0f, 1.0f),
                XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
            const XMMATRIX projection = XMMatrixPerspectiveFovLH(
                kFieldOfViewDegrees * kPi / 180.0f,
                aspect,
                10.0f,
                8000.0f);
            SceneConstants constants{};
            XMStoreFloat4x4(&constants.view_projection, view * projection);
            context->UpdateSubresource(
                constant_buffer.Get(), 0, nullptr, &constants, 0, 0);

            const float background_alpha = static_cast<float>(std::clamp(
                config.immersive.background_opacity, 0.0, 1.0));
            const uint32_t background_color =
                config.immersive.background_color;
            const float clear[] = {
                argb_r(background_color) / 255.0f * background_alpha,
                argb_g(background_color) / 255.0f * background_alpha,
                argb_b(background_color) / 255.0f * background_alpha,
                background_alpha,
            };
            context->ClearRenderTargetView(render_target.Get(), clear);
            context->ClearDepthStencilView(
                depth_view.Get(),
                D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                1.0f, 0);

            const UINT stride = sizeof(Vertex);
            const UINT offset = 0;
            ID3D11Buffer* vertex = vertex_buffer.Get();
            ID3D11Buffer* constants_buffer = constant_buffer.Get();
            ID3D11SamplerState* active_sampler = sampler.Get();
            ID3D11RenderTargetView* target = render_target.Get();
            context->OMSetRenderTargets(1, &target, depth_view.Get());
            context->OMSetBlendState(blend_state.Get(), nullptr, 0xFFFFFFFFu);
            context->RSSetState(rasterizer.Get());
            context->RSSetViewports(1, &viewport);
            context->IASetInputLayout(input_layout.Get());
            context->IASetPrimitiveTopology(
                D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->IASetVertexBuffers(0, 1, &vertex, &stride, &offset);
            context->VSSetShader(vertex_shader.Get(), nullptr, 0);
            context->VSSetConstantBuffers(0, 1, &constants_buffer);
            context->PSSetShader(pixel_shader.Get(), nullptr, 0);
            context->PSSetSamplers(0, 1, &active_sampler);
            for (const DrawBatch& batch : batches) {
                ID3D11ShaderResourceView* texture = batch.texture;
                context->PSSetShaderResources(0, 1, &texture);
                context->Draw(batch.count, batch.first);
            }
            ID3D11ShaderResourceView* no_texture = nullptr;
            context->PSSetShaderResources(0, 1, &no_texture);
            // Sin espera de vsync: Present(1, 0) bloquearía al hilo UI (dueño
            // de los hooks LL) hasta el siguiente blank; el ritmo ya lo marca
            // kRenderTimer (16 ms).
            presented = swap_chain->Present(0, 0);
        }
        if (FAILED(presented)) {
            // Recovery can rebuild the shared graphics device, so it must run
            // after releasing the immediate-context mutex.
            graphics->report_device_error(presented);
            if (events) events->on_immersive_device_lost();
            // Cortar la petición de render pendiente: sin esto el
            // kRenderTimer re-renderizaría contra el dispositivo muerto cada
            // 16 ms (y re-notificaría device-lost) hasta que alguien oculte
            // la vista. La ruta análoga del window_proc (WM_STAGE_DEVICE_LOST)
            // tampoco oculta: solo marca el estado para que el próximo
            // ensure_window() reconstruya.
            render_requested = false;
            return;
        }

        last_hits.clear();
        last_hits.reserve(cards.size() * 2);
        for (const VisibleCard& card : cards) {
            last_hits.push_back(make_hit_card(card));
            if (show_close && layers_visible_for(card)) {
                const OverlayPack pack = build_overlay_layout(card.pose);
                if (pack.close.valid) {
                    HitCard hit{};
                    hit.item_index = card.item_index;
                    hit.depth = card.pose.center_z;
                    hit.close_button = true;
                    hit.polygon = {
                        project_point(card_point(
                            card.pose, pack.close.x0, pack.close.y1)),
                        project_point(card_point(
                            card.pose, pack.close.x1, pack.close.y1)),
                        project_point(card_point(
                            card.pose, pack.close.x1, pack.close.y0)),
                        project_point(card_point(
                            card.pose, pack.close.x0, pack.close.y0)),
                    };
                    last_hits.push_back(hit);
                }
            }
        }
        render_requested = animating;
    }

    HINSTANCE instance{};
    HWND controller_window{};
    std::shared_ptr<GraphicsDevice> graphics;
    ImmersiveCarouselEvents* events{};
    Config config{};
    HWND window{};
    RECT overlay_rect{};
    bool visible{};
    // Cierto solo cuando ventana y recursos GPU están operativos a la vez;
    // visible solo puede volverse true si gpu_ready lo fue antes.
    bool gpu_ready{};
    bool shutting_down{};
    bool render_requested{};
    bool animating{};
    int direction{};
    int pending_steps_{};
    float transition{};
    size_t selected_index{};
    bool dragging{};
    int drag_start_x{};
    int drag_start_y{};
    int drag_current_x{};
    // Deduplicación de WM_CLOSE sobre la misma X: con CS_DBLCLKS, el UP del
    // primer clic pasa por close_at() y el WM_LBUTTONDBLCLK posterior por
    // activate_at(); ambos pedirían cerrar el mismo origen dos veces.
    HWND last_close_post_hwnd_{};
    ULONGLONG last_close_post_ms_{};
    // Alpha 0..1 de las capas (nombre/RAM/X) en el modo "solo al detenerse":
    // relaja hacia 1 cuando el carrusel se asienta y hacia 0 al navegar.
    float overlay_alpha_{};
    ULONGLONG last_refresh_ms{};
    std::chrono::steady_clock::time_point last_frame_time{};
    std::vector<Item> items;
    std::vector<HitCard> last_hits;
    std::map<uint64_t, ParkedCapture> parked_captures_;

    ComPtr<IDXGISwapChain1> swap_chain;
    ComPtr<IDCompositionTarget> composition_target;
    ComPtr<IDCompositionVisual> composition_visual;
    ComPtr<ID3D11RenderTargetView> render_target;
    ComPtr<ID3D11DepthStencilView> depth_view;
    ComPtr<ID3D11VertexShader> vertex_shader;
    ComPtr<ID3D11PixelShader> pixel_shader;
    ComPtr<ID3D11InputLayout> input_layout;
    ComPtr<ID3D11Buffer> vertex_buffer;
    ComPtr<ID3D11Buffer> constant_buffer;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11BlendState> blend_state;
    ComPtr<ID3D11RasterizerState> rasterizer;
    ComPtr<ID3D11ShaderResourceView> white_view;
    D3D11_VIEWPORT viewport{};

    ComPtr<IWICImagingFactory> wic_factory_;
    ComPtr<ID3D11Texture2D> background_texture;
    ComPtr<ID3D11ShaderResourceView> background_view;
    std::wstring background_cache_path_;
    int background_load_attempts_ = 0;
    ULONGLONG background_retry_after_ms_ = 0;
    SIZE background_size{};
    // Atardecer Vice procedural (GTA VI): fondo generado con D2D cuando el
    // usuario no configura imagen, textura radial del halo del sol, marca
    // de generación fallida (para no reintentar en cada frame) y reloj del
    // ritmo de repintado ambiental.
    ComPtr<ID3D11ShaderResourceView> vice_backdrop_view;
    SIZE vice_backdrop_size{};
    bool vice_backdrop_failed_ = false;
    ComPtr<ID3D11ShaderResourceView> vice_glow_view;
    ULONGLONG last_ambient_ms_ = 0;
    ComPtr<ID3D11ShaderResourceView> card_fallback_view;
    std::wstring card_fallback_cache_path_;
    int card_fallback_attempts_ = 0;
    ULONGLONG card_fallback_retry_after_ms_ = 0;
    SIZE card_fallback_size{};
};

ImmersiveCarousel::ImmersiveCarousel(
    HINSTANCE instance,
    HWND controller_window,
    std::shared_ptr<GraphicsDevice> graphics,
    ImmersiveCarouselEvents* events)
    : impl_(std::make_unique<Impl>(
          instance,
          controller_window,
          std::move(graphics),
          events)) {}

ImmersiveCarousel::~ImmersiveCarousel() = default;

void ImmersiveCarousel::set_config(const Config& config) {
    if (!impl_) return;
    const bool labels_style_changed =
        impl_->config.immersive.floating_labels !=
        config.immersive.floating_labels;
    impl_->config = config;
    if (labels_style_changed) impl_->invalidate_overlay_label_caches();
}

bool ImmersiveCarousel::show() {
    return impl_ && impl_->show();
}

void ImmersiveCarousel::hide() {
    if (impl_) impl_->hide();
}

void ImmersiveCarousel::shutdown() {
    if (impl_) impl_->shutdown();
}

bool ImmersiveCarousel::visible() const {
    return impl_ && impl_->visible;
}

void ImmersiveCarousel::navigate(int direction) {
    if (impl_) impl_->navigate(direction);
}

void ImmersiveCarousel::activate_selected() {
    if (!impl_ || !impl_->visible || impl_->items.empty() || !impl_->events) {
        return;
    }
    const size_t index = (std::min)(
        impl_->selected_index, impl_->items.size() - 1);
    impl_->events->on_immersive_activate(impl_->items[index].source.hwnd);
}

bool ImmersiveCarousel::point_in_overlay(POINT point) const {
    return impl_ && impl_->visible && PtInRect(&impl_->overlay_rect, point) != 0;
}

void ImmersiveCarousel::refresh_windows() {
    if (impl_) impl_->refresh_items();
}

void ImmersiveCarousel::remove_source(HWND source, uint64_t owner_id) {
    if (impl_) impl_->remove_source(source, owner_id);
}

}  // namespace stage
