// ============================================================================
// RecientesModule.cpp - implementation host of the "recientes" module.
//
// Full-fidelity Win32 C++ port of the original Python module:
//   - recientes_config.py : RECIENTES.txt load/save
//   - recientes_logic.py  : category classification + recursive scan + filters
//   - recientes_gui.py    : lifecycle (timers, toggle, run_in_background)
//   - mouse_listener.py   : middle-button hold-to-toggle (event driven)
//
// Deviations from the Python original (all of them ordered by the task):
//   1. Config lives next to the EXE (GetModuleFileNameW) instead of next to
//      the script (recientes_config.py:18-19 uses __file__).
//   2. (removed) The default RECIENTES.txt now matches Python defaults
//      (run_in_background=false / hold_duration=1.0) and has no header.//   3. Unknown keys / comment lines are preserved on save (the task orders
//      "keep unknown lines"; Python save_config would drop them).
//   4. hold_duration is re-read at every middle-button press so that
//      reload_config() applies it live (Python captures it once in
//      RecentFilesApp.run() at gui.py:441-444).
//   5. A malformed numeric value keeps the previous value instead of raising
//      ValueError and aborting startup like Python would.
//   6. Scans run on a worker thread and results are marshalled with
//      PostMessage (Python scans synchronously on the UI thread).
//   7. The directory traversal does not descend into reparse points
//      (directory symlinks / junctions) to avoid cycles; Python's rglob
//      follows directory symlinks on some versions.
// ============================================================================
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RecientesModule.h"
#include "RecientesPrivate.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <limits>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "gestures/GestureEngine.h"   // venta::set_middle_button_listener (contract verified)

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

using namespace recientes_impl;

namespace recientes_impl {

RecientesState g_r;

// Shared critical-section lifetime (module may be started/stopped repeatedly).
namespace {
struct CfgLockLifetime {
    CfgLockLifetime() { InitializeCriticalSection(&g_r.cfgLock); g_r.cfgLockInit = true; }
    ~CfgLockLifetime() { if (g_r.cfgLockInit) { DeleteCriticalSection(&g_r.cfgLock); g_r.cfgLockInit = false; } }
} g_cfgLockLifetime;
}

// ===========================================================================
// Small string helpers
// ===========================================================================
static std::wstring to_lower_ascii(const std::wstring& s) {
    std::wstring r = s;
    for (auto& c : r) c = (wchar_t)towlower(c);
    return r;
}

// pathlib.PurePath().suffix semantics for a bare filename (logic.py:108 uses
// Path(filepath).suffix). Rules: no dot -> ''; leading-dot-only names
// ('.bashrc') -> ''; trailing dot ('a.') -> ''; '..' -> ''; else from last dot.
static std::wstring py_suffix(const std::wstring& name) {
    if (name == L"." || name == L"..") return L"";
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"";
    if (dot == 0) return L"";                       // ".bashrc" has no suffix
    if (dot + 1 == name.size()) return L"";         // "a." has no suffix
    return name.substr(dot);
}

std::wstring py_name_of(const std::wstring& path) {  // Path.name (gui.py:311)
    size_t p = path.find_last_of(L'\\');
    return (p == std::wstring::npos) ? path : path.substr(p + 1);
}

std::wstring py_parent_of(const std::wstring& path) { // Path.parent (gui.py:312)
    size_t p = path.find_last_of(L'\\');
    if (p == std::wstring::npos) return L"";
    if (p == 0) return L"\\";                    // "\file" -> "\"
    if (p == 2 && path.size() > 2 && path[1] == L':') return path.substr(0, 3); // "C:\file" -> "C:\"
    return path.substr(0, p);
}

static bool file_exists(const std::wstring& path) {          // Path.is_file (logic.py:230)
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool dir_exists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// ===========================================================================
// Config (recientes_config.py) - full parser compatibility
// ===========================================================================

// Python str.strip() (ASCII whitespace is what matters for our config).
static void py_trim(std::string& s) {
    auto isws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; };
    size_t a = 0, b = s.size();
    while (a < b && isws((unsigned char)s[a])) a++;
    while (b > a && isws((unsigned char)s[b - 1])) b--;
    s = s.substr(a, b - a);
}

// Python int(raw) for the subset of the grammar a text config can carry:
// optional whitespace, optional sign, decimal digits with '_' separators
// between digits, trailing whitespace. Rejects anything else (like int()).
static bool py_parse_int(const std::string& raw, long long& out) {
    std::string s = raw;
    py_trim(s);
    if (s.empty()) return false;
    size_t i = 0;
    bool neg = false;
    if (s[i] == '+' || s[i] == '-') { neg = (s[i] == '-'); i++; }
    if (i >= s.size()) return false;
    long long v = 0;
    bool lastDigit = false, anyDigit = false;
    for (; i < s.size(); ++i) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            v = v * 10 + (c - '0');
            lastDigit = true; anyDigit = true;
        } else if (c == '_') {
            if (!lastDigit) return false;   // int("_1") / int("1__0") raise
            lastDigit = false;
        } else if (c == ' ' || c == '\t') {
            break;                          // trailing whitespace handled below
        } else {
            return false;                   // int("30abc") raises
        }
    }
    if (!anyDigit) return false;
    while (i < s.size()) { if (s[i] != ' ' && s[i] != '\t') return false; i++; }
    out = neg ? -v : v;
    return true;
}

