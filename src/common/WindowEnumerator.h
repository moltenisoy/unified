#pragma once
#include <windows.h>
#include <vector>
#include <string>

namespace stage {

struct WindowInfo {
    HWND        hwnd = nullptr;
    std::wstring title;
    std::wstring process;
    DWORD       pid = 0;
    RECT        rect{};
};

class WindowEnumerator {
public:


    [[nodiscard]] static std::vector<WindowInfo> enumerate(
        HWND exclude_foreground = nullptr,
        const std::vector<std::wstring>& ignored_exes = {});
};

}
