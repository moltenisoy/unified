#include "WgcCaptureSession.h"

#include "GraphicsDevice.h"
#include "WgcInterop.h"
#include "common/Win32Util.h"

#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace stage {

namespace {

constexpr size_t kMailboxSlotCount = 3;
constexpr size_t kMaximumDrainFrames = 8;
constexpr ULONGLONG kMaximumDrainMilliseconds = 2;

std::atomic_uint64_t g_next_session_id{1};
std::atomic_uint64_t g_next_capture_epoch{1};

bool same_texture_shape(
    const D3D11_TEXTURE2D_DESC& a,
    const D3D11_TEXTURE2D_DESC& b) {
    return a.Width == b.Width &&
           a.Height == b.Height &&
           a.MipLevels == b.MipLevels &&
           a.ArraySize == b.ArraySize &&
           a.Format == b.Format &&
           a.SampleDesc.Count == b.SampleDesc.Count &&
           a.SampleDesc.Quality == b.SampleDesc.Quality;
}

bool valid_frame_desc(const D3D11_TEXTURE2D_DESC& desc) {
    return desc.Width > 0 &&
           desc.Height > 0 &&
           desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
           desc.MipLevels == 1 &&
           desc.ArraySize == 1 &&
           desc.SampleDesc.Count == 1;
}

bool valid_size(const winrt::Windows::Graphics::SizeInt32& size) {
    return size.Width > 0 && size.Height > 0;
}

void close_frame_noexcept(
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame& frame) {
    if (!frame) return;
    try {
        frame.Close();
    } catch (...) {
    }
    frame = nullptr;
}

}

struct WgcMailboxSlot {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11Query> read_complete_query;
};

struct WgcMailboxEpoch {
    explicit WgcMailboxEpoch(size_t slot_count)
        : state(slot_count), slots(slot_count) {}

    mutable std::mutex mutex;
    FrameMailboxState state;
    std::vector<WgcMailboxSlot> slots;
    D3D11_TEXTURE2D_DESC texture_desc{};
    uint64_t capture_epoch = 0;
    uint64_t graphics_generation = 0;
};

WgcFrameLease::WgcFrameLease(
    std::shared_ptr<WgcMailboxEpoch> epoch,
    size_t slot,
    const FrameIdentity& identity,
    bool completion_query_available)
    : epoch_(std::move(epoch)),
      slot_(slot),
      identity_(identity),
      completion_query_available_(completion_query_available) {}

WgcFrameLease::~WgcFrameLease() {
    reset();
}

WgcFrameLease::WgcFrameLease(WgcFrameLease&& other) noexcept
    : epoch_(std::move(other.epoch_)),
      slot_(other.slot_),
      identity_(other.identity_),
      completion_query_available_(
          other.completion_query_available_) {
    other.slot_ = static_cast<size_t>(-1);
    other.identity_ = {};
    other.completion_query_available_ = false;
}

WgcFrameLease& WgcFrameLease::operator=(
    WgcFrameLease&& other) noexcept {
    if (this == &other) return *this;
    reset();
    epoch_ = std::move(other.epoch_);
    slot_ = other.slot_;
    identity_ = other.identity_;
    completion_query_available_ =
        other.completion_query_available_;
    other.slot_ = static_cast<size_t>(-1);
    other.identity_ = {};
    other.completion_query_available_ = false;
    return *this;
}

ID3D11Texture2D* WgcFrameLease::texture() const {
    if (!epoch_ || slot_ >= epoch_->slots.size()) return nullptr;
    return epoch_->slots[slot_].texture.Get();
}

ID3D11Query* WgcFrameLease::completion_query() const {
    if (!completion_query_available_ ||
        !epoch_ || slot_ >= epoch_->slots.size()) {
        return nullptr;
    }
    return epoch_->slots[slot_].read_complete_query.Get();
}

SIZE WgcFrameLease::size() const {
    if (!epoch_) return {};
    return {
        static_cast<LONG>(epoch_->texture_desc.Width),
        static_cast<LONG>(epoch_->texture_desc.Height),
    };
}