// Python float(raw): decimal / exponent forms (with '_' between digits) plus
// inf/infinity/nan. Implemented as strict validation + strtod.
static bool py_parse_float(const std::string& raw, double& out) {
    std::string s = raw;
    py_trim(s);
    if (s.empty()) return false;
    // keyword forms
    {
        std::string low = s;
        for (auto& c : low) c = (char)tolower((unsigned char)c);
        if (low == "inf" || low == "+inf" || low == "-inf" ||
            low == "infinity" || low == "+infinity" || low == "-infinity") {
            out = (low[0] == '-') ? -HUGE_VAL : HUGE_VAL;
            return true;
        }
        if (low == "nan" || low == "+nan" || low == "-nan") { out = std::numeric_limits<double>::quiet_NaN(); return true; }
    }
    // validate the numeric grammar
    size_t i = 0;
    auto isD = [&](char c) { return c >= '0' && c <= '9'; };
    auto skipUs = [&](size_t& j) { while (j < s.size() && s[j] == '_') { if (j == 0 || !isD(s[j - 1])) return false; j++; } return true; };
    if (s[i] == '+' || s[i] == '-') i++;
    bool intPart = false, fracPart = false;
    while (i < s.size() && (isD(s[i]) || s[i] == '_')) { if (s[i] != '_' && !intPart) intPart = true; i++; }
    // reject misplaced underscores ("1__0" -> the loop above consumed them; re-validate)
    for (size_t j = 0; j < s.size(); ++j) {
        if (s[j] == '_') {
            bool prevD = j > 0 && isD(s[j - 1]);
            bool nextD = j + 1 < s.size() && isD(s[j + 1]);
            if (!prevD || !nextD) return false;
        }
    }
    if (i < s.size() && s[i] == '.') {
        i++;
        while (i < s.size() && (isD(s[i]) || s[i] == '_')) { if (s[i] != '_') fracPart = true; i++; }
    }
    if (!intPart && !fracPart) return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
        bool expD = false;
        while (i < s.size() && (isD(s[i]) || s[i] == '_')) { if (s[i] != '_') expD = true; i++; }
        if (!expD) return false;
    }
    if (i != s.size()) return false;   // trailing garbage -> ValueError in Python
    std::string clean;
    clean.reserve(s.size());
    for (char c : s) if (c != '_') clean += c;
    char* end = nullptr;
    double v = strtod(clean.c_str(), &end);
    if (end != clean.c_str() + clean.size()) return false;
    out = v;
    return true;
}

// Python `low in ("true", "1", "si", "sí", "yes")` (recientes_config.py:32,44).
// UTF-8 "sí" is "s\xC3\xAD"; ASCII-lower leaves the high byte untouched, so
// both byte forms of the accented Í are accepted (Python's str.lower maps
// 'Í'->'í' too).
static bool py_parse_bool(const std::string& raw) {
    std::string s = raw;
    py_trim(s);
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s == "true" || s == "1" || s == "si" ||
           s == "s\xC3\xAD" || s == "s\xC3\x8D" || s == "yes";
}

// Per-key parsing + clamps (recientes_config.py:22-54).
static void parse_config_key(const std::string& key, const std::string& val, RecientesConfig& cfg) {
    if (key == "max_files_display") {                        // lines 23-29
        long long v;
        if (py_parse_int(val, v)) {
            if (v < 1) v = 1;
            if (v > 500) v = 500;
            cfg.max_files_display = (int)v;
        }
    } else if (key == "run_in_background") {                 // lines 30-34
        cfg.run_in_background = py_parse_bool(val);
    } else if (key == "refresh_interval_seconds") {          // lines 35-41
        long long v;
        if (py_parse_int(val, v)) {
            if (v < 10) v = 10;
            if (v > 86400) v = 86400;
            cfg.refresh_interval_seconds = (int)v;
        }
    } else if (key == "show_location") {                     // lines 42-46
        cfg.show_location = py_parse_bool(val);
    } else if (key == "hold_duration") {                     // lines 47-53
        double v;
        if (py_parse_float(val, v)) {
            if (v < 0.25) v = 0.25;
            if (v > 2.0) v = 2.0;
            cfg.hold_duration = v;
        }
    }
    // Tanda D: atajo de DOS teclas para mostrar la ventana. Sin atajo por
    // defecto (0/0 o claves ausentes); la validación fina (vk != VK_ESCAPE,
    // bits soportados) la hace rec_apply_hotkey() al registrar.
    else if (key == "hotkey_modifiers") {
        long long v;
        if (py_parse_int(val, v)) {
            v &= (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN);
            cfg.hotkey_modifiers = (int)v;
        }
    } else if (key == "hotkey_virtual_key") {
        long long v;
        if (py_parse_int(val, v)) {
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            cfg.hotkey_virtual_key = (int)v;
        }
    }
}

// Is this raw line a line that carries one of the known keys? (used to update
// known keys in place while preserving every other line verbatim). Tanda D
// añade las dos claves del atajo de DOS teclas como claves conocidas con
// default 0/0 (sin atajo): así el guardado las PRESERVA en su línea y en su
// posición en vez de regenerarlas al final.
static const char* const kValidKeys[7] = {
    "max_files_display", "run_in_background", "refresh_interval_seconds",
    "show_location", "hold_duration", "hotkey_modifiers", "hotkey_virtual_key"
};
static int known_key_index(const std::string& line) {
    size_t e = line.find('=');
    if (e == std::string::npos) return -1;
    std::string key = line.substr(0, e);
    py_trim(key);
    for (int i = 0; i < 7; ++i) if (key == kValidKeys[i]) return i;
    return -1;
}

std::wstring rec_config_path() {
    // Python keeps the file next to the script (recientes_config.py:18-19);
    // the unified module keeps it next to the EXE (task order).
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring dir(buf);
    size_t p = dir.find_last_of(L'\\');
    if (p != std::wstring::npos) dir.resize(p);
    if (dir.empty()) dir = L".";
    return dir + L"\\RECIENTES.txt";
}

