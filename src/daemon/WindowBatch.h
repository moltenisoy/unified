#pragma once

#include <windows.h>

#include <cstddef>
#include <functional>
#include <vector>

namespace stage {

struct WindowMove {
    HWND hwnd = nullptr;
    HWND insert_after = nullptr;
    RECT rect{};
    UINT flags = SWP_NOACTIVATE | SWP_NOZORDER;
};

struct WindowBatchApi {
    std::function<HDWP(int)> begin;
    std::function<HDWP(HDWP, const WindowMove&)> defer;
    std::function<bool(HDWP)> end;
    std::function<bool(const WindowMove&)> single;
};

struct WindowBatchResult {
    bool success = true;
    bool used_fallback = false;
    size_t applied = 0;
};

WindowBatchApi win32_window_batch_api();
WindowBatchResult execute_window_batch(
    const std::vector<WindowMove>& moves,
    const WindowBatchApi& api);
bool stage_window_z_order(
    const std::vector<HWND>& desired_far_to_near,
    const std::vector<HWND>& previous_far_to_near,
    std::vector<WindowMove>& moves);

}
