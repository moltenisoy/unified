#pragma once

#include "FrameMailboxModel.h"

#include <windows.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

struct ID3D11Query;
struct ID3D11Texture2D;
struct D3D11_TEXTURE2D_DESC;

namespace stage {

inline constexpr UINT WM_STAGE_WGC_FRAME   = WM_APP + 800;
inline constexpr UINT WM_STAGE_WGC_CLOSED  = WM_APP + 801;
inline constexpr UINT WM_STAGE_DEVICE_LOST = WM_APP + 802;

class GraphicsDevice;
struct WgcMailboxEpoch;


class WgcFrameLease {
public:
    WgcFrameLease() = default;
    ~WgcFrameLease();

    WgcFrameLease(const WgcFrameLease&) = delete;
    WgcFrameLease& operator=(const WgcFrameLease&) = delete;
    WgcFrameLease(WgcFrameLease&& other) noexcept;
    WgcFrameLease& operator=(WgcFrameLease&& other) noexcept;

    explicit operator bool() const { return texture() != nullptr; }
    ID3D11Texture2D* texture() const;
    ID3D11Query* completion_query() const;
    SIZE size() const;
    const FrameIdentity& identity() const { return identity_; }

    void complete_gpu_read(bool query_submitted);
    void reset();

private:
    friend class WgcCaptureSession;
    WgcFrameLease(std::shared_ptr<WgcMailboxEpoch> epoch,
                  size_t slot,
                  const FrameIdentity& identity,
                  bool completion_query_available);

    std::shared_ptr<WgcMailboxEpoch> epoch_;
    size_t slot_ = static_cast<size_t>(-1);
    FrameIdentity identity_{};
    bool completion_query_available_ = false;
};

class WgcCaptureSession final
    : public std::enable_shared_from_this<WgcCaptureSession> {
public:
    WgcCaptureSession(HWND source_hwnd,
                      DWORD expected_source_pid,
                      uint64_t capture_owner_id,
                      std::shared_ptr<GraphicsDevice> graphics,
                      HWND frame_notify_hwnd,
                      HWND controller_notify_hwnd);
    ~WgcCaptureSession();

    WgcCaptureSession(const WgcCaptureSession&) = delete;
    WgcCaptureSession& operator=(const WgcCaptureSession&) = delete;
    WgcCaptureSession(WgcCaptureSession&&) = delete;
    WgcCaptureSession& operator=(WgcCaptureSession&&) = delete;

    bool start();
    void stop();

    uint64_t session_id() const { return session_id_; }
    bool running() const;

    WgcFrameLease acquire_latest_frame(
        uint64_t after_generation,
        bool require_new_generation = true,
        bool* gpu_busy = nullptr);
    WgcFrameLease acquire_frozen_frame();
    bool has_unconsumed_frame(uint64_t consumed_generation) const;
    SIZE latest_size() const;

    void acknowledge_frame_notification();
    void post_frame_notification_if_needed();
    void set_frame_notifications_enabled(bool enabled);
    void set_frame_copy_enabled(
        bool enabled,
        uint32_t minimum_interval_ms = 0);

private:
    using GraphicsCaptureItem =
        winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
    using Direct3D11CaptureFrame =
        winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame;
    using Direct3D11CaptureFramePool =
        winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
    using GraphicsCaptureSession =
        winrt::Windows::Graphics::Capture::GraphicsCaptureSession;
    using SizeInt32 = winrt::Windows::Graphics::SizeInt32;

    void on_frame_arrived(const Direct3D11CaptureFramePool& sender);
    bool drain_latest_frame(
        const Direct3D11CaptureFramePool& sender,
        Direct3D11CaptureFrame& latest,
        bool& budget_exhausted);
    bool publish_frame(const Direct3D11CaptureFrame& frame);
    void schedule_drain(const Direct3D11CaptureFramePool& sender);
    void on_item_closed();
    bool source_identity_matches() const;

    bool recreate_frame_pool(const SizeInt32& size);
    std::shared_ptr<WgcMailboxEpoch> ensure_epoch(
        const D3D11_TEXTURE2D_DESC& frame_desc);
    std::shared_ptr<WgcMailboxEpoch> create_epoch(
        const D3D11_TEXTURE2D_DESC& frame_desc);
    bool install_epoch(
        const std::shared_ptr<WgcMailboxEpoch>& epoch);
    void retire_active_epoch_locked();
    void collect_retired_epoch_locked();
    void notify_device_lost_once();

    HWND source_hwnd_ = nullptr;
    const DWORD expected_source_pid_;
    const uint64_t capture_owner_id_;
    HWND frame_notify_hwnd_ = nullptr;
    HWND controller_notify_hwnd_ = nullptr;
    std::shared_ptr<GraphicsDevice> graphics_;
    const uint64_t session_id_;


    mutable std::mutex state_mutex_;
    GraphicsCaptureItem item_{nullptr};
    Direct3D11CaptureFramePool frame_pool_{nullptr};
    GraphicsCaptureSession session_{nullptr};
    winrt::event_token frame_arrived_token_{};
    winrt::event_token closed_token_{};
    bool frame_arrived_registered_ = false;
    bool closed_registered_ = false;
    SizeInt32 current_size_{};
    std::shared_ptr<WgcMailboxEpoch> active_epoch_;
    std::shared_ptr<WgcMailboxEpoch> retired_epoch_;
    bool running_ = false;
    bool closed_ = false;

    std::atomic_uint64_t next_frame_generation_{0};
    WriterGate writer_gate_;
    std::atomic_bool drain_active_{false};
    std::atomic_bool drain_requested_{false};
    CoalescedSignal frame_notification_;
    std::atomic_bool frame_notifications_enabled_{true};
    std::atomic_bool frame_copy_enabled_{true};
    std::atomic_uint32_t minimum_copy_interval_ms_{0};
    std::atomic_uint64_t last_copy_ms_{0};
    std::atomic_bool device_lost_notified_{false};
};

}