// Python save_config (recientes_config.py:80-89): writes the known keys in
// fixed order, booleans as true/false, '\n' line endings, trailing newline,
// UTF-8, no BOM. Extended (task order) to preserve unknown/comment lines in
// place, and (Tanda D) to cover the two hotkey keys (0 = sin atajo).
static bool write_config_file(const std::wstring& path, const std::vector<std::string>& linesUtf8) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string blob;
    for (size_t i = 0; i < linesUtf8.size(); ++i) {
        blob += linesUtf8[i];
        blob += '\n';
    }
    DWORD written = 0;
    BOOL ok = TRUE;
    if (!blob.empty()) ok = WriteFile(h, blob.data(), (DWORD)blob.size(), &written, nullptr);
    CloseHandle(h);
    return ok != FALSE;
}

// Python float repr for config output ("0.5", "1.0", ...).
static std::string py_float_repr(double v) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.10g", v);
    std::string s = buf;
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
        s.find("inf") == std::string::npos && s.find("nan") == std::string::npos) {
        s += ".0";
    }
    return s;
}

static bool save_config_locked(const std::wstring& path,
                               const RecientesConfig& cfg,
                               const std::vector<std::wstring>& rawLines,
                               bool prependHeader) {
    std::string vals[7];
    vals[0] = std::to_string(cfg.max_files_display);
    vals[1] = cfg.run_in_background ? "true" : "false";
    vals[2] = std::to_string(cfg.refresh_interval_seconds);
    vals[3] = cfg.show_location ? "true" : "false";
    vals[4] = py_float_repr(cfg.hold_duration);
    vals[5] = std::to_string(cfg.hotkey_modifiers);
    vals[6] = std::to_string(cfg.hotkey_virtual_key);

    std::vector<std::string> out;
    bool seen[7] = {};
    if (prependHeader) {
        // '#' header comment for the auto-created default file (task item 5).
        out.push_back("# RECIENTES.txt - Archivos Recientes configuration");
        out.push_back("# max_files_display: max number of files shown (1-500)");
        out.push_back("# run_in_background: true = hide instead of exiting; the auto-refresh timer keeps running");
        out.push_back("# refresh_interval_seconds: auto-refresh interval in seconds (10-86400)");
        out.push_back("# show_location: true = show the file path below the name");
        out.push_back("# hold_duration: middle-button hold seconds needed to toggle the window (0.25-2.0)");
        out.push_back("# hotkey_modifiers / hotkey_virtual_key: two-key hotkey to show the window (0 = no hotkey)");
    }
    for (const std::wstring& rawW : rawLines) {
        std::string raw = wide_to_utf8(rawW);
        int idx = known_key_index(raw);
        if (idx >= 0) {
            size_t e = raw.find('=');
            std::string key = raw.substr(0, e);
            py_trim(key);
            out.push_back(key + "=" + vals[idx]);
            seen[idx] = true;
        } else {
            out.push_back(raw);   // unknown keys / comments / blanks kept verbatim
        }
    }
    for (int i = 0; i < 7; ++i) {
        if (!seen[i]) out.push_back(std::string(kValidKeys[i]) + "=" + vals[i]);
    }
    return write_config_file(path, out);
}

