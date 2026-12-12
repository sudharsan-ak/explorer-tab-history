// ==WindhawkMod==
// @id              explorer-persistent-tab-history
// @name            Explorer Persistent Tab History
// @description     Reopens closed Explorer tabs with persistent local history
// @version         0.2.0
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak
// @license         MIT
// @include         explorer.exe
// @compilerOptions -lshlwapi -lole32 -loleaut32 -lshell32 -luuid
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Persistent Tab History

Press Ctrl+Shift+T in an active File Explorer window to reopen the last
closed filesystem tab. History is saved locally and survives restarting
Explorer or Windows. The configurable history limit defaults to 100.

History file: %LOCALAPPDATA%\ExplorerTabHistory\history.json

Based on File Explorer Reopen Closed Tab by Armaninyow (MIT).
Disable the original mod before enabling this one.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- historyLimit: 100
  $name: Maximum closed tabs
  $description: Number of closed tabs retained (1 to 1000).
*/
// ==/WindhawkModSettings==

// Original implementation: Armaninyow, File Explorer Reopen Closed Tab v1.0.0.
// Adapted for Explorer Tab History on 2026-12-12; see LICENSE.
// SPDX-License-Identifier: MIT

#include <windhawk_api.h>
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <exdisp.h>
#include <vector>
#include <string>
#include <map>
#include <algorithm>
#include <mutex>
#include <atomic>
#include <cstdint>

// ---------------------------------------------------------------------------
// Globals
// ---------------------------------------------------------------------------

static HANDLE g_hPollThread    = NULL;
static std::atomic_bool g_bRunning{false};
static HHOOK  g_hKeyboardHook  = NULL;
static HANDLE g_hHookThread    = NULL;
static DWORD  g_dwHookThreadId = 0;

static std::mutex g_mutex;

// Key: HWND of the top-level browser — stable for the tab's lifetime.
// Value: last known path for that tab.
static std::map<HWND, std::wstring> g_knownTabs;

// Undo stack: back = most recently closed.
struct HistoryEntry {
    uint64_t id;
    std::wstring path;
};
static std::vector<HistoryEntry> g_closedTabStack;
static uint64_t g_nextHistoryId = 1;
static size_t g_historyLimit = 100;
static std::wstring g_historyFile;
static bool g_historyWritable = false;
static constexpr DWORD MAX_HISTORY_FILE_BYTES = 4 * 1024 * 1024;

// Restore thread — OpenAsTab runs here, not inside the keyboard hook
static HANDLE g_hRestoreThread    = NULL;
static DWORD  g_dwRestoreThreadId = 0;

// Foreground event hook — adjusts polling interval
static HWINEVENTHOOK g_hForegroundHook = NULL;
static std::atomic_bool g_bExplorerForeground{false};


// ---------------------------------------------------------------------------
// Persistent history. The JSON file is an array of folder paths, oldest first.
// Non-ASCII UTF-16 code units are escaped, including surrogate pairs, so the
// file is valid ASCII/UTF-8 JSON without lossy conversion. No folder paths are
// included in logs. All history mutation and disk I/O use g_mutex.
// ---------------------------------------------------------------------------

static size_t ReadHistoryLimit() {
    int value = Wh_GetIntSetting(L"historyLimit");
    if (value < 1) return 100;
    if (value > 1000) return 1000;
    return static_cast<size_t>(value);
}

static void TrimHistoryLocked() {
    if (g_closedTabStack.size() > g_historyLimit) {
        g_closedTabStack.erase(g_closedTabStack.begin(),
            g_closedTabStack.begin() + (g_closedTabStack.size() - g_historyLimit));
    }
}

static std::string HistoryJsonLocked() {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out = "[\n";
    for (size_t i = 0; i < g_closedTabStack.size(); ++i) {
        if (i) out += ",\n";
        out += "  \"";
        for (wchar_t c : g_closedTabStack[i].path) {
            if (c == L'\\' || c == L'"') {
                out += '\\';
                out += static_cast<char>(c);
            } else if (c >= 32 && c <= 126) {
                out += static_cast<char>(c);
            } else {
                unsigned u = static_cast<unsigned>(c);
                out += "\\u";
                for (int shift = 12; shift >= 0; shift -= 4)
                    out += hex[(u >> shift) & 15];
            }
        }
        out += '"';
    }
    out += "\n]\n";
    return out;
}

