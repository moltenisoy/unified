#include "common/WindowEnumerator.h"
#include "common/Ipc.h"
#include "common/Win32Util.h"
#include <windows.h>
#include <dwmapi.h>
#include <cwchar>
#include <limits>
#include <new>
#include <utility>

namespace stage {

namespace {

struct EnumCtx {
    std::vector<WindowInfo>* out;
    HWND exclude_fg;
    HWND shell;
    DWORD current_process_id;
    const std::vector<std::wstring>* ignored;
    DWORD callback_error;
};

std::wstring read_window_title(HWND hwnd) {
    const int title_length = GetWindowTextLengthW(hwnd);
    if (title_length <= 0 ||
        title_length == (std::numeric_limits<int>::max)()) {
        return {};
    }

    std::wstring title(static_cast<size_t>(title_length) + 1, L'\0');
    const int copied = GetWindowTextW(
        hwnd, title.data(), static_cast<int>(title.size()));
    if (copied <= 0) return {};
    title.resize(static_cast<size_t>(copied));
    return title;
}

BOOL enumerate_window(HWND hwnd, EnumCtx* ctx) {
    if (!hwnd ||
        hwnd == ctx->exclude_fg ||
        !IsWindow(hwnd) ||
        hwnd == ctx->shell ||
        !IsWindowVisible(hwnd)) {
        return TRUE;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(
            hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }

    wchar_t window_class[64] = {};
    if (GetClassNameW(
            hwnd, window_class,
            static_cast<int>(sizeof(window_class) /
                             sizeof(window_class[0])))) {
        if (std::wcscmp(window_class, L"StageThumbnailWnd") == 0 ||
            std::wcscmp(window_class, L"StageMsgWnd") == 0 ||
            std::wcscmp(window_class, kStageHiddenWnd) == 0) {
            return TRUE;
        }
    }

    std::wstring title = read_window_title(hwnd);
    const LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((ex_style & WS_EX_TOOLWINDOW) &&
        title.empty() &&
        !(style & (WS_CAPTION | WS_SYSMENU))) {
        return TRUE;
    }

    RECT rect{};
    if (!GetWindowRect(hwnd, &rect) ||
        rect.right <= rect.left ||
        rect.bottom <= rect.top) {
        return TRUE;
    }

    DWORD process_id = 0;
    std::wstring process;
    if (!query_window_process_identity(hwnd, process_id, process) ||
        process_id == ctx->current_process_id ||
        is_stage_process_name(process) ||
        is_system_infrastructure_process_name(process)) {
        return TRUE;
    }
    for (const auto& ignored : *ctx->ignored) {
        if (_wcsicmp(ignored.c_str(), process.c_str()) == 0) return TRUE;
    }

    DWORD verified_process_id = 0;
    if (!GetWindowThreadProcessId(hwnd, &verified_process_id) ||
        verified_process_id != process_id) {
        return TRUE;
    }

    WindowInfo info;
    info.hwnd = hwnd;
    info.process = std::move(process);
    info.pid = process_id;
    info.rect = rect;
    info.title = std::move(title);

    ctx->out->push_back(std::move(info));
    return TRUE;
}

BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<EnumCtx*>(lp);
    if (!ctx) return FALSE;
    try {
        return enumerate_window(hwnd, ctx);
    } catch (const std::bad_alloc&) {
        ctx->callback_error = ERROR_NOT_ENOUGH_MEMORY;
    } catch (...) {
        ctx->callback_error = ERROR_UNHANDLED_EXCEPTION;
    }
    return FALSE;
}

}

std::vector<WindowInfo> WindowEnumerator::enumerate(
    HWND exclude_fg, const std::vector<std::wstring>& ignored_exes) {
    std::vector<WindowInfo> out;
    EnumCtx ctx{
        &out,
        exclude_fg,
        GetShellWindow(),
        GetCurrentProcessId(),
        &ignored_exes,
        ERROR_SUCCESS
    };
    SetLastError(ERROR_SUCCESS);
    if (!EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx))) {
        return {};
    }
    return out;
}

}