// Python load_config (recientes_config.py:57-77).
static bool load_config_locked() {
    RecientesConfig cfg;   // starts from DEFAULT_CONFIG (lines 7-13)
    std::wstring path = rec_config_path();

    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        // Missing file -> save defaults (lines 60-62). Python defaults:
        // run_in_background=false, hold_duration=1.0, no header comment.
        RecientesConfig shipped;
        shipped.run_in_background = false;
        shipped.hold_duration = 1.0;
        save_config_locked(path, shipped, {}, /*prependHeader=*/false);
        cfg = shipped;
        {
            EnterCriticalSection(&g_r.cfgLock);
            g_r.cfg = cfg;
            g_r.rawConfigLines.clear();
            LeaveCriticalSection(&g_r.cfgLock);
        }
        return true;
    }

    std::string blob;
    {
        char buf[4096];
        DWORD rd = 0;
        while (ReadFile(h, buf, sizeof(buf), &rd, nullptr) && rd) blob.append(buf, (size_t)rd);
        CloseHandle(h);
    }

    // Split into lines (accept '\n' and '\r\n').
    std::vector<std::wstring> rawLines;
    {
        size_t start = 0;
        while (start < blob.size()) {
            size_t nl = blob.find('\n', start);
            std::string line = (nl == std::string::npos) ? blob.substr(start) : blob.substr(start, nl - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            rawLines.push_back(utf8_to_wide(line));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
    }

    for (const std::wstring& rawW : rawLines) {
        std::string line = wide_to_utf8(rawW);
        std::string stripped = line;
        py_trim(stripped);
        if (stripped.empty()) continue;            // line 66-67
        if (stripped[0] == '#') continue;          // line 68-69
        size_t eq = stripped.find('=');
        if (eq == std::string::npos) continue;     // line 70-71 (any line without '=')
        std::string key = stripped.substr(0, eq);  // line 72 (partition = first '=')
        std::string val = stripped.substr(eq + 1);
        py_trim(key);                              // line 73
        py_trim(val);                              // line 74
        parse_config_key(key, val, cfg);           // line 75-76 (only VALID_KEYS reach _parse_value)
    }

    EnterCriticalSection(&g_r.cfgLock);
    g_r.cfg = cfg;
    g_r.rawConfigLines = rawLines;
    LeaveCriticalSection(&g_r.cfgLock);
    return true;
}

// ===========================================================================
// Category classification (recientes_logic.py)
// ===========================================================================

// FULL extension lists (logic.py:34-71), copied verbatim in dict insertion
// order so that duplicated extensions resolve like the Python cache build
// (logic.py:98-103): a later category overwrites earlier ones ('.sh' and
// '.ps1' exist in both "Ejecutables" and "Código" -> end up in "Código").
struct CategoryTable {
    std::unordered_map<std::wstring, int> extToCategory;
    void add(int cat, std::initializer_list<const wchar_t*> exts) {
        for (auto e : exts) extToCategory[to_lower_ascii(e)] = cat;   // later wins, like the Python dict build
    }
};
static CategoryTable g_categories;

static void build_extension_cache() {           // logic.py:98-103
    if (!g_categories.extToCategory.empty()) return;
    g_categories.add(CAT_EJECUTABLES, { L".exe", L".msi", L".bat", L".cmd", L".com", L".scr", L".ps1", L".vbs",
                                        L".wsf", L".app", L".sh", L".bin", L".run", L".apk", L".deb", L".rpm",
                                        L".dmg", L".appimage" });                                   // logic.py:35-38
    g_categories.add(CAT_IMAGENES, { L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".tiff", L".tif", L".svg",
                                     L".webp", L".ico", L".raw", L".cr2", L".nef", L".heic", L".heif", L".avif",
                                     L".psd", L".ai", L".eps" });                                   // logic.py:40-43
    g_categories.add(CAT_COMPRIMIDOS, { L".zip", L".rar", L".7z", L".tar", L".gz", L".bz2", L".xz", L".zst",
                                        L".cab", L".iso", L".tgz", L".lz", L".lzma", L".lz4" });    // logic.py:45-47
    g_categories.add(CAT_AUDIO, { L".mp3", L".wav", L".flac", L".aac", L".ogg", L".wma", L".m4a", L".opus",
                                  L".aiff", L".ape", L".alac", L".mid", L".midi" });                // logic.py:49-51
    g_categories.add(CAT_VIDEO, { L".mp4", L".avi", L".mkv", L".mov", L".wmv", L".flv", L".webm", L".m4v",
                                  L".mpeg", L".mpg", L".3gp", L".ogv", L".ts", L".vob" });          // logic.py:53-55
    g_categories.add(CAT_CODIGO, { L".py", L".js", L".ts", L".jsx", L".tsx", L".java", L".c", L".cpp", L".h",
                                   L".hpp", L".cs", L".go", L".rs", L".rb", L".php", L".swift", L".kt",
                                   L".scala", L".lua", L".pl", L".r", L".m", L".sql", L".html", L".css",
                                   L".scss", L".less", L".vue", L".svelte", L".dart", L".zig", L".nim",
                                   L".hs", L".erl", L".ex", L".exs", L".clj", L".v", L".asm", L".s",
                                   L".sh", L".bash", L".zsh", L".fish", L".ps1", L".yaml", L".yml",
                                   L".toml", L".cmake", L".makefile", L".dockerfile" });            // logic.py:57-64
    g_categories.add(CAT_DOCUMENTOS, { L".pdf", L".doc", L".docx", L".xls", L".xlsx", L".ppt", L".pptx",
                                       L".odt", L".ods", L".odp", L".rtf", L".txt", L".csv", L".md",
                                       L".tex", L".epub", L".mobi", L".pages", L".numbers", L".key" }); // logic.py:66-69
}

int rec_category_for_path(const std::wstring& path) {   // logic.py:106-109
    build_extension_cache();
    std::wstring ext = to_lower_ascii(py_suffix(py_name_of(path)));
    auto it = g_categories.extToCategory.find(ext);
    return (it == g_categories.extToCategory.end()) ? CAT_VARIOS : it->second;
}

// ===========================================================================
// Forbidden lists (recientes_logic.py:17-32) - copied in FULL
// ===========================================================================
static const wchar_t* const kForbiddenExtensions[] = {
    L".lnk", L".tmp", L".temp", L".log", L".ini", L".json", L".xml", L".part",
    L".parc", L".dll", L".sys", L".cache", L".db", L".lock", L".plist", L".cfg",
    L".bak", L".crdownload", L".download", L".swp", L".swo",
};
static const wchar_t* const kForbiddenFilenames[] = {
    L"thumbs.db", L".ds_store", L"desktop.ini", L".recently-used.xbel",
};
static const wchar_t* const kForbiddenPathComponents[] = {
    L"appdata", L"local settings", L"temp", L"tmp", L"cache", L"__pycache__",
    L".config", L".local", L"windows", L"system32", L"program files",
    L"program files (x86)", L"library", L"$recycle.bin", L"node_modules",
    L".git", L".svn", L"application support", L"config", L"settings", L"dxcache",
    L"metadata", L"index", L"journal", L".cache", L".gradle", L".m2", L".npm",
    L".vscode", L"thumbs", L"~",
};

static const int kForbiddenExtCount = (int)(sizeof(kForbiddenExtensions) / sizeof(kForbiddenExtensions[0]));
static const int kForbiddenNameCount = (int)(sizeof(kForbiddenFilenames) / sizeof(kForbiddenFilenames[0]));
static const int kForbiddenCompCount = (int)(sizeof(kForbiddenPathComponents) / sizeof(kForbiddenPathComponents[0]));

// ===========================================================================
// User directories (recientes_logic.py:112-119 + task item 6)
// ===========================================================================
static void add_user_dir(std::vector<std::wstring>& out, std::unordered_set<std::wstring>& seenLower,
                         const std::wstring& path) {
    if (!dir_exists(path)) return;                       // line 118: only existing dirs
    std::wstring low = to_lower_ascii(path);
    // strip a trailing backslash so dedupe is stable ("C:\Docs" == "C:\Docs\")
    while (low.size() > 3 && low.back() == L'\\') low.pop_back();
    if (seenLower.insert(low).second) out.push_back(path);
}

static void build_user_dirs() {
    std::vector<std::wstring> dirs;
    std::unordered_set<std::wstring> seen;

    // Real per-user folders via SHGetKnownFolderPath (task item 6).
    const KNOWNFOLDERID ids[] = {
        FOLDERID_Documents, FOLDERID_Downloads, FOLDERID_Desktop,
        FOLDERID_Pictures, FOLDERID_Videos, FOLDERID_Music,
    };
    for (const auto& id : ids) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
            add_user_dir(dirs, seen, p);
            CoTaskMemFree(p);
        }
    }

    // Spanish-named folders under USERPROFILE (logic.py:115-116).
    wchar_t home[MAX_PATH] = {};
    GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
    const wchar_t* spanish[] = {
        L"Documentos", L"Descargas", L"Escritorio",
        L"Im\x00E1genes", L"V\x00EDdeos", L"M\x00FAsica",
    };
    for (const wchar_t* n : spanish) {
        add_user_dir(dirs, seen, std::wstring(home) + L"\\" + n);
    }

    // English-named folders under USERPROFILE (task item 10).
    const wchar_t* english[] = {
        L"Documents", L"Downloads", L"Desktop",
        L"Pictures", L"Videos", L"Music",
    };
    for (const wchar_t* n : english) {
        add_user_dir(dirs, seen, std::wstring(home) + L"\\" + n);
    }

    g_r.userDirs = std::move(dirs);   // a std::set in Python (line 112) - deduped, existing dirs only
}