void WgcFrameLease::complete_gpu_read(bool query_submitted) {
    if (!epoch_ || slot_ >= epoch_->slots.size()) {
        epoch_.reset();
        slot_ = static_cast<size_t>(-1);
        identity_ = {};
        completion_query_available_ = false;
        return;
    }
    {
        std::lock_guard<std::mutex> epoch_lock(epoch_->mutex);
        epoch_->state.release_read(slot_, query_submitted);
    }
    epoch_.reset();
    slot_ = static_cast<size_t>(-1);
    identity_ = {};
    completion_query_available_ = false;
}

void WgcFrameLease::reset() {
    complete_gpu_read(false);
}

WgcCaptureSession::WgcCaptureSession(
    HWND source_hwnd,
    DWORD expected_source_pid,
    uint64_t capture_owner_id,
    std::shared_ptr<GraphicsDevice> graphics,
    HWND frame_notify_hwnd,
    HWND controller_notify_hwnd)
    : source_hwnd_(source_hwnd),
      expected_source_pid_(expected_source_pid),
      capture_owner_id_(capture_owner_id),
      frame_notify_hwnd_(frame_notify_hwnd),
      controller_notify_hwnd_(controller_notify_hwnd),
      graphics_(std::move(graphics)),
      session_id_(
          g_next_session_id.fetch_add(1, std::memory_order_relaxed)) {}

WgcCaptureSession::~WgcCaptureSession() {
    stop();
}

bool WgcCaptureSession::source_identity_matches() const {
    if (!source_hwnd_ || !expected_source_pid_ ||
        !IsWindow(source_hwnd_)) {
        return false;
    }
    DWORD process_id = 0;
    const DWORD thread_id =
        GetWindowThreadProcessId(source_hwnd_, &process_id);
    if (!thread_id || process_id != expected_source_pid_) return false;
    DWORD verified_process_id = 0;
    const DWORD verified_thread_id =
        GetWindowThreadProcessId(source_hwnd_, &verified_process_id);
    return IsWindow(source_hwnd_) &&
           verified_thread_id == thread_id &&
           verified_process_id == expected_source_pid_;
}

bool WgcCaptureSession::start() {
    if (!graphics_ || !graphics_->valid()) {
        return false;
    }
    if (!source_identity_matches()) {
        return false;
    }
    if (is_forbidden_thumbnail_source(source_hwnd_)) {
        return false;
    }

    try {
        if (!GraphicsCaptureSession::IsSupported()) {
            return false;
        }
    } catch (...) {
        return false;
    }

    std::unique_lock<std::mutex> state_lock(state_mutex_);
    if (running_) return true;
    writer_gate_.reopen();
    drain_active_.store(false, std::memory_order_release);
    drain_requested_.store(false, std::memory_order_release);
    last_copy_ms_.store(0, std::memory_order_release);
    frame_notification_.acknowledge();

    try {
        using namespace winrt::Windows::Graphics::Capture;
        using namespace winrt::Windows::Graphics::DirectX;

        item_ = create_capture_item_for_window(source_hwnd_);
        if (!item_) return false;
        if (!source_identity_matches()) {
            item_ = nullptr;
            return false;
        }

        current_size_ = item_.Size();
        if (!valid_size(current_size_)) {
            item_ = nullptr;
            return false;
        }

        frame_pool_ = Direct3D11CaptureFramePool::CreateFreeThreaded(
            graphics_->winrt_device(),
            DirectXPixelFormat::B8G8R8A8UIntNormalized,
            static_cast<int32_t>(kMailboxSlotCount),
            current_size_);
        session_ = frame_pool_.CreateCaptureSession(item_);

        const std::weak_ptr<WgcCaptureSession> weak_self =
            shared_from_this();
        frame_arrived_token_ = frame_pool_.FrameArrived(
            [weak_self](
                const Direct3D11CaptureFramePool& sender,
                const winrt::Windows::Foundation::IInspectable&) {
                if (const auto self = weak_self.lock()) {
                    self->on_frame_arrived(sender);
                }
            });
        frame_arrived_registered_ = true;

        closed_token_ = item_.Closed(
            [weak_self](
                const GraphicsCaptureItem&,
                const winrt::Windows::Foundation::IInspectable&) {
                if (const auto self = weak_self.lock()) {
                    self->on_item_closed();
                }
            });
        closed_registered_ = true;

        if (auto session2 =
                session_.try_as<IGraphicsCaptureSession2>()) {
            try {
                session2.IsCursorCaptureEnabled(false);
            } catch (...) {
            }
        }
        if (auto session3 =
                session_.try_as<IGraphicsCaptureSession3>()) {
            try {
                session3.IsBorderRequired(false);
            } catch (...) {
            }
        }

        active_epoch_.reset();
        retired_epoch_.reset();
        next_frame_generation_.store(0, std::memory_order_release);
        running_ = true;
        closed_ = false;
        device_lost_notified_.store(false, std::memory_order_release);
        session_.StartCapture();
        return true;
    } catch (...) {
    }

    running_ = false;
    state_lock.unlock();
    stop();
    return false;
}

