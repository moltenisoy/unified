#include "WindowBatch.h"

#include <algorithm>

namespace stage {

WindowBatchApi win32_window_batch_api() {
    WindowBatchApi api{};
    api.begin = [](int count) {
        return BeginDeferWindowPos(count);
    };
    api.defer = [](HDWP batch, const WindowMove& move) {
        const int width = move.rect.right - move.rect.left;
        const int height = move.rect.bottom - move.rect.top;
        return DeferWindowPos(
            batch,
            move.hwnd,
            move.insert_after,
            move.rect.left,
            move.rect.top,
            width,
            height,
            move.flags);
    };
    api.end = [](HDWP batch) {
        return EndDeferWindowPos(batch) != FALSE;
    };
    api.single = [](const WindowMove& move) {
        return SetWindowPos(
            move.hwnd,
            move.insert_after,
            move.rect.left,
            move.rect.top,
            move.rect.right - move.rect.left,
            move.rect.bottom - move.rect.top,
            move.flags) != FALSE;
    };
    return api;
}

WindowBatchResult execute_window_batch(
    const std::vector<WindowMove>& moves,
    const WindowBatchApi& api) {
    WindowBatchResult result{};
    if (moves.empty()) return result;
    if (!api.begin || !api.defer || !api.end || !api.single) {
        result.success = false;
        return result;
    }

    HDWP batch = api.begin(static_cast<int>(moves.size()));
    if (batch) {
        bool defer_ok = true;
        for (const WindowMove& move : moves) {
            batch = api.defer(batch, move);
            if (!batch) {
                defer_ok = false;
                break;
            }
        }
        if (defer_ok && api.end(batch)) {
            result.applied = moves.size();
            return result;
        }
    }

    result.used_fallback = true;
    result.success = true;
    for (const WindowMove& move : moves) {
        if (api.single(move)) {
            ++result.applied;
        } else {
            result.success = false;
        }
    }
    return result;
}

bool stage_window_z_order(
    const std::vector<HWND>& desired_far_to_near,
    const std::vector<HWND>& previous_far_to_near,
    std::vector<WindowMove>& moves) {
    if (desired_far_to_near == previous_far_to_near) return false;

    HWND insert_after = HWND_TOPMOST;
    for (auto it = desired_far_to_near.rbegin();
         it != desired_far_to_near.rend();
         ++it) {
        const HWND hwnd = *it;
        if (!hwnd) continue;
        auto move = std::find_if(
            moves.begin(), moves.end(),
            [hwnd](const WindowMove& candidate) {
                return candidate.hwnd == hwnd;
            });
        if (move == moves.end()) {
            moves.push_back({
                hwnd,
                insert_after,
                {},
                SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE,
            });
        } else {
            move->insert_after = insert_after;
            move->flags &= ~SWP_NOZORDER;
        }
        insert_after = hwnd;
    }
    return true;
}

}
