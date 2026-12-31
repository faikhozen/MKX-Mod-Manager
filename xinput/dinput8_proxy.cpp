// dinput8_proxy.cpp - MK10 asset redirect proxy (x64)
//
// Host DLL: xinput9_1_0.dll (game imports it; only 3 exports, all pure
// pass-through to the real System32\xinput9_1_0.dll — controller input is
// untouched). Renamed from the original dinput8.dll host to avoid clashes.
// Hooks CreateFileW + CreateFileA process-wide via MinHook inline hooks on
// kernel32. When redirect is active, opens of <pack>\X.xxx are redirected to
// _mods\<pack>\Asset\X.xxx. Vanilla files in Asset\ are NEVER overwritten.
//
// ImGui + DX11 overlay (F9) is an interactive menu: toggle redirect, enable/
// disable mod packs at runtime, rebuild the redirect map. Redirect auto-activates
// after the startup integrity sweep (first D3D11 Present). Pack changes apply to
// .xxx opens after rebuild.
//
// Config : <game root>\_mods\swap.ini
// Layout : <game root>\_mods\<pack>\Asset\<FILE>.xxx
// Log    : <game root>\_mods\swap.log

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <map>
#include <cwctype>
#include <cstring>
#include <atomic>
#include <mutex>

#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include "thirdparty\\imgui\\imgui.h"
#include "thirdparty\imgui\backends\imgui_impl_win32.h"
#include "thirdparty\imgui\backends\imgui_impl_dx11.h"
#include "thirdparty\minhook\include\MinHook.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

// ---------------------------------------------------------------- branding
// Author + version live in the window title string. ImGui renders widgets in
// the content area only — it never draws into the title bar — so a TextDisabled
// "credit" widget cannot appear there. The title is the one always-visible spot.
#include "plugin_version.h"
#define MOD_TITLE "MKX Mod Manager  v" MKX_VERSION "  by " MKX_AUTHOR

// ---------------------------------------------------------------- real xinput9_1_0
// Host exports are pure forwarders (pointers passed through opaquely; x64 has
// one calling convention, so no XInput structs needed here).
typedef DWORD (*PFN_XInputGetState)(DWORD, void*);
typedef DWORD (*PFN_XInputGetCapabilities)(DWORD, DWORD, void*);
typedef DWORD (*PFN_XInputSetState)(DWORD, void*);
static HMODULE                   g_real    = NULL;
static PFN_XInputGetState        g_realXGS = NULL;
static PFN_XInputGetCapabilities g_realXGC = NULL;
static PFN_XInputSetState        g_realXS  = NULL;

// ---------------------------------------------------------------- paths / cfg
static std::atomic<bool> dawnStageLoaded{false};
static std::wstring g_root, g_asset, g_mods, g_logPath;
static bool     g_enabled        = false;   // master enable
static DWORD    g_startupDelayMs = 500;
static DWORD    g_minVisibleMs   = 2000;
static std::wstring g_classFilter;          // empty = any class
static std::wstring g_titleFilter;          // empty = any title
static int      g_hotkey         = 0;       // VK code, 0 = disabled
static bool     g_immediate      = true;    // activate at startup (no window wait)

struct Pack { std::wstring name, dir; bool enabled; bool blocked; };
static std::vector<Pack> g_packs;

// ---- redirect state ----
static std::map<std::wstring, std::wstring> g_redirectMap; // lowercase fname -> full pack Asset path
static std::map<std::wstring, long>         g_hitCount;    // lowercase fname -> redirects
static std::vector<std::wstring>            g_conflicts;   // duplicate-file errors (shown in hit box)
static std::vector<std::wstring>            g_rejected;    // persistent "blocked enable" messages
static volatile LONG g_redirectActive = 0;   // 0 = off, 1 = on
static volatile LONG g_redirectCount  = 0;   // redirects performed (for logging)
static volatile LONG g_hookReady      = 0;   // 1 once MinHook hook is installed
static volatile LONG g_assetOpens     = 0;   // Asset\*.xxx opens seen (any result)
static volatile LONG g_presentSeen    = 0;   // 1 once the game presents its first frame
static bool          g_waitForRender  = true;  // auto-activate only after first Present (integrity passed)
static DWORD         g_presentSettleMs = 1500; // extra ms after first Present before auto-activating
static float         g_windowOpacity  = 0.7f; // overlay window alpha (menu slider, default 0.7)
static CRITICAL_SECTION g_mapCS;             // guards g_redirectMap / g_hitCount
static bool             g_mapCSReady  = false;

// ---------------------------------------------------------------- logging
static void Log(const std::wstring& msg) {
    if (g_logPath.empty()) return;
    FILE* f = _wfopen(g_logPath.c_str(), L"a, ccs=UTF-8");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fwprintf(f, L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] %s\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
        st.wMilliseconds, msg.c_str());
    fclose(f);
}

// ---------------------------------------------------------------- helpers
static std::wstring DirName(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring() : p.substr(0, pos);
}
static bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return (a != INVALID_FILE_ATTRIBUTES) && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool EndsWithI(const std::wstring& s, const std::wstring& suf) {
    if (s.size() < suf.size()) return false;
    std::wstring a = s.substr(s.size() - suf.size());
    for (size_t i = 0; i < a.size(); ++i)
        if (towlower(a[i]) != towlower(suf[i])) return false;
    return true;
}
static std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}
static bool ParseBool(const std::wstring& v, bool def) {
    std::wstring s = v; for (auto& c : s) c = (wchar_t)towlower(c);
    if (s == L"1" || s == L"true" || s == L"yes")  return true;
    if (s == L"0" || s == L"false" || s == L"no")   return false;
    return def;
}
static std::vector<std::wstring> ListFiles(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")
            && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            out.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}
static std::string ToUTF8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

// ---------------------------------------------------------------- ini
struct IniPair { std::wstring section, key, val; };
static std::vector<IniPair> g_ini;
static std::map<std::wstring, bool> g_packState; // pack name -> enabled (packstate.ini)