void WgcCaptureSession::stop() {
    GraphicsCaptureItem item{nullptr};
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    winrt::event_token frame_token{};
    winrt::event_token closed_token{};
    bool revoke_frame = false;
    bool revoke_closed = false;
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (!running_ && !item_ && !frame_pool_ && !session_) {
            return;
        }
        running_ = false;
        drain_requested_.store(false, std::memory_order_release);
        frame_notification_.acknowledge();

        item = std::move(item_);
        pool = std::move(frame_pool_);
        session = std::move(session_);
        frame_token = frame_arrived_token_;
        closed_token = closed_token_;
        revoke_frame = frame_arrived_registered_;
        revoke_closed = closed_registered_;
        frame_arrived_registered_ = false;
        closed_registered_ = false;
    }


    writer_gate_.close_and_wait(std::chrono::milliseconds(0));
    if (revoke_frame && pool) {
        try {
            pool.FrameArrived(frame_token);
        } catch (...) {
        }
    }
    if (revoke_closed && item) {
        try {
            item.Closed(closed_token);
        } catch (...) {
        }
    }
    if (session) {
        try {
            session.Close();
        } catch (...) {
        }
    }
    if (pool) {
        try {
            pool.Close();
        } catch (...) {
        }
    }

    writer_gate_.close_and_wait();

    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        retire_active_epoch_locked();
        retired_epoch_.reset();
        current_size_ = {};
    }
}

bool WgcCaptureSession::running() const {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    return running_ && !closed_;
}

bool WgcCaptureSession::drain_latest_frame(
    const Direct3D11CaptureFramePool& sender,
    Direct3D11CaptureFrame& latest,
    bool& budget_exhausted) {
    budget_exhausted = false;
    const ULONGLONG started = GetTickCount64();
    size_t drained = 0;
    while (drained < kMaximumDrainFrames) {
        Direct3D11CaptureFrame frame = sender.TryGetNextFrame();
        if (!frame) break;
        close_frame_noexcept(latest);
        latest = std::move(frame);
        ++drained;
        if (GetTickCount64() - started >=
            kMaximumDrainMilliseconds) {
            budget_exhausted = true;
            break;
        }
    }
    if (drained == kMaximumDrainFrames) budget_exhausted = true;
    return latest != nullptr;
}