static bool ParseHistoryJson(const std::string& text,
                             std::vector<std::wstring>& paths) {
    size_t i = 0;
    auto space = [&]() {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' ||
               text[i] == '\r' || text[i] == '\n')) ++i;
    };
    auto take = [&](char c) {
        space();
        if (i >= text.size() || text[i] != c) return false;
        ++i;
        return true;
    };
    if (!take('[')) return false;
    if (take(']')) { space(); return i == text.size(); }
    do {
        if (!take('"')) return false;
        std::wstring path;
        bool closed = false;
        while (i < text.size()) {
            unsigned char c = static_cast<unsigned char>(text[i++]);
            if (c == '"') { closed = true; break; }
            if (c == '\\') {
                if (i >= text.size()) return false;
                char escaped = text[i++];
                switch (escaped) {
                    case '"': path += L'"'; break;
                    case '\\': path += L'\\'; break;
                    case '/': path += L'/'; break;
                    case 'b': path += L'\b'; break;
                    case 'f': path += L'\f'; break;
                    case 'n': path += L'\n'; break;
                    case 'r': path += L'\r'; break;
                    case 't': path += L'\t'; break;
                    case 'u': {
                        if (text.size() - i < 4) return false;
                        unsigned value = 0;
                        for (int j = 0; j < 4; ++j) {
                            char digit = text[i++];
                            int n = digit >= '0' && digit <= '9' ? digit - '0' :
                                    digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 :
                                    digit >= 'A' && digit <= 'F' ? digit - 'A' + 10 : -1;
                            if (n < 0) return false;
                            value = (value << 4) | static_cast<unsigned>(n);
                        }
                        if (value == 0) return false;
                        path += static_cast<wchar_t>(value);
                        break;
                    }
                    default: return false;
                }
            } else {
                if (c < 32 || c > 126) return false;
                path += static_cast<wchar_t>(c);
            }
            if (path.size() > 32767) return false;
        }
        if (!closed || path.empty()) return false;
        paths.push_back(std::move(path));
        if (paths.size() > 1000) return false;
        space();
        if (take(']')) { space(); return i == text.size(); }
    } while (take(','));
    return false;
}

static bool SaveHistoryLocked() {
    if (!g_historyWritable) return false;
    const std::string data = HistoryJsonLocked();
    if (data.size() > MAX_HISTORY_FILE_BYTES) return false;
    const std::wstring temp = g_historyFile + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Wh_Log(L"History: could not create temporary file (%lu)", GetLastError());
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()),
                        &written, nullptr) && written == data.size() &&
              FlushFileBuffers(file);
    CloseHandle(file);
    if (ok) {
        ok = MoveFileExW(temp.c_str(), g_historyFile.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }
    if (!ok) {
        Wh_Log(L"History: atomic save failed; keeping previous file.");
        DeleteFileW(temp.c_str());
    }
    return ok;
}

static void LoadHistoryLocked() {
    g_historyLimit = ReadHistoryLimit();
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) ||
        !local) {
        CoTaskMemFree(local);
        Wh_Log(L"History: LocalAppData unavailable; using session history.");
        return;
    }
    std::wstring dir = std::wstring(local) + L"\\ExplorerTabHistory";
    CoTaskMemFree(local);
    if (!CreateDirectoryW(dir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        Wh_Log(L"History: could not create directory; using session history.");
        return;
    }
    g_historyFile = dir + L"\\history.json";
    HANDLE file = CreateFileW(g_historyFile.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            g_historyWritable = true;
        } else {
            Wh_Log(L"History: could not read existing file; leaving it untouched.");
        }
        return;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
              size.QuadPart <= MAX_HISTORY_FILE_BYTES;
    std::string data;
    if (ok) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(file, data.data(), static_cast<DWORD>(data.size()),
                      &read, nullptr) && read == data.size();
    }
    CloseHandle(file);
    std::vector<std::wstring> paths;
    if (!ok || !ParseHistoryJson(data, paths)) {
        // Preserve the unreadable file for manual recovery rather than silently
        // replacing it with an empty history.
        Wh_Log(L"History: invalid file; keeping it untouched, using session history.");
        return;
    }
    for (auto& path : paths) {
        g_closedTabStack.push_back({g_nextHistoryId++, std::move(path)});
    }
    g_historyWritable = true;
    size_t previousSize = g_closedTabStack.size();
    TrimHistoryLocked();
    if (previousSize != g_closedTabStack.size()) SaveHistoryLocked();
    Wh_Log(L"History: loaded %u entries.", static_cast<unsigned>(g_closedTabStack.size()));
}