// is_in_user_folder (logic.py:122-130). NOTE: on the Windows code path it is
// never invoked because both callers pass apply_location_filter=False
// (logic.py:261 and 270); implemented for completeness.
static bool is_in_user_folder(const std::wstring& path) {
    const auto& dirs = g_r.userDirs;
    if (dirs.empty()) return true;                       // line 123-124
    std::wstring lowPath = to_lower_ascii(path);
    for (const auto& d : dirs) {
        std::wstring lowDir = to_lower_ascii(d);
        while (lowDir.size() > 3 && lowDir.back() == L'\\') lowDir.pop_back();
        if (lowPath == lowDir) continue;
        if (lowPath.size() > lowDir.size() + 1 &&
            lowPath.compare(0, lowDir.size(), lowDir) == 0 &&
            (lowPath[lowDir.size()] == L'\\')) {
            return true;                                 // user_dir in path.parents (127-129)
        }
    }
    return false;
}

// ===========================================================================
// Scan (recientes_logic.py:194-221) - Windows uses ONLY the mtime+atime
// directory scan; the macOS/Linux branches (137-191) are irrelevant here.
// ===========================================================================
#define REC_MAX_SCAN_FILES 500   // logic.py:15

struct ScanAccum {
    std::vector<std::pair<long long, std::wstring>> found;
    int total = 0;
    bool wantAtime = false;
};

static long long filetime_to_ll(const FILETIME& ft) {
    return ((long long)ft.dwHighDateTime << 32) | (long long)ft.dwLowDateTime;
}

// scan accept filter, logic.py:209:
//   item.is_file() and not item.name.startswith('.')
//   and item.suffix.lower() not in FORBIDDEN_EXTENSIONS
//   and item.name.lower() not in FORBIDDEN_FILENAMES
static bool scan_accepts(const std::wstring& name) {
    if (name.empty() || name[0] == L'.') return false;
    std::wstring lowName = to_lower_ascii(name);
    for (int i = 0; i < kForbiddenNameCount; ++i)
        if (lowName == kForbiddenFilenames[i]) return false;
    std::wstring ext = to_lower_ascii(py_suffix(name));
    for (int i = 0; i < kForbiddenExtCount; ++i)
        if (ext == kForbiddenExtensions[i]) return false;
    return true;
}

// Recursive worker mirroring base_path.rglob('*') (logic.py:202). Returns
// true when the global cap was exceeded (abort the whole scan).
static bool scan_dir_recursive(const std::wstring& dir, ScanAccum& st) {
    if (st.total > REC_MAX_SCAN_FILES) return true;      // logic.py:207-208 (checked before each item)

    WIN32_FIND_DATAW wfd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &wfd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return false;

    do {
        if (wcscmp(wfd.cFileName, L".") == 0 || wcscmp(wfd.cFileName, L"..") == 0) continue;
        std::wstring name = wfd.cFileName;
        std::wstring full = dir + L"\\" + name;

        if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            // rglob descends into every subdirectory (dot dirs included -
            // the file filter at line 209 is what excludes their content).
            if (!(wfd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {  // deviation 7: no reparse descent
                if (scan_dir_recursive(full, st)) { FindClose(h); return true; }
            }
        } else if (scan_accepts(name)) {
            // timestamp = item.stat().st_mtime (or st_atime), logic.py:210-213
            long long ts = st.wantAtime ? filetime_to_ll(wfd.ftLastAccessTime)
                                        : filetime_to_ll(wfd.ftLastWriteTime);
            st.found.emplace_back(ts, full);
            st.total++;                                   // logic.py:214-215
        }

        if (st.total % 200 == 0) Sleep(5);                // logic.py:216-217 (politeness throttle, exact modulo semantics)
        if (st.total > REC_MAX_SCAN_FILES) { FindClose(h); return true; }   // logic.py:207-208
    } while (FindNextFileW(h, &wfd));

    FindClose(h);
    return false;
}

// scan_files_by_time (logic.py:194-221).
static std::vector<std::pair<long long, std::wstring>> scan_files_by_time(bool atime) {
    std::vector<std::pair<long long, std::wstring>> out;
    ScanAccum st;
    st.wantAtime = atime;
    if (g_r.userDirs.empty()) return out;                 // logic.py:195-197
    for (const auto& base : g_r.userDirs) {               // logic.py:201
        if (scan_dir_recursive(base, st)) break;          // logic.py:218-219
    }
    out = std::move(st.found);
    std::stable_sort(out.begin(), out.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });  // logic.py:220
    return out;
}