void WgcCaptureSession::on_frame_arrived(
    const Direct3D11CaptureFramePool& sender) {
    if (drain_active_.exchange(true, std::memory_order_acq_rel)) {
        drain_requested_.store(true, std::memory_order_release);
        return;
    }
    if (!writer_gate_.try_enter()) {
        drain_active_.store(false, std::memory_order_release);
        return;
    }

    bool budget_exhausted = false;
    bool post_device_lost = false;
    Direct3D11CaptureFrame latest{nullptr};
    try {
        bool can_drain = false;
        SizeInt32 expected_size{};
        {
            std::lock_guard<std::mutex> state_lock(state_mutex_);
            can_drain =
                running_ && !closed_ && graphics_ &&
                !graphics_->device_lost();
            expected_size = current_size_;
        }

        if (can_drain &&
            drain_latest_frame(sender, latest, budget_exhausted)) {
            const SizeInt32 content_size = latest.ContentSize();
            if (!valid_size(content_size)) {
                close_frame_noexcept(latest);
            } else if (
                content_size.Width != expected_size.Width ||
                content_size.Height != expected_size.Height) {
                close_frame_noexcept(latest);
                if (!recreate_frame_pool(content_size)) {
                    post_device_lost =
                        graphics_ && graphics_->device_lost();
                    drain_requested_.store(
                        true, std::memory_order_release);
                }
            } else if (frame_copy_enabled_.load(
                           std::memory_order_acquire)) {
                const uint32_t minimum_interval =
                    minimum_copy_interval_ms_.load(
                        std::memory_order_acquire);
                const ULONGLONG now = GetTickCount64();
                const ULONGLONG previous =
                    last_copy_ms_.load(std::memory_order_acquire);
                if (minimum_interval == 0 ||
                    now - previous >= minimum_interval) {
                    if (publish_frame(latest)) {
                        last_copy_ms_.store(
                            now, std::memory_order_release);
                    } else {
                        post_device_lost =
                            graphics_ && graphics_->device_lost();
                    }
                }
            }
        } else if (graphics_ && graphics_->device_lost()) {
            post_device_lost = true;
        }
    } catch (const winrt::hresult_error& error) {
        post_device_lost =
            graphics_->report_device_error(error.code()) ||
            graphics_->device_lost();
    } catch (...) {
    }
    close_frame_noexcept(latest);

    writer_gate_.leave();
    drain_active_.store(false, std::memory_order_release);
    const bool requested =
        drain_requested_.exchange(false, std::memory_order_acq_rel);
    if (budget_exhausted || requested) schedule_drain(sender);
    if (post_device_lost) notify_device_lost_once();
}

void WgcCaptureSession::schedule_drain(
    const Direct3D11CaptureFramePool& sender) {
    struct DrainWork {
        std::shared_ptr<WgcCaptureSession> session;
        Direct3D11CaptureFramePool sender{nullptr};
    };

    std::unique_ptr<DrainWork> work;
    try {
        work = std::make_unique<DrainWork>();
    } catch (const std::bad_alloc&) {
        return;
    }
    work->session = shared_from_this();
    work->sender = sender;

    auto* submitted_work = work.get();
    const BOOL submitted = TrySubmitThreadpoolCallback(
        [](PTP_CALLBACK_INSTANCE, void* context) {
            std::unique_ptr<DrainWork> owned(
                static_cast<DrainWork*>(context));
            bool apartment_initialized = false;
            try {
                winrt::init_apartment(
                    winrt::apartment_type::multi_threaded);
                apartment_initialized = true;
            } catch (...) {
            }
            try {
                owned->session->on_frame_arrived(owned->sender);
            } catch (...) {
            }
            if (apartment_initialized) {
                winrt::uninit_apartment();
            }
        },
        submitted_work,
        nullptr);
    if (submitted) work.release();
}

