#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

namespace stage {

uint64_t process_working_set_bytes(DWORD pid);

std::wstring format_ram_megabytes(uint64_t bytes);

// Valor sin el prefijo "RAM " (lo usa la vista inmersiva).
std::wstring format_ram_value(uint64_t bytes);

}