// ---------------------------------------------------------------------------
// COM helper — enumerate all open Explorer tabs.
// Returns a map of HWND -> current path.
// ---------------------------------------------------------------------------

struct TabInfo {
    HWND         hwnd;
    std::wstring path;
};

static std::vector<TabInfo> GetCurrentTabs(bool* valid = nullptr) {
    if (valid) *valid = false;
    std::vector<TabInfo> tabs;

    IShellWindows* pSW = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr,
                                CLSCTX_ALL, IID_PPV_ARGS(&pSW)))) {
        return tabs;
    }

    long count = 0;
    if (FAILED(pSW->get_Count(&count))) {
        pSW->Release();
        return tabs;
    }
    if (valid) *valid = true;

    for (long i = 0; i < count; i++) {
        VARIANT v;
        VariantInit(&v);
        v.vt   = VT_I4;
        v.lVal = i;

        IDispatch* pDisp = nullptr;
        if (FAILED(pSW->Item(v, &pDisp)) || !pDisp) {
            if (valid) *valid = false;
            continue;
        }

        IServiceProvider* pSP = nullptr;
        if (SUCCEEDED(pDisp->QueryInterface(IID_PPV_ARGS(&pSP)))) {
            IShellBrowser* pSB = nullptr;
            if (SUCCEEDED(pSP->QueryService(SID_STopLevelBrowser,
                                            IID_PPV_ARGS(&pSB)))) {
                // GetWindow() returns a child HWND unique per tab — use it
                // as the stable tab identity. Do NOT walk to root here, as all
                // tabs share the same root CabinetWClass HWND.
                HWND hwnd = nullptr;
                pSB->GetWindow(&hwnd);

                if (hwnd) {
                    std::wstring folderPath;
                    IShellView* pSV = nullptr;
                    if (SUCCEEDED(pSB->QueryActiveShellView(&pSV))) {
                        IFolderView* pFV = nullptr;
                        if (SUCCEEDED(pSV->QueryInterface(IID_PPV_ARGS(&pFV)))) {
                            IPersistFolder2* pPF2 = nullptr;
                            if (SUCCEEDED(pFV->GetFolder(IID_PPV_ARGS(&pPF2)))) {
                                PIDLIST_ABSOLUTE pidl = nullptr;
                                if (SUCCEEDED(pPF2->GetCurFolder(&pidl))) {
                                    wchar_t path[MAX_PATH] = {};
                                    if (SHGetPathFromIDListW(pidl, path)) {
                                        folderPath = path;
                                    }
                                    CoTaskMemFree(pidl);
                                }
                                pPF2->Release();
                            }
                            pFV->Release();
                        }
                        pSV->Release();
                    }
                    tabs.push_back({hwnd, std::move(folderPath)});
                }
                pSB->Release();
            }
            pSP->Release();
        }
        pDisp->Release();
    }

    pSW->Release();
    return tabs;
}

// ---------------------------------------------------------------------------
// Find the primary (foreground or first available) Explorer HWND.
// Returns NULL if no Explorer window is open.
// ---------------------------------------------------------------------------

static HWND GetPrimaryExplorerHwnd() {
    // Prefer the foreground window if it's Explorer
    HWND hwndFg = GetForegroundWindow();
    if (hwndFg) {
        wchar_t cls[64] = {};
        GetClassNameW(hwndFg, cls, ARRAYSIZE(cls));
        if (lstrcmpW(cls, L"CabinetWClass") == 0) {
            return hwndFg;
        }
    }

    // Otherwise find the first Explorer window
    HWND hwnd = FindWindowW(L"CabinetWClass", nullptr);
    return hwnd; // NULL if none
}