static void LoadConfig() {
    FILE* f = _wfopen((g_mods + L"\\swap.ini").c_str(), L"r, ccs=UTF-8");
    if (!f) { g_enabled = false; Log(L"swap.ini not found -> disabled"); return; }
    wchar_t line[1024];
    std::wstring section;
    while (fgetws(line, 1024, f)) {
        std::wstring s = Trim(line);
        if (s.empty() || s[0] == L';' || s[0] == L'#') continue;
        if (s[0] == L'[') {
            size_t e = s.find(L']');
            section = (e != std::wstring::npos) ? s.substr(1, e - 1) : s.substr(1);
            continue;
        }
        size_t eq = s.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = Trim(s.substr(0, eq));
        std::wstring val = Trim(s.substr(eq + 1));
        g_ini.push_back({ section, key, val });
        if (section == L"General") {
            if      (key == L"Enabled")             g_enabled = ParseBool(val, true);
            else if (key == L"StartupDelayMs")      g_startupDelayMs = (DWORD)wcstol(val.c_str(), NULL, 0);
            else if (key == L"MinVisibleMs")        g_minVisibleMs   = (DWORD)wcstol(val.c_str(), NULL, 0);
            else if (key == L"WindowClassContains") g_classFilter = val;
            else if (key == L"WindowTitleContains") g_titleFilter = val;
            else if (key == L"Hotkey")              g_hotkey = (int)wcstol(val.c_str(), NULL, 0);
            else if (key == L"Immediate")           g_immediate = ParseBool(val, true);
            else if (key == L"WaitForRender")       g_waitForRender = ParseBool(val, true);
            else if (key == L"PresentSettleMs")     g_presentSettleMs = (DWORD)wcstol(val.c_str(), NULL, 0);
        }
    }
    fclose(f);
}

// Per-session pack enabled-state, persisted so the user's setup survives a
// restart. Written to _mods\packstate.ini on every toggle; takes priority over
// swap.ini's [Pack_X] Enabled when present.
static void LoadPackState() {
    FILE* f = _wfopen((g_mods + L"\\packstate.ini").c_str(), L"r, ccs=UTF-8");
    if (!f) return;
    wchar_t line[1024];
    std::wstring section;
    while (fgetws(line, 1024, f)) {
        std::wstring s = Trim(line);
        if (s.empty() || s[0] == L';' || s[0] == L'#') continue;
        if (s[0] == L'[') {
            size_t e = s.find(L']');
            section = (e != std::wstring::npos) ? s.substr(1, e - 1) : s.substr(1);
            continue;
        }
        size_t eq = s.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = Trim(s.substr(0, eq));
        std::wstring val = Trim(s.substr(eq + 1));
        if (section.size() > 5 && section.compare(0, 5, L"Pack_") == 0 && key == L"Enabled")
            g_packState[section.substr(5)] = ParseBool(val, true);
    }
    fclose(f);
    Log(L"packstate.ini: " + std::to_wstring((int)g_packState.size()) + L" packs");
}

