#pragma once
#include <windows.h>
#include <functional>

namespace stage {

class GlobalHotkeys {
public:
    GlobalHotkeys() = default;
    ~GlobalHotkeys();
    GlobalHotkeys(const GlobalHotkeys&) = delete;
    GlobalHotkeys& operator=(const GlobalHotkeys&) = delete;
    GlobalHotkeys(GlobalHotkeys&&) = delete;
    GlobalHotkeys& operator=(GlobalHotkeys&&) = delete;


    [[nodiscard]] bool register_all(HWND msgwnd);
    void unregister_all();
    void on_hotkey(int id);

    std::function<void()> on_toggle_auto;
    std::function<void()> on_open_settings;

private:
    HWND hwnd_ = nullptr;
    enum { ID_TOGGLE_AUTO = 9001, ID_OPEN_SETTINGS = 9003 };
};

}