// ---------------------------------------------------------------------------
// Open a path as a new tab in the given Explorer window.
// Uses the same undocumented message the Explorer Tab Utility / AHK scripts
// use: WM_COMMAND 0xA21B opens a new tab, then we navigate it to the path.
// ---------------------------------------------------------------------------

static bool OpenAsTab(HWND hwndExplorer, const std::wstring& path) {
    HWND hwndTabStrip = FindWindowExW(hwndExplorer, nullptr,
                                      L"ShellTabWindowClass", nullptr);
    if (!hwndTabStrip) return false;

    bool valid = false;
    auto before = GetCurrentTabs(&valid);
    if (!valid) return false;
    auto existed = [&](HWND hwnd) {
        return std::any_of(before.begin(), before.end(),
                           [&](const TabInfo& t) { return t.hwnd == hwnd; });
    };

    DWORD_PTR result = 0;
    if (!SendMessageTimeoutW(hwndTabStrip, WM_COMMAND, 0xA21B, 0,
                              SMTO_ABORTIFHUNG, 1000, &result)) return false;

    HWND newTab = nullptr;
    ULONGLONG deadline = GetTickCount64() + 3000;
    while (g_bRunning && GetTickCount64() < deadline && !newTab) {
        auto after = GetCurrentTabs(&valid);
        if (valid) {
            for (const auto& t : after) {
                if (!existed(t.hwnd) && GetAncestor(t.hwnd, GA_ROOT) == hwndExplorer) {
                    if (newTab && newTab != t.hwnd) return false;
                    newTab = t.hwnd;
                }
            }
        }
        if (!newTab) Sleep(50);
    }
    if (!newTab) return false;

    IShellWindows* pSW = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr,
                                CLSCTX_ALL, IID_PPV_ARGS(&pSW)))) return false;

    bool requested = false;
    long count = 0;
    if (SUCCEEDED(pSW->get_Count(&count))) {
        for (long i = 0; i < count && !requested; ++i) {
            VARIANT index;
            VariantInit(&index);
            index.vt = VT_I4;
            index.lVal = i;
            IDispatch* disp = nullptr;
            if (FAILED(pSW->Item(index, &disp)) || !disp) continue;

            IServiceProvider* provider = nullptr;
            IShellBrowser* browser = nullptr;
            HWND hwnd = nullptr;
            if (SUCCEEDED(disp->QueryInterface(IID_PPV_ARGS(&provider)))) {
                if (SUCCEEDED(provider->QueryService(SID_STopLevelBrowser,
                                                     IID_PPV_ARGS(&browser)))) {
                    browser->GetWindow(&hwnd);
                    browser->Release();
                }
                provider->Release();
            }

            if (hwnd == newTab && GetAncestor(hwnd, GA_ROOT) == hwndExplorer) {
                IWebBrowser2* wb = nullptr;
                if (SUCCEEDED(disp->QueryInterface(IID_PPV_ARGS(&wb)))) {
                    VARIANT destination, empty;
                    VariantInit(&destination);
                    VariantInit(&empty);
                    destination.vt = VT_BSTR;
                    destination.bstrVal = SysAllocString(path.c_str());
                    if (destination.bstrVal) {
                        requested = SUCCEEDED(wb->Navigate2(
                            &destination, &empty, &empty, &empty, &empty));
                    }
                    VariantClear(&destination);
                    wb->Release();
                }
            }
            disp->Release();
        }
    }
    pSW->Release();
    if (!requested) return false;

    // Navigate2 is asynchronous. Only consume an undo entry if its intended
    // tab actually reaches the original filesystem location.
    deadline = GetTickCount64() + 4000;
    while (g_bRunning && GetTickCount64() < deadline) {
        auto after = GetCurrentTabs(&valid);
        if (valid) {
            for (const auto& t : after) {
                if (t.hwnd == newTab &&
                    CompareStringOrdinal(t.path.c_str(), -1, path.c_str(), -1,
                                         TRUE) == CSTR_EQUAL) return true;
            }
        }
        Sleep(75);
    }
    return false;
}

// ---------------------------------------------------------------------------
// Reopen one tab from the undo stack — must NOT be called from inside
// LowLevelKeyboardProc. Called from the dedicated restore thread instead.
// ---------------------------------------------------------------------------