bool WgcCaptureSession::publish_frame(
    const Direct3D11CaptureFrame& frame) {
    if (!frame || !graphics_) return false;
    auto frame_texture =
        get_dxgi_texture_from_surface(frame.Surface());
    if (!frame_texture) {
        return false;
    }

    D3D11_TEXTURE2D_DESC desc{};
    frame_texture->GetDesc(&desc);
    const auto epoch = ensure_epoch(desc);
    if (!epoch) return false;

    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (!running_ || closed_ || active_epoch_ != epoch) {
            return false;
        }
    }

    bool published = false;
    bool device_lost = false;
    {
        std::unique_lock<std::mutex> epoch_lock(epoch->mutex);
        std::unique_lock<std::mutex> context_lock(
            graphics_->context_mutex(), std::defer_lock);
        if (epoch->state.latest_generation() == 0) {
            context_lock.lock();
        } else if (!context_lock.try_lock()) {
            return false;
        }

        auto* context = graphics_->immediate_context();
        if (!context) return false;
        for (size_t index = 0; index < epoch->slots.size(); ++index) {
            if (!epoch->state.slot_in_flight(index)) continue;
            BOOL complete = FALSE;
            const HRESULT query_hr = context->GetData(
                epoch->slots[index].read_complete_query.Get(),
                &complete,
                sizeof(complete),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (query_hr == S_OK && complete) {
                epoch->state.mark_gpu_complete(index);
            } else if (FAILED(query_hr)) {
                graphics_->report_device_error(query_hr);
                device_lost = true;
            }
        }
        if (device_lost) return false;

        const auto writer = epoch->state.try_begin_write();
        if (!writer) return false;
        context->CopyResource(
            epoch->slots[*writer].texture.Get(),
            frame_texture.Get());
        if (graphics_->device_lost()) {
            epoch->state.cancel_write(*writer);
            device_lost = true;
        } else {
            const uint64_t generation =
                next_frame_generation_.fetch_add(
                    1, std::memory_order_acq_rel) + 1;
            published = epoch->state.publish(
                *writer, generation);
        }
    }

    if (device_lost) {
        notify_device_lost_once();
        return false;
    }
    if (!published) return false;

    post_frame_notification_if_needed();
    return true;
}

std::shared_ptr<WgcMailboxEpoch>
WgcCaptureSession::create_epoch(
    const D3D11_TEXTURE2D_DESC& frame_desc) {
    if (!valid_frame_desc(frame_desc) ||
        !graphics_ ||
        !graphics_->valid()) {
        return {};
    }

    auto epoch =
        std::make_shared<WgcMailboxEpoch>(kMailboxSlotCount);
    epoch->texture_desc = frame_desc;
    epoch->capture_epoch =
        g_next_capture_epoch.fetch_add(
            1, std::memory_order_relaxed);
    epoch->graphics_generation = graphics_->generation();

    D3D11_TEXTURE2D_DESC texture_desc = frame_desc;
    texture_desc.Usage = D3D11_USAGE_DEFAULT;
    texture_desc.BindFlags =
        D3D11_BIND_SHADER_RESOURCE |
        D3D11_BIND_RENDER_TARGET;
    texture_desc.CPUAccessFlags = 0;
    texture_desc.MiscFlags = 0;

    D3D11_QUERY_DESC query_desc{};
    query_desc.Query = D3D11_QUERY_EVENT;
    query_desc.MiscFlags = 0;
    for (WgcMailboxSlot& slot : epoch->slots) {
        HRESULT hr = graphics_->d3d_device()->CreateTexture2D(
            &texture_desc,
            nullptr,
            slot.texture.GetAddressOf());
        if (SUCCEEDED(hr)) {
            hr = graphics_->d3d_device()->CreateQuery(
                &query_desc,
                slot.read_complete_query.GetAddressOf());
        }
        if (FAILED(hr) ||
            !slot.texture ||
            !slot.read_complete_query) {
            graphics_->report_device_error(hr);
            return {};
        }
    }
    return epoch;
}

std::shared_ptr<WgcMailboxEpoch>
WgcCaptureSession::ensure_epoch(
    const D3D11_TEXTURE2D_DESC& frame_desc) {
    if (!valid_frame_desc(frame_desc)) {
        return {};
    }
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        collect_retired_epoch_locked();
        if (active_epoch_ &&
            active_epoch_->graphics_generation ==
                graphics_->generation() &&
            same_texture_shape(
                active_epoch_->texture_desc, frame_desc)) {
            return active_epoch_;
        }
    }

    const auto candidate = create_epoch(frame_desc);
    if (!candidate || !install_epoch(candidate)) return {};
    return candidate;
}