// filter_user_files (logic.py:224-251).
static std::vector<std::pair<long long, std::wstring>>
filter_user_files(std::vector<std::pair<long long, std::wstring>> files, bool applyLocationFilter) {
    std::vector<std::pair<long long, std::wstring>> out;
    std::unordered_set<std::wstring> seen;
    for (auto& kv : files) {
        const std::wstring& filepath = kv.second;
        if (!file_exists(filepath)) continue;                              // logic.py:230-231
        std::wstring name = py_name_of(filepath);
        std::wstring lowName = to_lower_ascii(name);
        bool skip = false;
        for (int i = 0; i < kForbiddenNameCount; ++i)
            if (lowName == kForbiddenFilenames[i]) { skip = true; break; } // logic.py:232-233
        if (skip) continue;
        std::wstring ext = to_lower_ascii(py_suffix(name));
        for (int i = 0; i < kForbiddenExtCount; ++i)
            if (ext == kForbiddenExtensions[i]) { skip = true; break; }    // logic.py:234-235
        if (skip) continue;
        // logic.py:236 only applies on non-Windows platforms - not replicated here.
        std::wstring lowPath = to_lower_ascii(filepath);
        for (int i = 0; i < kForbiddenCompCount; ++i) {
            if (lowPath.find(kForbiddenPathComponents[i]) != std::wstring::npos) {  // logic.py:238-244: SUBSTRING match on the whole lowered path
                skip = true; break;
            }
        }
        if (skip) continue;
        if (applyLocationFilter && !is_in_user_folder(filepath)) continue; // logic.py:245
        if (seen.insert(filepath).second) {                                // logic.py:247-249 (exact-case dedupe)
            out.push_back(kv);
        }
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });       // logic.py:250
    return out;
}

// get_recent_files (logic.py:254-282) - Windows branch:
// primary results are empty (get_windows_recent_files returns [], logic.py:133-134).
std::vector<std::wstring> rec_get_recent_files(int maxDisplay) {
    std::vector<std::pair<long long, std::wstring>> primary;                // logic.py:255-261 (empty on Windows)
    const int primaryCount = (int)primary.size();                           // logic.py:263 uses the PRE-filter count
    auto primaryFiltered = filter_user_files(std::move(primary), /*applyLocationFilter=*/false);

    std::vector<std::pair<long long, std::wstring>> scan;
    if (primaryCount < maxDisplay) {                                        // logic.py:263
        int needed = maxDisplay - primaryCount;                             // logic.py:264
        scan = scan_files_by_time(false /*mtime*/);                         // logic.py:265
        if ((int)scan.size() < needed) {                                    // logic.py:267
            auto atime = scan_files_by_time(true /*atime*/);                // logic.py:268-269
            scan.insert(scan.end(), atime.begin(), atime.end());
        }
        scan = filter_user_files(std::move(scan), /*applyLocationFilter=*/false);  // logic.py:270
    }

    std::vector<std::pair<long long, std::wstring>> combined = primaryFiltered;
    combined.insert(combined.end(), scan.begin(), scan.end());              // logic.py:271
    std::stable_sort(combined.begin(), combined.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });   // logic.py:272

    std::vector<std::wstring> paths;
    std::unordered_set<std::wstring> seenPaths;
    for (const auto& kv : combined) {                                       // logic.py:273-280
        if (seenPaths.insert(kv.second).second) {
            paths.push_back(kv.second);
            if ((int)paths.size() >= maxDisplay) break;
        }
    }
    return paths;                                                           // logic.py:281-282
}

// ===========================================================================
// Open helpers
// ===========================================================================

// open_file_with_default_app (logic.py:371-385, Windows branch).
bool rec_open_file(const std::wstring& path) {
    if (!file_exists(path)) {
        MessageBoxW(g_r.hwnd, (L"'" + py_name_of(path) + L"' no es un archivo.").c_str(),
                    L"Error", MB_OK | MB_ICONERROR);                        // logic.py:372-375
        return false;
    }
    HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);  // logic.py:378 (os.startfile)
    return (INT_PTR)r > 32;   // ShellExecuteW returns > 32 on success
}

// open_file_location (logic.py:285-301, Windows branch).
void rec_open_file_location(const std::wstring& path) {
    std::wstring dir = py_parent_of(path);
    if (!dir_exists(dir)) {
        MessageBoxW(g_r.hwnd, (L"La carpeta '" + dir + L"' no existe.").c_str(),
                    L"Error", MB_OK | MB_ICONERROR);                        // logic.py:288-290
        return;
    }
    // Ruta absoluta al Explorador: evita que un explorer.exe plantado en el
    // PATH o en el directorio actual se ejecute en su lugar.
    wchar_t windows_dir[MAX_PATH] = {};
    std::wstring explorer = L"explorer.exe";
    if (GetWindowsDirectoryW(windows_dir, MAX_PATH) > 0) {
        explorer.assign(windows_dir);
        explorer += L"\\explorer.exe";
    }
    std::wstring cmd = L"explorer /select,\"" + path + L"\"";               // logic.py:293
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(explorer.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                       0, nullptr, nullptr, &si, &pi)) {
        if (pi.hProcess) CloseHandle(pi.hProcess);
        if (pi.hThread) CloseHandle(pi.hThread);
    }
}

// ===========================================================================
// Middle-button hold listener (mouse_listener.py) via venta::GestureEngine
// ===========================================================================