static void ReopenLastClosedTab() {
    HistoryEntry entry;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (g_closedTabStack.empty()) return;
        entry = g_closedTabStack.back();
    }

    HWND hwndTarget = GetPrimaryExplorerHwnd();
    if (!hwndTarget || !OpenAsTab(hwndTarget, entry.path)) {
        Wh_Log(L"History: restore not confirmed; entry retained.");
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto it = std::find_if(g_closedTabStack.begin(), g_closedTabStack.end(),
            [&](const HistoryEntry& item) { return item.id == entry.id; });
        if (it != g_closedTabStack.end()) {
            g_closedTabStack.erase(it);
            SaveHistoryLocked();
        }
    }
}

// ---------------------------------------------------------------------------
// Restore thread — processes restore requests posted by the keyboard hook.
// Runs OpenAsTab (COM + SendMessage + wait loop) safely off the hook.
// ---------------------------------------------------------------------------

static DWORD WINAPI RestoreThread(LPVOID) {
    HRESULT hr = CoInitializeEx(nullptr,
                                COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
        return 1;
    }

    MSG msg;
    while (g_bRunning && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_APP) {
            ReopenLastClosedTab();
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
// Check whether an Explorer (CabinetWClass) window is in the foreground
// ---------------------------------------------------------------------------

static bool IsExplorerWindowForeground() {
    HWND hwndFg = GetForegroundWindow();
    if (!hwndFg) return false;
    wchar_t cls[64] = {};
    GetClassNameW(hwndFg, cls, ARRAYSIZE(cls));
    return lstrcmpW(cls, L"CabinetWClass") == 0;
}

// ---------------------------------------------------------------------------
// Low-level keyboard hook
// ---------------------------------------------------------------------------

static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)) {
        auto* kb = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
        if (kb->vkCode == 'T') {
            bool ctrl  = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0;
            bool alt   = (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0;
            if (ctrl && shift && !alt && IsExplorerWindowForeground()) {
                if (g_dwRestoreThreadId) {
                    PostThreadMessageW(g_dwRestoreThreadId, WM_APP, 0, 0);
                }
                return 1; // suppress keystroke
            }
        }
    }
    return CallNextHookEx(g_hKeyboardHook, nCode, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Hook thread
// ---------------------------------------------------------------------------

static void CALLBACK ForegroundEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

static DWORD WINAPI HookThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    g_hKeyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL,
                                        LowLevelKeyboardProc,
                                        GetModuleHandleW(nullptr), 0);
    if (!g_hKeyboardHook) {
        CoUninitialize();
        return 1;
    }

    // Check if Explorer is already foreground at startup
    HWND hwndFg = GetForegroundWindow();
    if (hwndFg) {
        wchar_t cls[64] = {};
        GetClassNameW(hwndFg, cls, ARRAYSIZE(cls));
        g_bExplorerForeground = (lstrcmpW(cls, L"CabinetWClass") == 0);
    }

    // Install foreground event hook on THIS thread — WINEVENT_OUTOFCONTEXT
    // requires the installing thread to pump messages, which we do here.
    g_hForegroundHook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        nullptr, ForegroundEventProc,
        0, 0, WINEVENT_OUTOFCONTEXT);

    MSG msg;
    while (g_bRunning && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_hForegroundHook) {
        UnhookWinEvent(g_hForegroundHook);
        g_hForegroundHook = nullptr;
    }
    if (g_hKeyboardHook) {
        UnhookWindowsHookEx(g_hKeyboardHook);
        g_hKeyboardHook = nullptr;
    }
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
// Poll thread — tracks tab opens/closes/navigations
// ---------------------------------------------------------------------------

// Foreground event callback — sets g_bExplorerForeground so the poll
// thread can use a slower interval while Explorer is in the background.
static void CALLBACK ForegroundEventProc(HWINEVENTHOOK, DWORD,
                                         HWND hwnd, LONG, LONG,
                                         DWORD, DWORD) {
    if (!hwnd) {
        g_bExplorerForeground = false;
        return;
    }
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    g_bExplorerForeground = (lstrcmpW(cls, L"CabinetWClass") == 0);
}