bool WgcCaptureSession::install_epoch(
    const std::shared_ptr<WgcMailboxEpoch>& epoch) {
    if (!epoch) return false;
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (!running_ ||
        closed_ ||
        !graphics_ ||
        epoch->graphics_generation != graphics_->generation()) {
        return false;
    }
    collect_retired_epoch_locked();
    if (active_epoch_ &&
        active_epoch_->graphics_generation ==
            epoch->graphics_generation &&
        same_texture_shape(
            active_epoch_->texture_desc,
            epoch->texture_desc)) {
        return active_epoch_ == epoch;
    }
    if (retired_epoch_ && retired_epoch_.use_count() > 1) {
        return false;
    }
    retired_epoch_.reset();
    retire_active_epoch_locked();
    active_epoch_ = epoch;
    return true;
}

void WgcCaptureSession::retire_active_epoch_locked() {
    if (!active_epoch_) return;
    {
        std::lock_guard<std::mutex> epoch_lock(
            active_epoch_->mutex);
        active_epoch_->state.retire();
    }
    retired_epoch_ = std::move(active_epoch_);
}

void WgcCaptureSession::collect_retired_epoch_locked() {
    if (retired_epoch_ && retired_epoch_.use_count() == 1) {
        retired_epoch_.reset();
    }
}

bool WgcCaptureSession::recreate_frame_pool(
    const SizeInt32& size) {
    if (!valid_size(size) ||
        !graphics_ ||
        !graphics_->valid()) {
        return false;
    }
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (!running_ || closed_ || !frame_pool_) return false;
    collect_retired_epoch_locked();
    if (retired_epoch_ && retired_epoch_.use_count() > 1) {
        return false;
    }
    try {
        using winrt::Windows::Graphics::DirectX::
            DirectXPixelFormat;
        frame_pool_.Recreate(
            graphics_->winrt_device(),
            DirectXPixelFormat::B8G8R8A8UIntNormalized,
            static_cast<int32_t>(kMailboxSlotCount),
            size);
        retire_active_epoch_locked();
        current_size_ = size;
        return true;
    } catch (const winrt::hresult_error& error) {
        graphics_->report_device_error(error.code());
        return false;
    }
}

WgcFrameLease WgcCaptureSession::acquire_latest_frame(
    uint64_t after_generation,
    bool require_new_generation,
    bool* gpu_busy) {
    if (gpu_busy) *gpu_busy = false;
    std::shared_ptr<WgcMailboxEpoch> epoch;
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (!running_ || closed_ || !active_epoch_) return {};
        epoch = active_epoch_;
    }
    std::unique_lock<std::mutex> epoch_lock(epoch->mutex);
    const uint64_t requested_after =
        require_new_generation ? after_generation : 0;
    const auto slot =
        epoch->state.acquire_latest(requested_after);
    if (!slot) return {};
    if (epoch->state.slot_in_flight(*slot)) {
        std::unique_lock<std::mutex> context_lock(
            graphics_->context_mutex(), std::try_to_lock);
        if (!context_lock.owns_lock()) {
            epoch->state.release_read(*slot, false);
            if (gpu_busy) *gpu_busy = true;
            return {};
        }
        auto* context = graphics_ ? graphics_->immediate_context() : nullptr;
        if (!context) {
            epoch->state.release_read(*slot, false);
            return {};
        }
        BOOL complete = FALSE;
        const HRESULT query_hr = context->GetData(
            epoch->slots[*slot].read_complete_query.Get(),
            &complete,
            sizeof(complete),
            D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (query_hr != S_OK || !complete) {
            epoch->state.release_read(*slot, false);
            if (gpu_busy) *gpu_busy = true;
            if (FAILED(query_hr)) {
                graphics_->report_device_error(query_hr);
            }
            return {};
        }
        epoch->state.mark_gpu_complete(*slot);
    }
    const FrameIdentity identity{
        session_id_,
        epoch->capture_epoch,
        epoch->graphics_generation,
        epoch->state.latest_generation(),
        *slot,
    };
    return WgcFrameLease(
        epoch,
        *slot,
        identity,
        true);
}