static void EnumeratePacks() {
    g_packs.clear();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_mods + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")
            && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            std::wstring name = fd.cFileName;
            std::wstring dir  = g_mods + L"\\" + name;
            if (DirExists(dir + L"\\Asset")) {
                Pack pk; pk.name = name; pk.dir = dir; pk.enabled = true; pk.blocked = false;
                auto sit = g_packState.find(name);
                if (sit != g_packState.end()) pk.enabled = sit->second;   // session state wins
                else for (auto& p : g_ini)
                    if (p.section == L"Pack_" + name && p.key == L"Enabled")
                        pk.enabled = ParseBool(p.val, true);
                g_packs.push_back(pk);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Persist the current enabled-intent of every pack so the session's setup is
// restored on the next launch (see LoadPackState). Called on every toggle.
static void SavePackState() {
    std::wstring path = g_mods + L"\\packstate.ini";
    FILE* f = _wfopen(path.c_str(), L"w, ccs=UTF-8");
    if (!f) { Log(L"WARNING: cannot write packstate.ini"); return; }
    fwprintf(f, L"; pack enabled-state, auto-written by swap proxy on toggle\n");
    for (auto& pk : g_packs)
        fwprintf(f, L"[Pack_%s]\nEnabled=%d\n\n", pk.name.c_str(), pk.enabled ? 1 : 0);
    fclose(f);
    Log(L"packstate.ini saved (" + std::to_wstring((int)g_packs.size()) + L" packs)");
}

// ---------------------------------------------------------------- redirect map
static void BuildRedirectMap() {
    std::map<std::wstring, std::wstring> newMap;
    std::map<std::wstring, std::wstring> owner;    // lowercase fname -> pack that won it
    std::vector<std::wstring> conflicts;
    int total = 0;
    for (auto& pk : g_packs) {
        if (!pk.enabled || pk.blocked) continue; // blocked packs don't redirect
        auto files = ListFiles(pk.dir + L"\\Asset");
        int n = 0;
        for (auto& fn : files) {
            if (!EndsWithI(fn, L".xxx")) continue;
            std::wstring key = fn;
            for (auto& c : key) c = (wchar_t)towlower(c);
            std::wstring fullPath = pk.dir + L"\\Asset\\" + fn;
            auto res = newMap.emplace(key, fullPath);
            if (res.second) { owner[key] = pk.name; n++; }
            else {
                // Duplicate: the first enabled pack wins. Tell the user which
                // pack blocks which and how to resolve it (disable first).
                Log(L"WARNING: duplicate file: " + fn + L" (pack " + pk.name + L")");
                conflicts.push_back(L"CONFLICT: " + fn + L" - pack '" + owner[key]
                    + L"' is active; disable it first, then enable '" + pk.name + L"'");
            }
        }
        Log(L"pack=" + pk.name + L" asset=" + std::to_wstring(n));
        total += n;
    }
    if (g_mapCSReady) EnterCriticalSection(&g_mapCS);
    g_redirectMap.swap(newMap);
    g_hitCount.clear();
    g_conflicts.swap(conflicts);
    if (g_mapCSReady) LeaveCriticalSection(&g_mapCS);
    Log(L"redirect map: " + std::to_wstring(total) + L" files, "
        + std::to_wstring((int)g_packs.size()) + L" packs");
}

// Returns conflict messages if enabling pack `pk` would clash with files owned
// by other already-enabled packs. Used to BLOCK a conflicting pack from being
// checked: the caller reverts the checkbox and shows these messages instead.
static std::vector<std::wstring> CheckPackConflicts(const Pack& pk) {
    std::vector<std::wstring> conflicts;
    std::map<std::wstring, std::wstring> owner; // lowercase fname -> owning pack
    for (auto& other : g_packs) {
        if (!other.enabled || other.blocked || other.name == pk.name) continue;
        for (auto& fn : ListFiles(other.dir + L"\\Asset")) {
            if (!EndsWithI(fn, L".xxx")) continue;
            std::wstring key = fn;
            for (auto& c : key) c = (wchar_t)towlower(c);
            owner[key] = other.name;
        }
    }
    for (auto& fn : ListFiles(pk.dir + L"\\Asset")) {
        if (!EndsWithI(fn, L".xxx")) continue;
        std::wstring key = fn;
        for (auto& c : key) c = (wchar_t)towlower(c);
        auto it = owner.find(key);
        if (it != owner.end())
            conflicts.push_back(L"CONFLICT: " + fn + L" - pack '" + it->second
                + L"' is active; disable it first, then enable '" + pk.name + L"'");
    }
    return conflicts;
}

// Startup / post-toggle conflict resolution: among packs that share .xxx files,
// only the FIRST (alphabetical) one stays active; later ones are flagged blocked
// AND have their enabled-intent cleared, so they stay unchecked until the user
// re-enables them manually (once the winner is disabled). Rebuilds the g_rejected
// notes shown in the hit box.
static void ResolveConflicts() {
    std::map<std::wstring, std::wstring> owner; // lowercase fname -> active pack
    std::vector<std::wstring> notes;
    for (auto& pk : g_packs) {
        pk.blocked = false;
        if (!pk.enabled) continue; // intent-disabled packs never claim files
        bool clash = false;
        for (auto& fn : ListFiles(pk.dir + L"\\Asset")) {
            if (!EndsWithI(fn, L".xxx")) continue;
            std::wstring key = fn;
            for (auto& c : key) c = (wchar_t)towlower(c);
            auto it = owner.find(key);
            if (it != owner.end()) {
                clash = true;
                notes.push_back(L"CONFLICT: " + fn + L" - pack '" + it->second
                    + L"' is active; disable it first, then enable '" + pk.name + L"'");
                break; // one note per blocked pack is enough
            }
        }
        if (clash) { pk.blocked = true; pk.enabled = false; } // clear intent -> stays unchecked until user re-enables manually
        else for (auto& fn : ListFiles(pk.dir + L"\\Asset")) {
            if (!EndsWithI(fn, L".xxx")) continue;
            std::wstring key = fn;
            for (auto& c : key) c = (wchar_t)towlower(c);
            owner[key] = pk.name;
        }
    }
    if (g_mapCSReady) EnterCriticalSection(&g_mapCS);
    g_rejected.swap(notes);
    if (g_mapCSReady) LeaveCriticalSection(&g_mapCS);
}

// ---------------------------------------------------------------- CreateFileW hook
typedef HANDLE (WINAPI *PFN_CreateFileW)(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile);
static PFN_CreateFileW g_origCreateFileW = NULL;
typedef HANDLE (WINAPI *PFN_CreateFileA)(
    LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile);
static PFN_CreateFileA g_origCreateFileA = NULL;
static volatile LONG g_diagCount = 0;

static bool IsXxxName(const wchar_t* s, size_t len) {
    return len >= 4
        && towlower(s[len-4]) == L'.'
        && towlower(s[len-3]) == L'x'
        && towlower(s[len-2]) == L'x'
        && towlower(s[len-1]) == L'x';
}

// Shared open core for both CreateFileW and CreateFileA hooks.
// widePath = normalized wide path (no trailing NUL). ansiPath = original ANSI (A hook only).
static HANDLE CoreOpen(const std::wstring& widePath, LPCSTR ansiPath,
    DWORD dwDesiredAccess, DWORD dwShareMode, LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition, DWORD dwFlagsAndAttributes, HANDLE hTemplateFile, bool useWide)
{
    // --- temporary diagnostics: log first 60 opens and any .xxx open ---
    {
        std::wstring low = widePath;
        for (auto& c : low) c = (wchar_t)towlower(c);
        bool selfLog = (low.find(L"swap.log") != std::wstring::npos);
        if (!selfLog) {
            LONG n = InterlockedIncrement(&g_diagCount);
            bool isXxx = (low.find(L".xxx") != std::wstring::npos);
            bool diag = (n <= 60) || isXxx;
            if (diag)
                Log(L"DIAG" + std::wstring(useWide ? L"W" : L"A") + L"#"
                    + std::to_wstring(n) + L" " + widePath);
        }
    }

    size_t len = widePath.size();
    if (!IsXxxName(widePath.c_str(), len)) {
        return useWide
            ? g_origCreateFileW(widePath.c_str(), dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile)
            : g_origCreateFileA(ansiPath, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
    }

    // basename -> lowercase key
    size_t pos = len;
    while (pos > 0 && widePath[pos-1] != L'\\' && widePath[pos-1] != L'/') pos--;
    std::wstring key = widePath.substr(pos);
    for (auto& c : key) c = (wchar_t)towlower(c);

    bool write = (dwDesiredAccess & (GENERIC_WRITE | DELETE | WRITE_OWNER | WRITE_DAC)) != 0;
    bool active = (g_redirectActive != 0);

    std::wstring target;
    if (g_mapCSReady) EnterCriticalSection(&g_mapCS);
    auto it = g_redirectMap.find(key);
    if (it != g_redirectMap.end()) target = it->second;
    if (g_mapCSReady) LeaveCriticalSection(&g_mapCS);

    if (active && !target.empty() && !write) {
        InterlockedIncrement(&g_redirectCount);
        InterlockedIncrement(&g_assetOpens);
        if (g_mapCSReady) EnterCriticalSection(&g_mapCS);
        if (key == L"bgnd_trainingroom_mapassets.xxx") dawnStageLoaded = target.find(L"Dawn_") != std::wstring::npos;
        g_hitCount[key]++;
        if (g_mapCSReady) LeaveCriticalSection(&g_mapCS);
        Log(L"REDIRECT" + std::wstring(useWide ? L"W" : L"A") + L" " + widePath
            + L" -> " + target + L" (n=" + std::to_wstring((long)g_redirectCount) + L")");
        // Target is always a wide path; open via the wide original.
        return g_origCreateFileW(target.c_str(), dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
    }

    InterlockedIncrement(&g_assetOpens);
    {
        const wchar_t* why = write ? L" [write-open]" : (!active ? L" [redirect off]" : L" [not in map]");
        Log(L"OPEN" + std::wstring(useWide ? L"W" : L"A") + L" " + widePath + why);
    }
    return useWide
        ? g_origCreateFileW(widePath.c_str(), dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile)
        : g_origCreateFileA(ansiPath, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

static HANDLE WINAPI hooked_CreateFileW(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
{
    if (lpFileName) {
        std::wstring wide(lpFileName);
        return CoreOpen(wide, NULL, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
            dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile, true);
    }
    return g_origCreateFileW(lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
        dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

static HANDLE WINAPI hooked_CreateFileA(
    LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
{
    if (lpFileName) {
        int wlen = MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, NULL, 0);
        std::wstring wide;
        if (wlen > 0) {
            wide.resize((size_t)wlen);
            MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, &wide[0], wlen);
            if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
        }
        return CoreOpen(wide, lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
            dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile, false);
    }
    return g_origCreateFileA(lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
        dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

static bool InstallCreateFileHooks() {
    // MK10 imports CreateFileW and CreateFileA from kernel32.dll (dumpbin-verified),
    // so hook both exports. MinHook inline-hooks the real function in memory,
    // which also covers kernel32 -> KERNELBASE forwarding.
    HMODULE kb = GetModuleHandleW(L"kernel32.dll");
    if (!kb) kb = LoadLibraryW(L"kernel32.dll");
    if (!kb) { Log(L"MinHook: kernel32.dll not available"); return false; }
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK) {
        Log(L"MinHook: MH_Initialize failed (" + std::to_wstring((int)st) + L")");
        return false;
    }
    bool ok = false;
    PFN_CreateFileW targetW = (PFN_CreateFileW)GetProcAddress(kb, "CreateFileW");
    if (targetW) {
        st = MH_CreateHookApiEx(L"kernel32.dll", "CreateFileW", (LPVOID)hooked_CreateFileW, (LPVOID*)&g_origCreateFileW, NULL);
        if (st == MH_OK && MH_EnableHook(targetW) == MH_OK) {
            Log(L"MinHook: CreateFileW inline hook @ 0x"
                + std::to_wstring((unsigned long long)(uintptr_t)targetW));
            ok = true;
        } else {
            Log(L"MinHook: CreateFileW hook failed (" + std::to_wstring((int)st) + L")");
        }
    } else {
        Log(L"MinHook: CreateFileW not found in kernel32");
    }
    PFN_CreateFileA targetA = (PFN_CreateFileA)GetProcAddress(kb, "CreateFileA");
    if (targetA) {
        st = MH_CreateHookApiEx(L"kernel32.dll", "CreateFileA", (LPVOID)hooked_CreateFileA, (LPVOID*)&g_origCreateFileA, NULL);
        if (st == MH_OK && MH_EnableHook(targetA) == MH_OK) {
            Log(L"MinHook: CreateFileA inline hook @ 0x"
                + std::to_wstring((unsigned long long)(uintptr_t)targetA));
            ok = true;
        } else {
            Log(L"MinHook: CreateFileA hook failed (" + std::to_wstring((int)st) + L")");
        }
    } else {
        Log(L"MinHook: CreateFileA not found in kernel32");
    }
    if (ok) InterlockedExchange(&g_hookReady, 1);
    return ok;
}

// ---------------------------------------------------------------- worker
static DWORD WINAPI WorkerThread(LPVOID) {
    Sleep(g_startupDelayMs);
    Log(L"worker start; packs=" + std::to_wstring(g_packs.size())
        + L" immediate=" + std::to_wstring(g_immediate ? 1 : 0)
        + L" waitForRender=" + std::to_wstring(g_waitForRender ? 1 : 0)
        + L" settleMs=" + std::to_wstring(g_presentSettleMs)
        + L" startupDelay=" + std::to_wstring(g_startupDelayMs));
    // Redirect is controlled by the F9 menu. With Immediate on, auto-activate at
    // startup - but only AFTER the game's startup integrity sweep has passed. The
    // sweep hashes Asset\*.xxx, so serving modded bytes during it fails the check.
    // The first D3D11 Present means the game is rendering (past the gate), so wait
    // for that plus a short settle before turning the redirect on.
    if (g_enabled && g_immediate) {
        if (g_waitForRender) {
            for (int i = 0; i < 600 && !g_presentSeen; ++i) Sleep(50); // up to 30s
            if (!g_presentSeen)
                Log(L"WARNING: no Present within 30s; activating redirect anyway");
            else
                Sleep(g_presentSettleMs);
        }
        InterlockedExchange(&g_redirectActive, 1);
        Log(L"REDIRECT ACTIVE (after integrity) -> pack Asset");
    }
    return 0;
}

// ---------------------------------------------------------------- ImGui overlay (Present-hook)
// True in-game overlay: hook D3D11CreateDevice -> capture device -> walk to
// IDXGIFactory -> detour CreateSwapChain -> detour the swapchain's Present.
// Each Present draws ImGui onto the game's back buffer, then chains to the
// original Present. F9 toggles the menu (polled inside the Present hook).
static bool g_imguiInited = false;
static volatile LONG g_uiVisible = 0;     // menu shown?
static bool          g_menuOpen  = true;  // p_open for Begin(): native title-bar X
static volatile LONG g_drawFrame = 0;
// Coexistence with other D3D11 hooks (MKXHook / ermaccer's ASI, loaded via the
// ultimate-asi-loader dinput8.dll). MKXHook runs its own ImGui menu on the game
// device and creates a small probe swapchain (~100x100) before the game's real
// one. Two conflicts are handled here: (a) we must not capture/hook the probe
// swapchain, (b) our ImGui::CreateContext() steals the process-wide current
// context (GImGui) from MKXHook - the foreign context is saved and restored
// around every frame so MKXHook's ImGui calls keep seeing their own context.
static ImGuiContext* g_ourCtx       = NULL;  // our ImGui context (created in EnsureImGui)
static ImGuiContext* g_foreignCtx   = NULL;  // pre-existing context (e.g. MKXHook's), restored after each frame
static bool          g_badBufLogged = false; // tiny back-buffer rejection logged once

// Captured game D3D11 state (set once, read in the Present hook).
static ID3D11Device*           g_device  = NULL;
static ID3D11DeviceContext*    g_context = NULL;
static IDXGISwapChain*         g_swap    = NULL;
static ID3D11RenderTargetView* g_rtv     = NULL;   // back-buffer RTV
static UINT                    g_rtvW = 0, g_rtvH = 0;
static DXGI_FORMAT             g_fmt = DXGI_FORMAT_UNKNOWN;
static std::mutex              g_d3dMutex;          // guards the above
static bool                    g_factoryHooked = false; // IDXGIFactory::CreateSwapChain vtable hooked

// ---- ImGui context / backend (created lazily on the game's device) ----
static bool EnsureImGui() {
    if (g_imguiInited) return true;
    // Another hook (MKXHook) may already own the current ImGui context. Save it
    // and restore it after our frame: CreateContext() makes OUR context the
    // process-wide current one, and MKXHook's ImGui calls would then run against
    // our context with its backend data -> crash. (See coexistence note above.)
    g_foreignCtx = ImGui::GetCurrentContext();
    if (g_foreignCtx)
        Log(L"foreign ImGui context detected (MKXHook?) - restoring after each frame");
    g_ourCtx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ourCtx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = NULL; io.LogFilename = NULL;
    ImGui::StyleColorsDark();
    // The game hides the OS cursor; let ImGui draw its own software cursor.
    io.MouseDrawCursor = true;
    io.DisplaySize = ImVec2((float)g_rtvW, (float)g_rtvH);
    ImGui_ImplWin32_Init(GetForegroundWindow());
    ImGui_ImplDX11_Init(g_device, g_context);
    g_imguiInited = true;
    Log(L"ImGui initialized on game device");
    return true;
}

// (Re)create the back-buffer RTV from the current swapchain buffer.
static bool EnsureRTV() {
    if (!g_swap || !g_device) return false;
    ID3D11Texture2D* back = NULL;
    HRESULT hr = g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (FAILED(hr) || !back) { if (back) back->Release(); return false; }
    D3D11_TEXTURE2D_DESC td; back->GetDesc(&td);
    // Reject absurdly small buffers: a foreign hook's probe swapchain (MKXHook
    // creates ~100x100) must never get an RTV - drawing into a buffer another
    // hook owns conflicts and crashes the game. Wait for a sane back-buffer.
    if (td.Width < 320 || td.Height < 180) {
        if (!g_badBufLogged) {
            g_badBufLogged = true;
            Log(L"back-buffer " + std::to_wstring(td.Width) + L"x" + std::to_wstring(td.Height)
                + L" too small - RTV skipped (foreign swapchain?)");
        }
        back->Release();
        return false;
    }
    g_badBufLogged = false;
    if (g_rtv && (td.Width != g_rtvW || td.Height != g_rtvH || td.Format != g_fmt)) {
        g_rtv->Release(); g_rtv = NULL;
    }
    g_rtvW = td.Width; g_rtvH = td.Height; g_fmt = td.Format;
    if (!g_rtv) {
        if (FAILED(g_device->CreateRenderTargetView(back, NULL, &g_rtv))) {
            back->Release(); return false;
        }
        Log(L"RTV created " + std::to_wstring(g_rtvW) + L"x" + std::to_wstring(g_rtvH));
    }
    back->Release();
    return g_rtv != NULL;
}

static void ShutdownOverlay() {
    std::lock_guard<std::mutex> lk(g_d3dMutex);
    if (g_imguiInited) {
        // Backend shutdown operates on the CURRENT context - make ours current
        // first (a foreign context may have been left current by an early exit).
        if (g_ourCtx) ImGui::SetCurrentContext(g_ourCtx);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imguiInited = false;
        g_ourCtx = NULL; g_foreignCtx = NULL;
    }
    if (g_rtv)    { g_rtv->Release();    g_rtv = NULL; }
    g_device = NULL; g_context = NULL; g_swap = NULL;
    g_rtvW = g_rtvH = 0; g_fmt = DXGI_FORMAT_UNKNOWN;
}

// noinline: DrawUI has C++ objects requiring unwinding; it must stay a separate
// function so the __try wrapper (SafeDrawUI) compiles (C2712) and an exception
// inside ImGui/D3D11 is caught instead of tearing down the game.
static void __declspec(noinline) DrawUI() {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // A Present-only overlay has no window-message hook, so the Win32 backend
    // never receives WM_LBUTTONDOWN/UP (mouse *position* still arrives via the
    // backend's GetCursorPos fallback). Poll the physical button state and feed
    // it into ImGui manually so clicks / checkboxes work.
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMouseButtonEvent(0, (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
        io.AddMouseButtonEvent(1, (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
        io.AddMouseButtonEvent(2, (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
    }
    ImGui::NewFrame();
    // Position/size are set once so the user can freely move and resize the
    // window; the choice persists across F9 show/hide toggles.
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Once);
    ImGui::SetNextWindowSize(ImVec2(560, 460), ImGuiCond_Once);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, g_windowOpacity);
    ImGui::Begin(MOD_TITLE, &g_menuOpen, ImGuiWindowFlags_NoCollapse);

    ImGui::PushItemWidth(220.0f);
    ImGui::SliderFloat("Opacity", &g_windowOpacity, 0.20f, 1.00f, "%.2f");
    ImGui::PopItemWidth();

    bool redirectOn = (g_redirectActive != 0);
    if (ImGui::Checkbox("Redirect ACTIVE (use pack Asset .xxx)", &redirectOn)) {
        InterlockedExchange(&g_redirectActive, redirectOn ? 1 : 0);
        Log(std::wstring(L"menu: redirect ") + (redirectOn ? L"ON" : L"OFF"));
    }
    ImGui::Text("Hook: %s   Redirects: %ld   Asset .xxx opens: %ld",
        g_hookReady ? "installed" : "NOT INSTALLED",
        (long)g_redirectCount, (long)g_assetOpens);
    ImGui::Separator();

    ImGui::Text("Packs (%d) - toggling rebuilds the map:", (int)g_packs.size());
    // The list shrinks to fit and is capped at 65% of the menu height, so the
    // scrollbar only appears once the packs would exceed that budget. A bordered
    // child keeps WindowPadding + its border, so add that inset to the fitted
    // height - otherwise the content never quite fits and a scrollbar always shows.
    float rowH     = ImGui::GetFrameHeightWithSpacing();
    float childPad = ImGui::GetStyle().WindowPadding.y * 2.0f
                   + ImGui::GetStyle().ChildBorderSize * 2.0f;
    float maxH     = ImGui::GetWindowHeight() * 0.65f;
    float listH    = (float)g_packs.size() * rowH + childPad;
    if (listH > maxH) listH = maxH;
    ImGui::BeginChild("##packlist", ImVec2(0.0f, listH), ImGuiChildFlags_Borders);
    bool dirty = false;
    for (auto& pk : g_packs) {
        std::string label = ToUTF8(pk.name);
        // Draw the EFFECTIVE state: a pack blocked by an earlier clash has its
        // intent cleared (enabled=false), so it shows unchecked until re-enabled.
        bool eff = pk.enabled && !pk.blocked;
        if (ImGui::Checkbox(label.c_str(), &eff)) {
            if (eff) {
                // BLOCK: enabling would clash with an already-active pack ->
                // revert the check and explain why instead (no state change).
                auto cc = CheckPackConflicts(pk);
                if (!cc.empty()) {
                    if (g_mapCSReady) EnterCriticalSection(&g_mapCS);
                    for (auto& m : cc) {
                        bool dup = false;
                        for (auto& e : g_rejected) if (e == m) { dup = true; break; }
                        if (!dup) g_rejected.push_back(m);
                    }
                    if (g_mapCSReady) LeaveCriticalSection(&g_mapCS);
                    Log(L"menu: blocked enabling pack " + pk.name + L" (file conflict)");
                    continue; // no state change -> no rebuild
                }
                pk.enabled = true; pk.blocked = false;
            } else {
                pk.enabled = false; // user disabled it (intent saved)
            }
            dirty = true; // genuine change (clean enable, or disable)
        }
    }
    ImGui::EndChild();
    if (dirty) {
        ResolveConflicts();   // recompute blocked flags + rebuild g_rejected notes
        BuildRedirectMap();
        SavePackState();      // persist this session's enabled-setup
        Log(L"menu: pack toggled -> map rebuilt + state saved");
    }
    if (ImGui::Button("Rebuild map")) { ResolveConflicts(); BuildRedirectMap(); }

    ImGui::Separator();
    std::vector<std::pair<std::wstring, long>> hits;
    std::vector<std::wstring> conflicts;
    if (g_mapCSReady) EnterCriticalSection(&g_mapCS);
    for (auto& kv : g_hitCount) hits.push_back(kv);
    for (auto& r : g_rejected) conflicts.push_back(r);
    for (auto& c : g_conflicts) conflicts.push_back(c);
    if (g_mapCSReady) LeaveCriticalSection(&g_mapCS);
    if (!hits.empty() || !conflicts.empty()) {
        ImGui::Text("Redirect hits / errors:");
        // Own bordered box, same inset math as the pack list: fits at most 4
        // rows (conflicts first, then hits); beyond that it scrolls.
        size_t rows  = conflicts.size() + hits.size();
        float textH  = ImGui::GetTextLineHeightWithSpacing();
        float hitH   = (float)rows * textH + childPad;
        float maxHitH = 4.0f * textH + childPad;
        if (hitH > maxHitH) hitH = maxHitH;
        ImGui::BeginChild("##hitlist", ImVec2(0.0f, hitH), ImGuiChildFlags_Borders);
        for (auto& c : conflicts)
            ImGui::TextColored(ImVec4(1.00f, 0.45f, 0.45f, 1.00f), "  %s", ToUTF8(c).c_str());
        for (auto& kv : hits)
            ImGui::Text("  %s  x%ld", ToUTF8(kv.first).c_str(), kv.second);
        ImGui::EndChild();
    }
    ImGui::Separator();
    ImGui::Text("root: %s", ToUTF8(g_root).c_str());
    ImGui::Text("F9: show/hide this menu. Close game to exit.");

    // Author/version credit is in the window title (MOD_TITLE), not a widget —
    // ImGui renders widgets in the content area, never the title bar.
    ImGui::End();
    if (!g_menuOpen) { InterlockedExchange(&g_uiVisible, 0); g_menuOpen = true; }
    ImGui::PopStyleVar();
    ImGui::Render();

    // Bind the back-buffer RTV, then draw. The DX11 backend sets the viewport
    // but does NOT bind a render target - we must OMSetRenderTargets here, then
    // restore the game's prior targets.
    ID3D11RenderTargetView*  oldRTV = NULL;
    ID3D11DepthStencilView*  oldDSV = NULL;
    g_context->OMGetRenderTargets(1, &oldRTV, &oldDSV);
    g_context->OMSetRenderTargets(1, &g_rtv, NULL);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_context->OMSetRenderTargets(1, &oldRTV, oldDSV);
    if (oldRTV) oldRTV->Release();
    if (oldDSV) oldDSV->Release();

    if (++g_drawFrame <= 5 || g_drawFrame % 120 == 0) {
        ImGuiIO& io = ImGui::GetIO();
        ImDrawData* dd = ImGui::GetDrawData();
        Log(L"draw#" + std::to_wstring(g_drawFrame)
            + L" disp=" + std::to_wstring((int)io.DisplaySize.x) + L"x" + std::to_wstring((int)io.DisplaySize.y)
            + L" cmdlists=" + std::to_wstring(dd ? dd->CmdListsCount : -1)
            + L" vtx=" + std::to_wstring(dd ? dd->TotalVtxCount : -1));
    }
}

// SEH wrapper around DrawUI: an access violation inside ImGui/D3D11 (e.g. a
// residual conflict with MKXHook's device/context state) disables the overlay
// and logs the exception code instead of hard-crashing the game. The handler
// lives in its own function so SafeDrawUI itself needs no object unwinding.
static void HandleDrawUIException(DWORD code) {
    wchar_t buf[16];
    swprintf_s(buf, L"0x%08X", (unsigned)code);
    Log(L"DrawUI exception " + std::wstring(buf) + L" - overlay disabled");
    InterlockedExchange(&g_uiVisible, 0);
}
static void SafeDrawUI() {
    __try { DrawUI(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { HandleDrawUIException(GetExceptionCode()); }
}

// ---- Present detour ----
typedef HRESULT (STDAPICALLTYPE *PFN_Present)(IDXGISwapChain*, UINT, UINT);
static PFN_Present g_origPresent = NULL;

#include "dawn_render.h"
static HRESULT STDAPICALLTYPE hooked_Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    Dawn::present();
    // First rendered frame = the game is past its startup integrity gate. Mark it
    // so WorkerThread activates the redirect only after the hash sweep has passed.
    if (!g_presentSeen) InterlockedExchange(&g_presentSeen, 1);
    // Poll the hotkey (edge) to toggle the menu.
    static bool hotkeyPrev = false;
    int hk = g_hotkey ? g_hotkey : VK_F9;
    bool down = (GetAsyncKeyState(hk) & 0x8000) != 0;
    if (down && !hotkeyPrev) {
        if (!g_uiVisible) {
            std::lock_guard<std::mutex> lk(g_d3dMutex);
            if (EnsureRTV()) { InterlockedExchange(&g_uiVisible, 1); Log(L"overlay shown"); }
        } else {
            InterlockedExchange(&g_uiVisible, 0);
            Log(L"overlay hidden");
        }
    }
    hotkeyPrev = down;

    if (g_uiVisible) {
        std::lock_guard<std::mutex> lk(g_d3dMutex);
        if (!g_device || FAILED(g_device->GetDeviceRemovedReason())) {
            // Device gone (removed/lost): hide the overlay instead of drawing
            // into a dead device (that would crash).
            InterlockedExchange(&g_uiVisible, 0);
            Log(L"device gone/removed - overlay hidden");
        } else if (EnsureImGui()) {
            if (EnsureRTV()) {
                ImGuiIO& io = ImGui::GetIO();
                io.DisplaySize = ImVec2((float)g_rtvW, (float)g_rtvH);
                SafeDrawUI();
            }
            // Give any foreign ImGui context (MKXHook's) back before returning:
            // our CreateContext() stole the process-wide current context.
            if (g_foreignCtx) ImGui::SetCurrentContext(g_foreignCtx);
        }
    }
    return g_origPresent(pSwapChain, SyncInterval, Flags);
}

// ---- Capture the swapchain + detour its Present (shared by both creation paths) ----
static void HookSwapChainPresent(IDXGISwapChain* sc) {
    if (!sc || g_swap) return;
    // Sanity-check the swapchain before capturing/hooking it. MKXHook creates a
    // small probe swapchain (~100x100) BEFORE the game's real one; capturing it
    // would hook the wrong Present and draw into a foreign buffer (crash). Skip
    // tiny swapchains and keep waiting - the game's real swapchain arrives via
    // the same CreateSwapChain slot seconds later (11 s in the working session).
    DXGI_SWAP_CHAIN_DESC sd;
    if (SUCCEEDED(sc->GetDesc(&sd))) {
        if (sd.BufferDesc.Width < 320 || sd.BufferDesc.Height < 180) {
            Log(L"swapchain " + std::to_wstring(sd.BufferDesc.Width) + L"x"
                + std::to_wstring(sd.BufferDesc.Height) + L" too small - skipped (foreign probe?)");
            return;
        }
        Log(L"swapchain captured " + std::to_wstring(sd.BufferDesc.Width) + L"x"
            + std::to_wstring(sd.BufferDesc.Height));
    } else {
        Log(L"swapchain captured (desc unavailable)");
    }
    // Use the device actually presenting the full-size game window.
    Microsoft::WRL::ComPtr<ID3D11Device> renderDevice;
    if(SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&renderDevice)))) {
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> renderContext;
            renderDevice->GetImmediateContext(&renderContext);
            if(renderContext.Get()!=g_context) Log(L"Dawn: using swapchain graphics context");
            std::wstring motion = g_mods + L"\\Dawn_motion_test\\Dawn.motion";
            if (GetFileAttributesW(motion.c_str()) == INVALID_FILE_ATTRIBUTES)
                motion = g_mods + L"\\Dawn_Training_static\\Dawn.motion";
            Dawn::init(renderContext.Get(), motion);
    }
    g_swap = sc;
    g_swap->AddRef();
    // Present vtable slot 8: IUnknown 0-2, IDXGIObject 3-6, GetDevice 7, Present 8.
    void** vtbl = *(void***)g_swap;
    PFN_Present* slot = (PFN_Present*)&vtbl[8];
    MH_STATUS st = MH_CreateHook((LPVOID)*slot, (LPVOID)hooked_Present, (LPVOID*)&g_origPresent);
    if (st == MH_OK && MH_EnableHook((LPVOID)*slot) == MH_OK)
        Log(L"Present hook installed @ slot 8");
    else
        Log(L"Present hook failed (" + std::to_wstring((int)st) + L")");
}

// ---- Factory CreateSwapChain detour: capture the swapchain, then detour its Present ----
typedef HRESULT (STDAPICALLTYPE *PFN_CreateSwapChain)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
static PFN_CreateSwapChain g_origCreateSwapChain = NULL;

static HRESULT STDAPICALLTYPE hooked_CreateSwapChain(IDXGIFactory* pFactory, IUnknown* pDevice,
        DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChain(pFactory, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain)
        HookSwapChainPresent(*ppSwapChain);
    return hr;
}

// NOTE: the IDXGIFactory2::CreateSwapChainForHwnd detour was REMOVED. Its
// vtable-slot computation was broken (MSVC single-inheritance member pointers
// hold a function pointer, not a this-offset, so the "slot" was garbage and the
// hook was always skipped). This game creates its swapchain via
// IDXGIFactory::CreateSwapChain (slot 10), which is hooked above.

// ---- D3D11CreateDevice detour: capture device + context, walk to factory ----
typedef HRESULT (STDAPICALLTYPE *PFN_D3D11CreateDevice)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT,
    UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
static PFN_D3D11CreateDevice g_origD3D11CreateDevice = NULL;

static std::wstring HrHex(HRESULT hr) {
    wchar_t buf[16];
    swprintf_s(buf, L"0x%08X", (unsigned)hr);
    return buf;
}

// Walk the IDXGIObject GetParent chain upward until we reach the IDXGIFactory.
// A D3D11 device's parent is NOT the factory directly (single GetParent with
// IID_IDXGIFactory returns E_NOINTERFACE), so we step up the chain:
// device -> DXGI device -> adapter -> factory. Returns an AddRef'd factory or NULL.
static IDXGIFactory* GetFactoryFromDevice(ID3D11Device* device) {
    IDXGIObject* obj = NULL;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&obj))) || !obj) return NULL;
    IDXGIFactory* factory = NULL;
    IDXGIObject* cur = obj;
    for (int depth = 0; depth < 6 && cur && !factory; depth++) {
        factory = NULL;
        if (SUCCEEDED(cur->GetParent(IID_PPV_ARGS(&factory))) && factory) break;
        factory = NULL;
        IDXGIObject* parent = NULL;
        if (SUCCEEDED(cur->GetParent(IID_PPV_ARGS(&parent))) && parent) cur = parent;
        else break;
    }
    obj->Release();
    return factory;
}

// Install the swapchain-creation hook on a DXGI factory: IDXGIFactory::
// CreateSwapChain (vtable slot 10). The CreateSwapChainForHwnd path was removed
// (broken slot computation; this game uses CreateSwapChain - see note above).
static void InstallFactoryHooks(IDXGIFactory* pFactory) {
    void** fvtbl = *(void***)pFactory;
    PFN_CreateSwapChain* cslot = (PFN_CreateSwapChain*)&fvtbl[10];
    MH_STATUS st = MH_CreateHook((LPVOID)*cslot, (LPVOID)hooked_CreateSwapChain, (LPVOID*)&g_origCreateSwapChain);
    if (st == MH_OK && MH_EnableHook((LPVOID)*cslot) == MH_OK) {
        g_factoryHooked = true;
        Log(L"factory CreateSwapChain hook installed @ slot 10");
    } else {
        Log(L"factory CreateSwapChain hook failed (" + std::to_wstring((int)st) + L")");
    }
}

static HRESULT STDAPICALLTYPE hooked_D3D11CreateDevice(
    IDXGIAdapter* pAdapter, D3D_DRIVER_TYPE DriverType, HMODULE Software, UINT Flags,
    const D3D_FEATURE_LEVEL* pFeatureLevels, UINT FeatureLevels, UINT SDKVersion,
    ID3D11Device** ppDevice, D3D_FEATURE_LEVEL* pFeatureLevel, ID3D11DeviceContext** ppImmediateContext) {
    HRESULT hr = g_origD3D11CreateDevice(pAdapter, DriverType, Software, Flags, pFeatureLevels,
        FeatureLevels, SDKVersion, ppDevice, pFeatureLevel, ppImmediateContext);
    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        std::lock_guard<std::mutex> lk(g_d3dMutex);
        if (!g_device) {
            (*ppDevice)->AddRef();
            g_device = *ppDevice;
            if (ppImmediateContext && *ppImmediateContext) { (*ppImmediateContext)->AddRef(); g_context = *ppImmediateContext; }
            Log(L"D3D11 device captured");
        }
        // Retry hooking the factory's swapchain-creation methods until CreateSwapChain is hooked.
        if (!g_factoryHooked) {
            IDXGIFactory* pFactory = GetFactoryFromDevice(g_device);
            // Fallback: the D3D11CreateDevice adapter argument's parent is the factory.
            if (!pFactory && pAdapter) {
                if (SUCCEEDED(pAdapter->GetParent(IID_PPV_ARGS(&pFactory))) && pFactory)
                    Log(L"factory obtained via adapter argument");
            }
            if (pFactory) {
                InstallFactoryHooks(pFactory);
                pFactory->Release();
            } else {
                Log(L"could not obtain DXGI factory from device (GetParent walk failed)");
            }
        }
    }
    return hr;
}

static bool InstallD3D11Hook() {
    HMODULE d3d = GetModuleHandleW(L"d3d11.dll");
    if (!d3d) d3d = LoadLibraryW(L"d3d11.dll");
    if (!d3d) { Log(L"d3d11.dll not available"); return false; }
    PFN_D3D11CreateDevice target = (PFN_D3D11CreateDevice)GetProcAddress(d3d, "D3D11CreateDevice");
    if (!target) { Log(L"D3D11CreateDevice not found"); return false; }
    MH_STATUS st = MH_CreateHookApiEx(L"d3d11.dll", "D3D11CreateDevice",
        (LPVOID)hooked_D3D11CreateDevice, (LPVOID*)&g_origD3D11CreateDevice, NULL);
    if (st != MH_OK) { Log(L"D3D11CreateDevice hook failed (" + std::to_wstring((int)st) + L")"); return false; }
    if (MH_EnableHook(target) != MH_OK) { Log(L"D3D11CreateDevice enable failed"); return false; }
    Log(L"D3D11CreateDevice hook installed");
    return true;
}

// ---------------------------------------------------------------- init thread
static DWORD WINAPI InitThread(LPVOID) {
    wchar_t exePath[MAX_PATH]; GetModuleFileNameW(NULL, exePath, MAX_PATH);
    std::wstring exeDir = DirName(exePath);
    std::wstring root, cur = exeDir;
    for (int i = 0; i < 6 && !cur.empty(); ++i) {
        if (DirExists(cur + L"\\Asset")) { root = cur; break; }
        std::wstring parent = DirName(cur);
        if (parent == cur) break;
        cur = parent;
    }
    if (root.empty()) { root = exeDir; Log(L"WARNING: Asset dir not found in ancestors"); }
    g_root = root;
    g_asset = g_root + L"\\Asset";
    g_mods  = g_root + L"\\_mods";
    g_logPath = g_mods + L"\\swap.log";
    Log(L"--- xinput9_1_0 proxy attached (pid " + std::to_wstring(GetCurrentProcessId()) + L") ---");
    {
        wchar_t dllPath[MAX_PATH];
        GetModuleFileNameW((HMODULE)&InitThread, dllPath, MAX_PATH);
        Log(L"proxy dll=" + std::wstring(dllPath));
    }
    Log(L"root=" + g_root);

    LoadConfig();
    LoadPackState();
    EnumeratePacks();
    ResolveConflicts(); // only the first of any clashing packs stays active
    Log(L"enabled=" + std::wstring(g_enabled ? L"1" : L"0")
        + L" packs=" + std::to_wstring(g_packs.size()));

    if (g_enabled) {
        InitializeCriticalSection(&g_mapCS);
        g_mapCSReady = true;
        BuildRedirectMap();
        if (!InstallCreateFileHooks())
            Log(L"WARNING: MinHook hook failed - redirect disabled");
        CreateThread(NULL, 0, WorkerThread, NULL, 0, NULL);
        InstallD3D11Hook();   // hook D3D11CreateDevice -> capture swapchain -> Present detour
    }
    return 0;
}

// ---------------------------------------------------------------- dll entry
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(GetModuleHandle(NULL));
        wchar_t sysdir[MAX_PATH]; GetSystemDirectoryW(sysdir, MAX_PATH);
        g_real = LoadLibraryW((std::wstring(sysdir) + L"\\xinput9_1_0.dll").c_str());
        if (g_real) {
            g_realXGS = (PFN_XInputGetState)       GetProcAddress(g_real, "XInputGetState");
            g_realXGC = (PFN_XInputGetCapabilities)GetProcAddress(g_real, "XInputGetCapabilities");
            g_realXS  = (PFN_XInputSetState)       GetProcAddress(g_real, "XInputSetState");
        }
        CreateThread(NULL, 0, InitThread, NULL, 0, NULL);
    }
    return TRUE;
}

// Host exports: pure pass-through to the real System32\xinput9_1_0.dll.
// Lazy GetProcAddress fallback in case DllMain load raced.
extern "C" __declspec(dllexport) DWORD XInputGetState(DWORD dwUserIndex, void* pState) {
    if (!g_realXGS && g_real)
        g_realXGS = (PFN_XInputGetState)GetProcAddress(g_real, "XInputGetState");
    if (g_realXGS) return g_realXGS(dwUserIndex, pState);
    return ERROR_DEVICE_NOT_CONNECTED;
}
extern "C" __declspec(dllexport) DWORD XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, void* pCapabilities) {
    if (!g_realXGC && g_real)
        g_realXGC = (PFN_XInputGetCapabilities)GetProcAddress(g_real, "XInputGetCapabilities");
    if (g_realXGC) return g_realXGC(dwUserIndex, dwFlags, pCapabilities);
    return ERROR_DEVICE_NOT_CONNECTED;
}
extern "C" __declspec(dllexport) DWORD XInputSetState(DWORD dwUserIndex, void* pVibration) {
    if (!g_realXS && g_real)
        g_realXS = (PFN_XInputSetState)GetProcAddress(g_real, "XInputSetState");
    if (g_realXS) return g_realXS(dwUserIndex, pVibration);
    return ERROR_DEVICE_NOT_CONNECTED;
}