static DWORD WINAPI PollThread(LPVOID) {
    HRESULT hr = CoInitializeEx(nullptr,
                                COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
        return 1;
    }

    bool seeded = false;
    while (g_bRunning) {
        // Slower scans in the background still detect closing the final window,
        // which immediately moves focus away from Explorer.
        bool valid = false;
        auto currentVec = GetCurrentTabs(&valid);
        if (valid) {
            std::map<HWND, std::wstring> currentMap;
            for (const auto& t : currentVec) currentMap[t.hwnd] = t.path;

            std::lock_guard<std::mutex> lk(g_mutex);
            bool changed = false;
            if (seeded) {
                for (const auto& kv : g_knownTabs) {
                    if (currentMap.find(kv.first) != currentMap.end()) continue;
                    // A transient COM failure or view transition is not a closure.
                    // Keep tracking the HWND until it is really gone.
                    if (IsWindow(kv.first)) {
                        currentMap.emplace(kv);
                        continue;
                    }
                    if (!kv.second.empty()) {
                        g_closedTabStack.push_back({g_nextHistoryId++, kv.second});
                        changed = true;
                    }
                }
            }
            g_knownTabs = std::move(currentMap);
            seeded = true;
            if (changed) {
                TrimHistoryLocked();
                SaveHistoryLocked();
            }
        }
        Sleep(g_bExplorerForeground ? 750 : 1500);
    }

    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
// Windhawk entry points
// ---------------------------------------------------------------------------

BOOL WhTool_ModInit() {
    Wh_Log(L"Explorer Persistent Tab History: initialized.");

    { std::lock_guard<std::mutex> lk(g_mutex); LoadHistoryLocked(); }
    g_bRunning = true;

    g_hRestoreThread = CreateThread(nullptr, 0, RestoreThread, nullptr, 0,
                                    &g_dwRestoreThreadId);
    if (!g_hRestoreThread) {
        return FALSE;
    }

    g_hPollThread = CreateThread(nullptr, 0, PollThread, nullptr, 0, nullptr);
    if (!g_hPollThread) {
        return FALSE;
    }

    g_hHookThread = CreateThread(nullptr, 0, HookThread, nullptr, 0, &g_dwHookThreadId);
    if (!g_hHookThread) {
        return FALSE;
    }

    return TRUE;
}

void WhTool_ModUninit() {
    g_bRunning = false;

    if (g_dwHookThreadId) {
        PostThreadMessageW(g_dwHookThreadId, WM_QUIT, 0, 0);
    }
    if (g_hHookThread) {
        WaitForSingleObject(g_hHookThread, 3000);
        CloseHandle(g_hHookThread);
        g_hHookThread    = nullptr;
        g_dwHookThreadId = 0;
    }

    if (g_dwRestoreThreadId) {
        PostThreadMessageW(g_dwRestoreThreadId, WM_QUIT, 0, 0);
    }
    if (g_hRestoreThread) {
        WaitForSingleObject(g_hRestoreThread, 3000);
        CloseHandle(g_hRestoreThread);
        g_hRestoreThread    = nullptr;
        g_dwRestoreThreadId = 0;
    }

    if (g_hPollThread) {
        WaitForSingleObject(g_hPollThread, 3000);
        CloseHandle(g_hPollThread);
        g_hPollThread = nullptr;
    }
}

////////////////////////////////////////////////////////////////////////////////
// Windhawk tool mod implementation for mods which don't need to inject to other
// processes or hook other functions. Context:
// https://github.com/ramensoftware/windhawk/wiki/Mods-as-tools:-Running-mods-in-a-dedicated-process
//
// The mod will load and run in a dedicated explorer.exe process.

bool g_isToolModProcessLauncher;
HANDLE g_toolModProcessMutex;

void WINAPI EntryPoint_Hook() {
    ExitThread(0);
}

BOOL Wh_ModInit() {

    DWORD sessionId;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) &&
        sessionId == 0) {
        return FALSE;
    }

    bool isExcluded = false;
    bool isToolModProcess = false;
    bool isCurrentToolModProcess = false;
    int argc;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLine(), &argc);
    if (!argv) {
        return FALSE;
    }

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"-service") == 0 ||
            wcscmp(argv[i], L"-service-start") == 0 ||
            wcscmp(argv[i], L"-service-stop") == 0) {
            isExcluded = true;
            break;
        }
    }

    for (int i = 1; i < argc - 1; i++) {
        if (wcscmp(argv[i], L"-tool-mod") == 0) {
            isToolModProcess = true;
            if (wcscmp(argv[i + 1], WH_MOD_ID) == 0) {
                isCurrentToolModProcess = true;
            }
            break;
        }
    }

    LocalFree(argv);

    if (isExcluded) {
        return FALSE;
    }

    if (isCurrentToolModProcess) {
        g_toolModProcessMutex =
            CreateMutex(nullptr, TRUE, L"windhawk-tool-mod_" WH_MOD_ID);
        if (!g_toolModProcessMutex) {
            ExitProcess(1);
        }

        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            ExitProcess(1);
        }

        if (!WhTool_ModInit()) {
            ExitProcess(1);
        }

        IMAGE_DOS_HEADER* dosHeader =
            (IMAGE_DOS_HEADER*)GetModuleHandle(nullptr);
        IMAGE_NT_HEADERS* ntHeaders =
            (IMAGE_NT_HEADERS*)((BYTE*)dosHeader + dosHeader->e_lfanew);

        DWORD entryPointRVA = ntHeaders->OptionalHeader.AddressOfEntryPoint;
        void* entryPoint = (BYTE*)dosHeader + entryPointRVA;

        Wh_SetFunctionHook(entryPoint, (void*)EntryPoint_Hook, nullptr);
        return TRUE;
    }

    if (isToolModProcess) {
        return FALSE;
    }

    g_isToolModProcessLauncher = true;
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_isToolModProcessLauncher) {
        return;
    }

    WCHAR currentProcessPath[MAX_PATH];
    switch (GetModuleFileName(nullptr, currentProcessPath,
                              ARRAYSIZE(currentProcessPath))) {
        case 0:
        case ARRAYSIZE(currentProcessPath):
            return;
    }

    WCHAR
    commandLine[MAX_PATH + 2 +
                (sizeof(L" -tool-mod \"" WH_MOD_ID "\"") / sizeof(WCHAR)) - 1];
    swprintf_s(commandLine, L"\"%s\" -tool-mod \"%s\"", currentProcessPath,
               WH_MOD_ID);

    HMODULE kernelModule = GetModuleHandle(L"kernelbase.dll");
    if (!kernelModule) {
        kernelModule = GetModuleHandle(L"kernel32.dll");
        if (!kernelModule) {
            return;
        }
    }

    using CreateProcessInternalW_t = BOOL(WINAPI*)(
        HANDLE hUserToken, LPCWSTR lpApplicationName, LPWSTR lpCommandLine,
        LPSECURITY_ATTRIBUTES lpProcessAttributes,
        LPSECURITY_ATTRIBUTES lpThreadAttributes, WINBOOL bInheritHandles,
        DWORD dwCreationFlags, LPVOID lpEnvironment, LPCWSTR lpCurrentDirectory,
        LPSTARTUPINFOW lpStartupInfo,
        LPPROCESS_INFORMATION lpProcessInformation,
        PHANDLE hRestrictedUserToken);
    CreateProcessInternalW_t pCreateProcessInternalW =
        (CreateProcessInternalW_t)GetProcAddress(kernelModule,
                                                 "CreateProcessInternalW");
    if (!pCreateProcessInternalW) {
        return;
    }

    STARTUPINFO si{
        .cb = sizeof(STARTUPINFO),
        .dwFlags = STARTF_FORCEOFFFEEDBACK,
    };
    PROCESS_INFORMATION pi;
    if (!pCreateProcessInternalW(nullptr, currentProcessPath, commandLine,
                                 nullptr, nullptr, FALSE, NORMAL_PRIORITY_CLASS,
                                 nullptr, nullptr, &si, &pi, nullptr)) {
        return;
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

void Wh_ModSettingsChanged() {
    if (g_isToolModProcessLauncher) return;
    std::lock_guard<std::mutex> lk(g_mutex);
    g_historyLimit = ReadHistoryLimit();
    size_t before = g_closedTabStack.size();
    TrimHistoryLocked();
    if (before != g_closedTabStack.size()) SaveHistoryLocked();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) {
        return;
    }

    WhTool_ModUninit();
    ExitProcess(0);
}