WgcFrameLease WgcCaptureSession::acquire_frozen_frame() {
    std::shared_ptr<WgcMailboxEpoch> epoch;
    {
        std::unique_lock<std::mutex> state_lock(
            state_mutex_, std::try_to_lock);
        if (!state_lock.owns_lock()) return {};
        epoch = active_epoch_;
    }
    if (!epoch) return {};
    std::unique_lock<std::mutex> epoch_lock(
        epoch->mutex, std::try_to_lock);
    if (!epoch_lock.owns_lock()) return {};
    const auto slot = epoch->state.acquire_latest(0);
    if (!slot) return {};
    const FrameIdentity identity{
        session_id_,
        epoch->capture_epoch,
        epoch->graphics_generation,
        epoch->state.latest_generation(),
        *slot,
    };
    return WgcFrameLease(
        epoch,
        *slot,
        identity,
        false);
}

bool WgcCaptureSession::has_unconsumed_frame(
    uint64_t consumed_generation) const {
    std::shared_ptr<WgcMailboxEpoch> epoch;
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (!running_ || closed_ || !active_epoch_) return false;
        epoch = active_epoch_;
    }
    std::lock_guard<std::mutex> epoch_lock(epoch->mutex);
    return epoch->state.latest_generation() >
           consumed_generation;
}

SIZE WgcCaptureSession::latest_size() const {
    std::shared_ptr<WgcMailboxEpoch> epoch;
    SizeInt32 current{};
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        epoch = active_epoch_;
        current = current_size_;
    }
    if (epoch) {
        return {
            static_cast<LONG>(epoch->texture_desc.Width),
            static_cast<LONG>(epoch->texture_desc.Height),
        };
    }
    return {current.Width, current.Height};
}

void WgcCaptureSession::acknowledge_frame_notification() {
    frame_notification_.acknowledge();
}

void WgcCaptureSession::post_frame_notification_if_needed() {
    if (!frame_notify_hwnd_ ||
        !frame_notifications_enabled_.load(
            std::memory_order_acquire)) {
        return;
    }
    std::shared_ptr<WgcMailboxEpoch> epoch;
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (!running_ || closed_ || !active_epoch_) return;
        epoch = active_epoch_;
    }
    {
        std::lock_guard<std::mutex> epoch_lock(epoch->mutex);
        if (epoch->state.latest_generation() == 0) return;
    }
    if (!frame_notification_.request()) return;
    if (!PostMessageW(
            frame_notify_hwnd_,
            WM_STAGE_WGC_FRAME,
            static_cast<WPARAM>(session_id_),
            0)) {
        frame_notification_.acknowledge();
    }
}

void WgcCaptureSession::set_frame_notifications_enabled(
    bool enabled) {
    frame_notifications_enabled_.store(
        enabled, std::memory_order_release);
    if (!enabled) {
        frame_notification_.acknowledge();
    } else {
        post_frame_notification_if_needed();
    }
}

void WgcCaptureSession::set_frame_copy_enabled(
    bool enabled,
    uint32_t minimum_interval_ms) {
    minimum_copy_interval_ms_.store(
        minimum_interval_ms, std::memory_order_release);
    frame_copy_enabled_.store(enabled, std::memory_order_release);
    if (enabled) post_frame_notification_if_needed();
}

void WgcCaptureSession::on_item_closed() {
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        if (closed_) return;
        closed_ = true;
        running_ = false;
        frame_notification_.acknowledge();
    }
    if (controller_notify_hwnd_) {
        PostMessageW(
            controller_notify_hwnd_,
            WM_STAGE_WGC_CLOSED,
            reinterpret_cast<WPARAM>(source_hwnd_),
            static_cast<LPARAM>(capture_owner_id_));
    }
}

void WgcCaptureSession::notify_device_lost_once() {
    bool expected = false;
    if (!device_lost_notified_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
        return;
    }
    const HRESULT reason =
        graphics_ ? graphics_->device_removed_reason() : E_FAIL;
    if (controller_notify_hwnd_ &&
        !PostMessageW(
            controller_notify_hwnd_,
            WM_STAGE_DEVICE_LOST,
            static_cast<WPARAM>(
                graphics_ ? graphics_->generation() : 0),
            static_cast<LPARAM>(reason))) {
        device_lost_notified_.store(
            false, std::memory_order_release);
    }
}

}