// _hold_check (mouse_listener.py:29-36): wait for cancel OR timeout; if the
// full hold_duration elapsed without a release, fire the toggle. Event-driven
// exactly like the Python (one thread per press, cancelled on release) - the
// old polling GetAsyncKeyState loop is gone.
static void hold_check_thread_proc() {
    double dur;
    EnterCriticalSection(&g_r.cfgLock);
    dur = g_r.cfg.hold_duration;
    LeaveCriticalSection(&g_r.cfgLock);
    DWORD ms = (DWORD)(dur * 1000.0 + 0.5);
    if (ms < 1) ms = 1;

    DWORD w = WaitForSingleObject(g_r.holdCancelEvent, ms);        // mouse_listener.py:30
    if (w == WAIT_OBJECT_0) return;                                // released before the hold elapsed (31)

    long long press = g_r.holdPressTick.load();
    if (press == 0) return;                                        // _middle_pressed_time is None (32)
    using clk = std::chrono::steady_clock;
    double elapsed = std::chrono::duration<double>(clk::duration(clk::now().time_since_epoch().count() - press)).count();
    if (elapsed >= dur) {                                          // mouse_listener.py:33-34
        HWND h = g_r.hwnd;
        if (h) PostMessageW(h, RMWM_TOGGLE, 0, 0);                 // gui.py:338-339 (marshal onto UI thread)
    }
}

// _on_click (mouse_listener.py:18-27).
static void middle_button_cb(bool pressed, void* /*user*/) {
    if (!g_r.holdCancelEvent) return;
    if (pressed) {
        ResetEvent(g_r.holdCancelEvent);                           // mouse_listener.py:22
        g_r.holdPressTick = (long long)std::chrono::steady_clock::now().time_since_epoch().count();  // mouse_listener.py:21
        std::thread(hold_check_thread_proc).detach();              // mouse_listener.py:23-24
    } else {
        SetEvent(g_r.holdCancelEvent);                             // mouse_listener.py:26
        g_r.holdPressTick = 0;                                     // mouse_listener.py:27
    }
}

// ===========================================================================
// Refresh timer (gui.py:329-336 and 435-439)
// ===========================================================================
void rec_apply_refresh_timer(HWND hwnd) {
    int interval;
    bool bg;
    EnterCriticalSection(&g_r.cfgLock);
    interval = g_r.cfg.refresh_interval_seconds;
    bg = g_r.cfg.run_in_background;
    LeaveCriticalSection(&g_r.cfgLock);
    // Python only arms the timer when run_in_background and interval > 0.
    if (bg && interval > 0) {
        UINT ms = (UINT)interval * 1000;
        g_r.timerIntervalMs = ms;
        SetTimer(hwnd, RM_TIMER_REFRESH, ms, nullptr);
    } else {
        g_r.timerIntervalMs = 0;
        KillTimer(hwnd, RM_TIMER_REFRESH);
    }
}

// ===========================================================================
// Two-key "show" hotkey (Tanda D) - mirrors the captura pattern
// (RegisterRecordingHotkey, Captura.cpp:3538-3561): RegisterHotKey on the
// module window with MOD_NOREPEAT; a conflict degrades silently (no hotkey,
// no crash, no invalid-modifiers registration).
// ===========================================================================
void rec_apply_hotkey(HWND hwnd) {
    // RegisterHotKey is thread-affine: WM_HOTKEY lands on the queue of the
    // REGISTERING thread and DispatchMessage would then run rec_wndproc from
    // there. Only the thread that owns hwnd may register/unregister, so this
    // is a no-op from any other thread (start() and the RMWM_RELOAD handler
    // in rec_wndproc both run on the owner thread; reload_config() itself
    // only reads config and posts RMWM_RELOAD).
    if (!hwnd || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) {
        return;
    }
    // Drop the previous hotkey first (the call just fails if there was none):
    // a RegisterHotKey with the same id and a NEW combination would fail
    // while the old one is still alive.
    UnregisterHotKey(hwnd, RM_HOTKEY_ID);

    int mods, vk;
    EnterCriticalSection(&g_r.cfgLock);
    mods = g_r.cfg.hotkey_modifiers;
    vk = g_r.cfg.hotkey_virtual_key;
    LeaveCriticalSection(&g_r.cfgLock);

    // Same validity criteria as captura's is_valid_hotkey (mirrored in
    // NativeSettings.cpp): at least one supported modifier, vk 1-255 and
    // != VK_ESCAPE. 0/0 (sin atajo) or anything invalid stays unregistered.
    const UINT supported = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
    if (mods == 0 || vk < 1 || vk > 255 || vk == VK_ESCAPE ||
        (mods & ~supported) != 0) {
        return;
    }
    RegisterHotKey(hwnd, RM_HOTKEY_ID, (UINT)mods | MOD_NOREPEAT, (UINT)vk);
}

// Worker scan; results are marshalled to the UI thread with PostMessage
// (deviation 6 - Python runs the scan synchronously at gui.py:330).
void rec_kick_scan() {
    if (g_r.scanBusy.exchange(true)) return;   // a scan already in flight: Python couldn't overlap (synchronous)
    int maxDisplay;
    EnterCriticalSection(&g_r.cfgLock);
    maxDisplay = g_r.cfg.max_files_display;
    LeaveCriticalSection(&g_r.cfgLock);
    std::thread([maxDisplay]() {
        auto files = rec_get_recent_files(maxDisplay);              // gui.py:330
        if (g_r.stopping.load()) { g_r.scanBusy = false; return; }
        auto* heap = new std::vector<std::wstring>(std::move(files));
        HWND h = g_r.hwnd;
        if (!h || !PostMessageW(h, RMWM_SCAN_DONE, 0, (LPARAM)heap)) {
            delete heap;
            g_r.scanBusy = false;
            return;
        }
        // scanBusy released when RMWM_SCAN_DONE is processed (see RecientesGui.cpp)
    }).detach();
}

