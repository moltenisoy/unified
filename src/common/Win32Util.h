#pragma once
#include <cstdint>
#include <string>
#include <windows.h>

namespace stage {

std::wstring current_exe_dir();


bool query_window_process_identity(HWND hwnd,
                                   DWORD& process_id,
                                   std::wstring& process_name);


bool is_stage_process_name(const std::wstring& process_name);


bool is_system_infrastructure_process_name(
    const std::wstring& process_name);


bool is_forbidden_thumbnail_source(HWND hwnd);

bool set_run_on_startup(bool enable);
bool is_run_on_startup();

inline unsigned char argb_a(uint32_t c) { return (unsigned char)((c >> 24) & 0xFF); }
inline unsigned char argb_r(uint32_t c) { return (unsigned char)((c >> 16) & 0xFF); }
inline unsigned char argb_g(uint32_t c) { return (unsigned char)((c >> 8) & 0xFF); }
inline unsigned char argb_b(uint32_t c) { return (unsigned char)(c & 0xFF); }

std::wstring config_exe_path();


void cancel_timer_queue_timer_safe(HANDLE& timer);

}
