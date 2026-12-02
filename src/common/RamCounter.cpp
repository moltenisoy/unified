#include "common/RamCounter.h"
#include <psapi.h>
#include <cstdio>
#include <iterator>

namespace stage {

uint64_t process_working_set_bytes(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    uint64_t ws = 0;
    if (GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) {
        ws = pmc.WorkingSetSize;
    }
    CloseHandle(h);
    return ws;
}

std::wstring format_ram_value(uint64_t bytes) {
    wchar_t buf[48] = {};
    const double megabytes =
        static_cast<double>(bytes) / static_cast<double>(1ull << 20);
    int written = 0;
    if (megabytes < 10.0) {
        written = swprintf(buf, std::size(buf), L"%.1f MB", megabytes);
    } else {
        written = swprintf(buf, std::size(buf), L"%.0f MB", megabytes);
    }
    if (written < 0 || static_cast<size_t>(written) >= std::size(buf)) {
        return L"? MB";
    }
    return buf;
}

std::wstring format_ram_megabytes(uint64_t bytes) {
    return L"RAM " + format_ram_value(bytes);
}

}