// ===========================================================================
// Lifecycle - recientes_gui.py RecentFilesApp (public API)
// ===========================================================================
} // namespace recientes_impl

namespace recientes {
using namespace recientes_impl;

bool start(HINSTANCE hInst) {
    if (g_r.hwnd) return true;                       // already started
    g_r.stopping = false;
    g_r.hInst = hInst ? hInst : GetModuleHandleW(nullptr);

    build_extension_cache();                         // logic.py:98-103
    build_user_dirs();                               // logic.py:112-119
    load_config_locked();                            // recientes_config.py:57-77 (auto-creates the file)

    if (!rec_register_window_class(g_r.hInst)) return false;
    if (!rec_create_window(g_r.hInst)) return false;

    rec_build_fonts();                               // gui.py:283-296
    g_r.holdCancelEvent = CreateEventW(nullptr, TRUE /*manual reset*/, FALSE, nullptr);

    // MiddleClickHoldListener.start (mouse_listener.py:38-45) - the physical
    // middle-button feed comes from venta's gesture engine (GestureEngine.h).
    // El listener se mantiene attachado mientras el modulo este vivo, incluso
    // cuando la ventana se oculta (toggle / WM_CLOSE, con run_in_background en
    // cualquiera de los dos valores): asi el siguiente hold puede volver a
    // mostrarla. La unica baja esta en stop().
    venta::set_middle_button_listener(&middle_button_cb, &g_r);

    // Startup refresh timer (gui.py:435-439): armed only when
    // run_in_background && interval > 0; the first scan then happens after
    // refresh_interval_seconds, exactly like the Python after() schedule.
    rec_apply_refresh_timer(g_r.hwnd);

    // Tanda D: atajo de DOS teclas para mostrar la ventana (si hay combo
    // configurado en RECIENTES.txt). start() corre en el hilo que creó
    // g_r.hwnd, la afinidad que exige RegisterHotKey.
    rec_apply_hotkey(g_r.hwnd);

    g_r.visible = false;                             // gui.py:431-432 (withdraw at startup)
    ShowWindow(g_r.hwnd, SW_HIDE);
    return true;
}

void stop() {
    // Idempotente: una segunda llamada (doble Salir / WM_ENDSESSION) no debe
    // repetir la baja del listener ni destruir dos veces la ventana.
    if (g_r.stopping.exchange(true)) return;
    // Unico punto donde se desregistra el listener (mouse_listener.py:46-51).
    // El toggle/hide de la ventana NO lo desregistra: sin el callback el
    // siguiente hold del boton central no podria reabrir la ventana.
    venta::set_middle_button_listener(nullptr, nullptr);
    if (g_r.holdCancelEvent) SetEvent(g_r.holdCancelEvent);
    // Tanda D: baja del atajo de DOS teclas. Solo es posible desde el hilo
    // dueño de la ventana (afinidad del RegisterHotKey); si stop() corre en
    // otro hilo, la ruta RMWM_STOP -> WM_DESTROY (RecientesGui.cpp) hace la
    // baja en el hilo correcto antes de destruir la ventana.
    {
        HWND h = g_r.hwnd;
        if (h && GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) {
            UnregisterHotKey(h, RM_HOTKEY_ID);
        }
    }
    HWND h = g_r.hwnd;
    if (h) {
        DWORD pid = 0;
        DWORD tid = GetWindowThreadProcessId(h, &pid);
        if (tid == GetCurrentThreadId()) {
            DestroyWindow(h);                        // WM_DESTROY does the rest of the cleanup
        } else {
            PostMessageW(h, RMWM_STOP, 0, 0);        // unconditional destroy (WM_CLOSE would only hide)
        }
    }
}

// gui.py:354-361 (the "hidden -> visible" branch of _toggle_visibility_main_thread).
void show_window() {
    HWND h = g_r.hwnd;
    if (!h) return;
    if (GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId()) {
        PostMessageW(h, RMWM_SHOW, 0, 0);
        return;
    }
    if (g_r.visible) {
        SetForegroundWindow(h);                      // already visible: just raise
        return;
    }
    g_r.visible = true;
    rec_kick_scan();                                 // gui.py:356 - fresh scan (async; Python blocks first)
    rec_populate_rows();                             // show whatever the last scan cached, update on arrival
    InvalidateRect(h, nullptr, FALSE);
    ShowWindow(h, SW_SHOW);                          // gui.py:358 deiconify
    rec_center_window(h);                            // gui.py:359
    SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);  // gui.py:360 lift
    SetForegroundWindow(h);                          // gui.py:361 focus_force
}

void hide_window() {
    HWND h = g_r.hwnd;
    if (!h) return;
    if (GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId()) {
        PostMessageW(h, RMWM_HIDE, 0, 0);
        return;
    }
    g_r.visible = false;
    ShowWindow(h, SW_HIDE);                          // withdraw (gui.py:345)
}

bool is_visible() { return g_r.visible; }

void toggle_window() {
    HWND h = g_r.hwnd;
    if (!h) return;
    if (GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId()) {
        PostMessageW(h, RMWM_TOGGLE, 0, 0);
        return;
    }
    rec_do_toggle(h);
}

void reload_config() {
    load_config_locked();                            // re-read RECIENTES.txt (task contract)
    HWND h = g_r.hwnd;
    if (h) PostMessageW(h, RMWM_RELOAD, 0, 0);       // re-apply timer interval on the UI thread
}

std::wstring config_file_path() { return rec_config_path(); }

} // namespace recientes
