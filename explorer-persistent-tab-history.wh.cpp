// ==WindhawkMod==
// @id              explorer-persistent-tab-history
// @name            Explorer Persistent Tab History
// @description     Persistent closed-tab history, restore modes and a searchable history picker
// @version         0.4.5
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak
// @license         MIT
// @include         explorer.exe
// @compilerOptions -lshlwapi -lole32 -loleaut32 -lshell32 -luuid -lgdi32 -ladvapi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Persistent Tab History

Press Ctrl+Shift+T in an active File Explorer window to reopen the last
closed folder tab (including This PC), or enable Restore all closed tabs in Settings
to reopen the entire saved history from oldest to newest.

Press Ctrl+Shift+Y to open a compact Recently closed tabs flyout beside
Explorer. Click a folder to restore it, click its X to remove the entry,
or use Restore all to reopen the saved history and dismiss the flyout.
Clear history requires a second confirmation click.

History is saved locally and survives restarting Explorer or Windows.
By default, history retains unique folder locations, newest closure first,
and skips locations already open in the target Explorer window. Enable
Allow duplicate tabs to remember and restore individual duplicate closures.
The configurable history limit defaults to 100 entries. Settings apply
without disabling and re-enabling the mod.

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
- restoreAll: false
  $name: Restore all closed tabs
  $description: Ctrl+Shift+T reopens all saved tabs instead of just the most recently closed one.
- allowDuplicateTabs: false
  $name: Allow duplicate tabs
  $description: Save and restore each closed tab separately, even when its location is already open. Turning this off removes older duplicate history entries.
*/
// ==/WindhawkModSettings==

// Original implementation: Armaninyow, File Explorer Reopen Closed Tab v1.0.0.
// Adapted for Explorer Tab History on 2026-12-12; see LICENSE.
// SPDX-License-Identifier: MIT

#include <windhawk_api.h>
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <exdisp.h>
#include <vector>
#include <string>
#include <map>
#include <set>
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
// Native new tabs can briefly show This PC during a restore. Only track
// their real destination, not a transient default-location placeholder.
static std::set<HWND> g_restorePlaceholders;

// Undo stack: back = most recently closed.
struct HistoryEntry {
    uint64_t id;
    std::wstring path;
};
static std::vector<HistoryEntry> g_closedTabStack;
static uint64_t g_nextHistoryId = 1;
static size_t g_historyLimit = 100;
static std::atomic_bool g_restoreAll{false};
static std::atomic_bool g_allowDuplicateTabs{false};
static std::atomic_bool g_restoreAllPending{false};
static constexpr UINT MSG_RESTORE = WM_APP + 1;
static constexpr UINT MSG_HISTORY_PICKER = WM_APP + 2;
static constexpr UINT MSG_RESTORE_SELECTED = WM_APP + 3;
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

// Canonicalize only lexical spelling, without I/O or resolving junctions.
// The original display path is retained. Windows paths compare ordinally
// without case; tolerate slash variations and non-root trailing slashes.
static std::wstring LocationKey(std::wstring path) {
    for (wchar_t& c : path) if (c == L'/') c = L'\\';
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return path;
}

static bool SameLocation(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    const auto keyA = LocationKey(a), keyB = LocationKey(b);
    return CompareStringOrdinal(keyA.c_str(), -1, keyB.c_str(), -1, TRUE) == CSTR_EQUAL;
}

static void RememberClosedLocationLocked(const std::wstring& path) {
    if (path.empty()) return;
    if (!g_allowDuplicateTabs) {
        // One entry per location, most recently closed last. Removing the old ID
        // also prevents a stale picker click from acting on the new closure.
        g_closedTabStack.erase(std::remove_if(g_closedTabStack.begin(), g_closedTabStack.end(),
            [&](const HistoryEntry& item) { return SameLocation(item.path, path); }),
            g_closedTabStack.end());
    }
    g_closedTabStack.push_back({g_nextHistoryId++, path});
}

// Preserve existing IDs and the newest occurrence so an open picker never
// accidentally operates on another row when switching to unique mode.
static void RemoveDuplicateHistoryLocked() {
    std::vector<HistoryEntry> newestFirst;
    for (auto it=g_closedTabStack.rbegin(); it!=g_closedTabStack.rend(); ++it) {
        if (!std::any_of(newestFirst.begin(),newestFirst.end(),
            [&](const HistoryEntry& other){return SameLocation(it->path,other.path);}))
            newestFirst.push_back(*it);
    }
    std::reverse(newestFirst.begin(),newestFirst.end());
    g_closedTabStack=std::move(newestFirst);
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

// Windhawk's tool process may not receive every settings-change callback.
// Re-read the supported settings API from our existing worker threads. Only
// mutate history and write the file when a setting actually changes.
static void ApplySettingsLocked(size_t limit, bool restoreAll, bool allowDuplicates) {
    const bool previousDuplicates = g_allowDuplicateTabs.load();
    if (g_historyLimit == limit && g_restoreAll.load() == restoreAll &&
        previousDuplicates == allowDuplicates) return;

    g_historyLimit = limit;
    g_restoreAll = restoreAll;
    g_allowDuplicateTabs = allowDuplicates;

    size_t before = g_closedTabStack.size();
    if (previousDuplicates && !allowDuplicates) RemoveDuplicateHistoryLocked();
    TrimHistoryLocked();
    if (before != g_closedTabStack.size()) SaveHistoryLocked();
    Wh_Log(L"Settings applied: history limit=%u, restore all=%d, duplicates=%d",
        static_cast<unsigned>(g_historyLimit), restoreAll ? 1 : 0, allowDuplicates ? 1 : 0);
}

static void RefreshSettings() {
    std::lock_guard<std::mutex> lk(g_mutex);
    const size_t limit = ReadHistoryLimit();
    const bool restoreAll = Wh_GetIntSetting(L"restoreAll") != 0;
    const bool allowDuplicates = Wh_GetIntSetting(L"allowDuplicateTabs") != 0;
    ApplySettingsLocked(limit, restoreAll, allowDuplicates);
}

static void LoadHistoryLocked() {
    g_historyLimit = ReadHistoryLimit();
    g_restoreAll = Wh_GetIntSetting(L"restoreAll") != 0;
    g_allowDuplicateTabs = Wh_GetIntSetting(L"allowDuplicateTabs") != 0;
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
    // Load each closure or deduplicate older occurrences depending on the
    // saved setting. Preserve chronological order of the retained entries.
    for (const auto& path : paths) RememberClosedLocationLocked(path);
    g_historyWritable = true;
    TrimHistoryLocked();
    if (paths.size() != g_closedTabStack.size()) SaveHistoryLocked();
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

// This PC is a virtual Shell folder, not a drive-backed path. Persist a
// stable identifier in the existing paths-only history format.
static constexpr wchar_t THIS_PC_PATH[] = L"shell:MyComputerFolder";
static bool IsThisPCPath(const std::wstring& path) {
    return path == THIS_PC_PATH;
}
static bool IsThisPCFolder(PCIDLIST_ABSOLUTE pidl) {
    PIDLIST_ABSOLUTE computer = nullptr;
    HRESULT hr = SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, &computer);
    bool equal = SUCCEEDED(hr) && computer && ILIsEqual(pidl, computer);
    CoTaskMemFree(computer);
    if (equal) return true;
    // Some Shell view implementations expose an equivalent parsing PIDL.
    PWSTR parsing = nullptr;
    if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &parsing)) && parsing) {
        equal = CompareStringOrdinal(parsing, -1,
            L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}", -1, TRUE) == CSTR_EQUAL;
    }
    CoTaskMemFree(parsing);
    return equal;
}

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
                                    } else if (pidl && IsThisPCFolder(pidl)) {
                                        folderPath = THIS_PC_PATH;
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
    // A location already open in this Explorer window needs no extra tab.
    // Do not skip tabs in other Explorer windows.
    if (!g_allowDuplicateTabs) {
        for (const auto& t : before) {
            if (GetAncestor(t.hwnd, GA_ROOT) == hwndExplorer && SameLocation(t.path, path))
                return true;
        }
    }
    auto existed = [&](HWND hwnd) {
        return std::any_of(before.begin(), before.end(),
                           [&](const TabInfo& t) { return t.hwnd == hwnd; });
    };

    DWORD_PTR result = 0;
    if (!SendMessageTimeoutW(hwndTabStrip, WM_COMMAND, 0xA21B, 0,
                              SMTO_ABORTIFHUNG, 1000, &result)) return false;

    HWND newTab = nullptr;
    std::wstring observedPath;
    ULONGLONG deadline = GetTickCount64() + 3000;
    while (g_bRunning && GetTickCount64() < deadline && !newTab) {
        auto after = GetCurrentTabs(&valid);
        if (valid) {
            for (const auto& t : after) {
                if (!existed(t.hwnd) && GetAncestor(t.hwnd, GA_ROOT) == hwndExplorer) {
                    if (newTab && newTab != t.hwnd) return false;
                    newTab = t.hwnd;
                    observedPath = t.path;
                }
            }
        }
        if (!newTab) Sleep(50);
    }
    if (!newTab) return false;
    // If the new tab is already at the destination, no navigation is needed.
    if (SameLocation(path, observedPath)) return true;
    // A default This PC view is only a temporary step in restoring another
    // location. Never add that placeholder to closed history if it vanishes.
    if (!IsThisPCPath(path) && (observedPath.empty() || IsThisPCPath(observedPath))) {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_restorePlaceholders.insert(newTab);
    }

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
                }
                provider->Release();
            }

            if (hwnd == newTab && GetAncestor(hwnd, GA_ROOT) == hwndExplorer) {
                if (IsThisPCPath(path) && browser) {
                    PIDLIST_ABSOLUTE computer = nullptr;
                    if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, &computer)) && computer) {
                        requested = SUCCEEDED(browser->BrowseObject(computer, SBSP_ABSOLUTE | SBSP_SAMEBROWSER));
                    }
                    CoTaskMemFree(computer);
                }
                IWebBrowser2* wb = nullptr;
                if (!requested && SUCCEEDED(disp->QueryInterface(IID_PPV_ARGS(&wb)))) {
                    VARIANT destination, empty;
                    VariantInit(&destination);
                    VariantInit(&empty);
                    destination.vt = VT_BSTR;
                    destination.bstrVal = SysAllocString(IsThisPCPath(path)
                        ? L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}" : path.c_str());
                    if (destination.bstrVal) {
                        requested = SUCCEEDED(wb->Navigate2(
                            &destination, &empty, &empty, &empty, &empty));
                    }
                    VariantClear(&destination);
                    wb->Release();
                }
            }
            if (browser) browser->Release();
            disp->Release();
        }
    }
    pSW->Release();
    if (!requested) return false;

    // Navigate2 is asynchronous. Only consume an undo entry if its intended
    // tab actually reaches the original filesystem or supported Shell location.
    deadline = GetTickCount64() + 4000;
    while (g_bRunning && GetTickCount64() < deadline) {
        auto after = GetCurrentTabs(&valid);
        if (valid) {
            for (const auto& t : after) {
                if (t.hwnd == newTab && SameLocation(t.path, path)) return true;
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

static bool RestoreHistoryEntry(uint64_t id, HWND target) {
    HistoryEntry entry;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto it = std::find_if(g_closedTabStack.begin(), g_closedTabStack.end(),
            [&](const HistoryEntry& item) { return item.id == id; });
        if (it == g_closedTabStack.end()) return true; // already consumed or trimmed
        entry = *it;
    }
    if (!target || !IsWindow(target) || !OpenAsTab(target, entry.path)) {
        Wh_Log(L"History: restore not confirmed; entry retained.");
        return false;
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
    return true;
}

static void RestoreRequestedTabs(HWND target, bool all) {
    std::vector<uint64_t> ids;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (g_closedTabStack.empty()) return;
        if (all) {
            // Snapshot the batch oldest-first. A closure that occurs during
            // restoration stays in history for the next request.
            for (const auto& entry : g_closedTabStack) ids.push_back(entry.id);
        } else {
            ids.push_back(g_closedTabStack.back().id);
        }
    }
    for (uint64_t id : ids) {
        if (!g_bRunning || !IsWindow(target)) break;
        // Stop on an unconfirmed restoration rather than risk a series of
        // blank tabs. Failed and not-yet-restored entries remain available.
        if (!RestoreHistoryEntry(id, target)) break;
    }
}

// ---------------------------------------------------------------------------
// Recently closed tabs picker. Native tool window owned by the Explorer
// window that invoked it; all controls run on the existing restore thread.
// ---------------------------------------------------------------------------

static constexpr wchar_t PICKER_CLASS[] = L"ExplorerPersistentTabHistoryPicker";
static constexpr int ID_SEARCH = 101;
static constexpr int ID_LIST = 102;
static constexpr int ID_CLEAR = 103;
static constexpr int ID_RESTORE_ALL = 104;
static HWND g_pickerWindow = nullptr;
static HWND g_pickerTarget = nullptr;
static HWND g_pickerSearch = nullptr;
static HWND g_pickerList = nullptr;
static HWND g_pickerStatus = nullptr;
static HWND g_pickerClear = nullptr;
static HWND g_pickerRestoreAll = nullptr;
static HWND g_pickerClose = nullptr;
static UINT g_pickerDpi = 96;
static HFONT g_pickerFont = nullptr;
static HFONT g_pickerSmallFont = nullptr;
static HFONT g_pickerTitleFont = nullptr;
static HICON g_folderIcon = nullptr;
static HBRUSH g_pickerBgBrush = nullptr;
static HBRUSH g_pickerSearchBrush = nullptr;
static WNDPROC g_pickerListOriginal = nullptr;
static std::vector<HistoryEntry> g_pickerRows;
static uint64_t g_selectedHistoryId = 0;
static HWND g_selectedTarget = nullptr;
static bool g_confirmClear = false;
static int g_hoverRow = -1;
static uint64_t g_pressedId = 0;
static bool g_pressedRemove = false;
static bool g_hoverRemove = false;
static COLORREF g_bg, g_text, g_muted, g_border, g_hover, g_selected, g_searchBg;
static COLORREF g_accent, g_selectedText;

static int PickerPx(int value) {
    return MulDiv(value, static_cast<int>(g_pickerDpi), 96);
}
static int Positive(int value) { return value > 0 ? value : 1; }

static void LoadPickerTheme() {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast),
        &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
    if (high) {
        g_bg = g_searchBg = GetSysColor(COLOR_WINDOW);
        g_text = g_muted = GetSysColor(COLOR_WINDOWTEXT);
        g_border = GetSysColor(COLOR_WINDOWTEXT);
        g_hover = g_bg;
        g_selected = g_accent = GetSysColor(COLOR_HIGHLIGHT);
        g_selectedText = GetSysColor(COLOR_HIGHLIGHTTEXT);
    } else if (light) {
        g_bg = RGB(255,255,255); g_text = RGB(30,30,31);
        g_muted = RGB(93,96,101); g_border = RGB(218,220,224);
        g_hover = RGB(245,246,248); g_selected = RGB(232,241,252);
        g_searchBg = RGB(247,248,250); g_accent = RGB(0,94,177);
        g_selectedText = g_text;
    } else {
        g_bg = RGB(32,32,34); g_text = RGB(242,242,244);
        g_muted = RGB(178,180,184); g_border = RGB(74,74,77);
        g_hover = RGB(43,43,47); g_selected = RGB(52,65,82);
        g_searchBg = RGB(42,42,45); g_accent = RGB(116,191,255);
        g_selectedText = g_text;
    }
}
static HFONT MakePickerFont(int size, int weight) {
    LOGFONTW font{};
    font.lfHeight = -PickerPx(size);
    font.lfWeight = weight;
    lstrcpynW(font.lfFaceName, L"Segoe UI", LF_FACESIZE);
    return CreateFontIndirectW(&font);
}
static void FillPickerRect(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    if (brush) { FillRect(dc, &rect, brush); DeleteObject(brush); }
}
static void RoundPickerRect(HDC dc, RECT rect, COLORREF fill, COLORREF line, int radius) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, line);
    if (brush && pen) {
        HGDIOBJ oldBrush = SelectObject(dc, brush);
        HGDIOBJ oldPen = SelectObject(dc, pen);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
    }
    if (pen) DeleteObject(pen);
    if (brush) DeleteObject(brush);
}
static void PickerText(HDC dc, const std::wstring& text, RECT rect,
                       HFONT font, COLORREF color, UINT flags) {
    HGDIOBJ old = SelectObject(dc, font ? reinterpret_cast<HGDIOBJ>(font) :
                               GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect,
              flags | DT_NOPREFIX);
    SelectObject(dc, old);
}
static void DrawPickerX(HDC dc, RECT rect, COLORREF color) {
    int x = (rect.left + rect.right) / 2;
    int y = (rect.top + rect.bottom) / 2;
    int d = PickerPx(4);
    HPEN pen = CreatePen(PS_SOLID, PickerPx(1), color);
    if (!pen) return;
    HGDIOBJ old = SelectObject(dc, pen);
    MoveToEx(dc, x-d, y-d, nullptr); LineTo(dc, x+d+1, y+d+1);
    MoveToEx(dc, x+d, y-d, nullptr); LineTo(dc, x-d-1, y+d+1);
    SelectObject(dc, old); DeleteObject(pen);
}

static std::wstring FolderName(const std::wstring& path) {
    if (IsThisPCPath(path)) return L"This PC";
    size_t end = path.size();
    while (end > 3 && (path[end-1] == L'\\' || path[end-1] == L'/')) --end;
    if (end <= 3) return path;
    size_t separator = path.find_last_of(L"\\/", end-1);
    if (separator == std::wstring::npos || separator + 1 >= end) return path;
    return path.substr(separator+1, end-separator-1);
}

static void LayoutPicker(HWND hwnd) {
    if (!g_pickerSearch || !g_pickerList || !g_pickerStatus ||
        !g_pickerClear || !g_pickerRestoreAll || !g_pickerClose) return;
    RECT rect{}; GetClientRect(hwnd, &rect);
    int p = PickerPx(12), width = rect.right, height = rect.bottom;
    int header = PickerPx(42), searchH = PickerPx(32);
    int footer = height - PickerPx(42);
    int closeW = PickerPx(30), clearW = PickerPx(116), restoreW = PickerPx(112);
    MoveWindow(g_pickerClose, width-p-closeW, PickerPx(6), closeW, PickerPx(28), TRUE);
    MoveWindow(g_pickerClear, width-p-closeW-clearW-PickerPx(4), PickerPx(6),
               clearW, PickerPx(28), TRUE);
    MoveWindow(g_pickerSearch, p+PickerPx(28), header+PickerPx(7),
               Positive(width-2*p-PickerPx(36)), PickerPx(22), TRUE);
    int listTop = header+searchH+PickerPx(10);
    MoveWindow(g_pickerList, p, listTop, Positive(width-2*p),
               Positive(footer-listTop-PickerPx(4)), TRUE);
    MoveWindow(g_pickerStatus, p, footer+PickerPx(12),
               Positive(width-2*p-restoreW-PickerPx(8)), PickerPx(22), TRUE);
    MoveWindow(g_pickerRestoreAll, width-p-restoreW, footer+PickerPx(5),
               restoreW, PickerPx(30), TRUE);
    InvalidateRect(hwnd, nullptr, TRUE);
}

static void PopulatePicker() {
    if (!g_pickerList || !g_pickerSearch) return;
    int length = GetWindowTextLengthW(g_pickerSearch);
    std::vector<wchar_t> filter(static_cast<size_t>(length)+1,L'\0');
    GetWindowTextW(g_pickerSearch, filter.data(), length+1);
    std::vector<HistoryEntry> entries;
    size_t limit;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        entries = g_closedTabStack;
        limit = g_historyLimit;
    }
    SendMessageW(g_pickerList, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_pickerList, LB_RESETCONTENT, 0, 0);
    g_pickerRows.clear();
    g_hoverRow = -1;
    g_pressedId = 0;
    g_hoverRemove = false;
    for (auto it=entries.rbegin(); it!=entries.rend(); ++it) {
        if (length && !StrStrIW(it->path.c_str(), filter.data()) &&
            !StrStrIW(FolderName(it->path).c_str(), filter.data())) continue;
        g_pickerRows.push_back(*it);
        LRESULT row = SendMessageW(g_pickerList, LB_ADDSTRING, 0,
                                   reinterpret_cast<LPARAM>(it->path.c_str()));
        if (row < 0) g_pickerRows.pop_back();
    }
    if (!g_pickerRows.empty()) SendMessageW(g_pickerList, LB_SETCURSEL, 0, 0);
    SendMessageW(g_pickerList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_pickerList, nullptr, TRUE);
    std::wstring status;
    if (length) status = std::to_wstring(g_pickerRows.size()) + L" of ";
    status += std::to_wstring(entries.size()) + (entries.size()==1 ? L" closed tab" : L" closed tabs");
    status += L"  \u00b7  limit " + std::to_wstring(limit);
    SetWindowTextW(g_pickerStatus, status.c_str());
    RedrawWindow(g_pickerStatus, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    EnableWindow(g_pickerClear, !entries.empty());
    EnableWindow(g_pickerRestoreAll, !entries.empty());
    g_confirmClear = false;
    SetWindowTextW(g_pickerClear, L"Clear history");
}

// A failed disk update rolls back the deletion, so the UI never reports an
// entry removed when it is still present in a writable persistent file.
static bool DeleteHistory(bool all, uint64_t id, bool& sessionOnly) {
    std::lock_guard<std::mutex> lk(g_mutex);
    auto before = g_closedTabStack;
    if (all) g_closedTabStack.clear();
    else {
        auto it = std::find_if(g_closedTabStack.begin(), g_closedTabStack.end(),
            [&](const HistoryEntry& entry) { return entry.id == id; });
        if (it == g_closedTabStack.end()) return true;
        g_closedTabStack.erase(it);
    }
    sessionOnly = !g_historyWritable;
    if (g_historyWritable && !SaveHistoryLocked()) {
        g_closedTabStack = std::move(before);
        return false;
    }
    return true;
}
static void FitPickerHeightToHistory() {
    if (!g_pickerWindow) return;
    size_t rows;
    { std::lock_guard<std::mutex> lk(g_mutex); rows=g_closedTabStack.size(); }
    if (rows<1) rows=1;
    if (rows>6) rows=6;
    RECT window{}; GetWindowRect(g_pickerWindow,&window);
    MONITORINFO monitor{}; monitor.cbSize=sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(g_pickerWindow,MONITOR_DEFAULTTONEAREST),&monitor)) return;
    int width=window.right-window.left;
    int height=PickerPx(130+static_cast<int>(rows)*48);
    int workHeight=monitor.rcWork.bottom-monitor.rcWork.top;
    if (height>workHeight) height=workHeight;
    int top=window.top;
    if (top+height>monitor.rcWork.bottom) top=monitor.rcWork.bottom-height;
    if (top<monitor.rcWork.top) top=monitor.rcWork.top;
    if (height==window.bottom-window.top && top==window.top) return;
    SetWindowPos(g_pickerWindow,nullptr,window.left,top,width,height,SWP_NOZORDER|SWP_NOACTIVATE);
    HRGN region=CreateRoundRectRgn(0,0,width+1,height+1,PickerPx(14),PickerPx(14));
    if(region && !SetWindowRgn(g_pickerWindow,region,TRUE)) DeleteObject(region);
}

static void RemovePickerHistory(bool all, uint64_t id) {
    bool sessionOnly = false;
    bool ok = DeleteHistory(all, id, sessionOnly);
    PopulatePicker();
    if (ok) FitPickerHeightToHistory();
    if (!ok) SetWindowTextW(g_pickerStatus,L"Could not save changes. History retained.");
    else if (sessionOnly) SetWindowTextW(g_pickerStatus,L"Session history updated; disk unavailable.");
}

static void OpenPickerEntry(HWND hwnd, uint64_t id) {
    if (!hwnd || !id) return;
    g_selectedHistoryId = id;
    g_selectedTarget = g_pickerTarget;
    DestroyWindow(hwnd);
    PostThreadMessageW(GetCurrentThreadId(), MSG_RESTORE_SELECTED, 0, 0);
}
static void OpenPickerSelection(HWND hwnd) {
    if (!g_pickerList || !hwnd) return;
    LRESULT selected = SendMessageW(g_pickerList, LB_GETCURSEL, 0, 0);
    if (selected < 0 || static_cast<size_t>(selected) >= g_pickerRows.size()) return;
    OpenPickerEntry(hwnd, g_pickerRows[static_cast<size_t>(selected)].id);
}
static void RestoreAllFromPicker(HWND hwnd) {
    HWND target = g_pickerTarget;
    if (!target || !IsWindow(target)) { DestroyWindow(hwnd); return; }
    if (g_restoreAllPending.exchange(true)) { DestroyWindow(hwnd); return; }
    // Dismiss the flyout before any new tabs are created. This command is
    // always bulk restore, independent of the Ctrl+Shift+T setting.
    DestroyWindow(hwnd);
    if (!PostThreadMessageW(GetCurrentThreadId(), MSG_RESTORE, 1,
                             reinterpret_cast<LPARAM>(target)))
        g_restoreAllPending = false;
}

struct PickerHit {
    int row = -1;
    uint64_t id = 0;
    bool remove = false;
};

static PickerHit HitTestPicker(HWND hwnd, LPARAM lParam) {
    POINT point{static_cast<short>(LOWORD(lParam)),
                static_cast<short>(HIWORD(lParam))};
    RECT client{};
    GetClientRect(hwnd,&client);
    if (!PtInRect(&client,point)) return {};
    // Use the same actual item rectangles that the owner-drawn list uses.
    // LB_ITEMFROMPOINT returns a nearest item even outside its true bounds
    // and can disagree with the visually drawn rows after scrolling.
    LRESULT top = SendMessageW(hwnd,LB_GETTOPINDEX,0,0);
    if (top < 0) return {};
    for (size_t row=static_cast<size_t>(top);row<g_pickerRows.size();++row) {
        RECT rect{};
        if (SendMessageW(hwnd,LB_GETITEMRECT,row,reinterpret_cast<LPARAM>(&rect)) == LB_ERR)
            break;
        if (rect.top >= client.bottom) break;
        if (!PtInRect(&rect,point)) continue;
        RECT remove{rect.right-PickerPx(38),rect.top,rect.right,rect.bottom};
        return {static_cast<int>(row),g_pickerRows[row].id,PtInRect(&remove,point)!=FALSE};
    }
    return {};
}

static LRESULT CALLBACK PickerListProc(HWND hwnd,UINT msg,WPARAM wParam,LPARAM lParam) {
    switch(msg) {
        case WM_PAINT: {
            LRESULT result=CallWindowProcW(g_pickerListOriginal,hwnd,msg,wParam,lParam);
            if(g_pickerRows.empty()) {
                HDC dc=GetDC(hwnd);
                if(dc) {
                    RECT rect{}; GetClientRect(hwnd,&rect);
                    FillPickerRect(dc,rect,g_bg);
                    bool filtered=g_pickerSearch && GetWindowTextLengthW(g_pickerSearch)>0;
                    PickerText(dc,filtered?L"No matching folders":L"No recently closed tabs",
                               rect,g_pickerFont,g_muted,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
                    ReleaseDC(hwnd,dc);
                }
            }
            return result;
        }
        case WM_MOUSEMOVE: {
            PickerHit hit=HitTestPicker(hwnd,lParam);
            int row=hit.row;
            bool remove=hit.remove;
            if (row!=g_hoverRow || remove!=g_hoverRemove) {
                g_hoverRow=row; g_hoverRemove=remove; InvalidateRect(hwnd,nullptr,FALSE);
            }
            TRACKMOUSEEVENT event{sizeof(event),TME_LEAVE,hwnd,0};
            TrackMouseEvent(&event);
            break;
        }
        case WM_MOUSELEAVE:
            g_hoverRow=-1; g_hoverRemove=false; InvalidateRect(hwnd,nullptr,FALSE);
            break;
        case WM_LBUTTONDOWN: {
            PickerHit hit=HitTestPicker(hwnd,lParam);
            if(hit.id) {
                // Pin the actual clicked entry ID before focus/selection can
                // scroll the list or change its selected row.
                g_pressedId=hit.id;
                g_pressedRemove=hit.remove;
                if(!hit.remove) {
                    SetFocus(hwnd);
                    SendMessageW(hwnd,LB_SETCURSEL,hit.row,0);
                }
                SetCapture(hwnd);
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }
            break;
        }
        case WM_LBUTTONUP:
            if(g_pressedId) {
                const uint64_t pressed=g_pressedId;
                const bool remove=g_pressedRemove;
                const PickerHit hit=HitTestPicker(hwnd,lParam);
                g_pressedId=0;
                if(GetCapture()==hwnd) ReleaseCapture();
                // If content or scroll position changed mid-click, do nothing.
                // Never act on a different entry or on the selected row.
                if(pressed==hit.id && remove==hit.remove) {
                    if(remove) RemovePickerHistory(false,pressed);
                    else OpenPickerEntry(g_pickerWindow,pressed);
                }
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            g_pressedId=0; break;
        case WM_KEYDOWN:
            if(wParam==VK_DELETE) {
                LRESULT selected=SendMessageW(hwnd,LB_GETCURSEL,0,0);
                if(selected>=0 && static_cast<size_t>(selected)<g_pickerRows.size())
                    RemovePickerHistory(false,g_pickerRows[selected].id);
                return 0;
            }
            break;
    }
    return CallWindowProcW(g_pickerListOriginal,hwnd,msg,wParam,lParam);
}

static void DrawPickerRow(const DRAWITEMSTRUCT& item) {
    if(item.itemID==static_cast<UINT>(-1) || item.itemID>=g_pickerRows.size()) return;
    const auto& entry=g_pickerRows[item.itemID];
    RECT r=item.rcItem;
    FillPickerRect(item.hDC,r,g_bg);
    bool selected=(item.itemState&ODS_SELECTED)!=0;
    bool hover=static_cast<int>(item.itemID)==g_hoverRow;
    RECT tile=r; tile.top+=PickerPx(1); tile.bottom-=PickerPx(1); tile.right-=PickerPx(1);
    if(selected || hover) {
        COLORREF fill=selected?g_selected:g_hover;
        RoundPickerRect(item.hDC,tile,fill,fill,PickerPx(10));
    }
    int icon=PickerPx(24);
    if(g_folderIcon) DrawIconEx(item.hDC,r.left+PickerPx(9),
        (r.top+r.bottom-icon)/2,g_folderIcon,icon,icon,0,nullptr,DI_NORMAL);
    RECT title{r.left+PickerPx(42),r.top+PickerPx(7),r.right-PickerPx(42),r.top+PickerPx(27)};
    RECT path{title.left,r.top+PickerPx(28),title.right,r.bottom-PickerPx(5)};
    PickerText(item.hDC,FolderName(entry.path),title,g_pickerFont,
               selected?g_selectedText:g_text,DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
    PickerText(item.hDC,IsThisPCPath(entry.path) ? std::wstring(L"File Explorer location") : entry.path,path,g_pickerSmallFont,
               selected?g_selectedText:g_muted,DT_SINGLELINE|DT_PATH_ELLIPSIS|DT_VCENTER);
    RECT remove{r.right-PickerPx(36),r.top+PickerPx(10),r.right-PickerPx(4),r.bottom-PickerPx(10)};
    if(hover && g_hoverRemove)
        RoundPickerRect(item.hDC,remove,g_bg,g_border,PickerPx(8));
    DrawPickerX(item.hDC,remove,selected?g_selectedText:g_muted);
    if((item.itemState&ODS_FOCUS) && GetFocus()==g_pickerList) {
        RECT focus=tile; InflateRect(&focus,-PickerPx(2),-PickerPx(2));
        DrawFocusRect(item.hDC,&focus);
    }
}

static void DrawPickerButton(const DRAWITEMSTRUCT& item) {
    RECT r=item.rcItem;
    bool disabled=(item.itemState&ODS_DISABLED)!=0;
    bool pressed=(item.itemState&ODS_SELECTED)!=0;
    bool active=item.CtlID==ID_RESTORE_ALL && !disabled;
    COLORREF fill=pressed?g_hover:g_bg;
    COLORREF line=active?g_border:fill;
    if(item.CtlID==ID_CLEAR && g_confirmClear) line=g_accent;
    FillPickerRect(item.hDC,r,g_bg);
    RoundPickerRect(item.hDC,r,fill,line,PickerPx(8));
    if(item.CtlID==IDCANCEL) DrawPickerX(item.hDC,r,g_muted);
    else {
        wchar_t text[128]{}; GetWindowTextW(item.hwndItem,text,ARRAYSIZE(text));
        PickerText(item.hDC,text,r,g_pickerSmallFont,
                   disabled?g_muted:(active?g_accent:g_text),
                   DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    }
    if(item.itemState&ODS_FOCUS) { InflateRect(&r,-2,-2); DrawFocusRect(item.hDC,&r); }
}

static LRESULT CALLBACK PickerWndProc(HWND hwnd,UINT msg,WPARAM wParam,LPARAM lParam) {
    switch(msg) {
        case WM_CREATE: {
            HINSTANCE instance=GetModuleHandleW(nullptr);
            g_pickerBgBrush=CreateSolidBrush(g_bg);
            g_pickerSearchBrush=CreateSolidBrush(g_searchBg);
            g_pickerFont=MakePickerFont(14,FW_SEMIBOLD);
            g_pickerSmallFont=MakePickerFont(12,FW_NORMAL);
            g_pickerTitleFont=MakePickerFont(17,FW_SEMIBOLD);
            SHFILEINFOW info{};
            if(SHGetFileInfoW(L"Folder",FILE_ATTRIBUTE_DIRECTORY,&info,sizeof(info),
                              SHGFI_USEFILEATTRIBUTES|SHGFI_ICON|SHGFI_SMALLICON))
                g_folderIcon=info.hIcon;
            auto add=[&](const wchar_t* cls,const wchar_t* label,DWORD style,int id)->HWND{
                return CreateWindowExW(0,cls,label,WS_CHILD|WS_VISIBLE|style,
                    0,0,1,1,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance,nullptr);
            };
            g_pickerClear=add(L"BUTTON",L"Clear history",WS_TABSTOP|BS_OWNERDRAW,ID_CLEAR);
            g_pickerClose=add(L"BUTTON",L"Close",WS_TABSTOP|BS_OWNERDRAW,IDCANCEL);
            g_pickerSearch=add(L"EDIT",L"",WS_TABSTOP|ES_AUTOHSCROLL,ID_SEARCH);
            g_pickerList=add(L"LISTBOX",L"",WS_TABSTOP|WS_VSCROLL|LBS_NOTIFY|
                             LBS_NOINTEGRALHEIGHT|LBS_OWNERDRAWFIXED|LBS_HASSTRINGS,ID_LIST);
            g_pickerStatus=add(L"STATIC",L"",SS_LEFT|SS_ENDELLIPSIS,0);
            g_pickerRestoreAll=add(L"BUTTON",L"Restore all",WS_TABSTOP|BS_OWNERDRAW,ID_RESTORE_ALL);
            if(!g_pickerSearch||!g_pickerList||!g_pickerStatus||!g_pickerClear||
               !g_pickerRestoreAll||!g_pickerClose) return -1;
            g_pickerListOriginal=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                g_pickerList,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(PickerListProc)));
            if(!g_pickerListOriginal) return -1;
            SendMessageW(g_pickerSearch,0x1501,TRUE,reinterpret_cast<LPARAM>(L"Search closed folders..."));
            SendMessageW(g_pickerSearch,WM_SETFONT,reinterpret_cast<WPARAM>(g_pickerSmallFont),TRUE);
            SendMessageW(g_pickerStatus,WM_SETFONT,reinterpret_cast<WPARAM>(g_pickerSmallFont),TRUE);
            SendMessageW(g_pickerList,LB_SETITEMHEIGHT,0,PickerPx(48));
            return 0;
        }
        case WM_SIZE: LayoutPicker(hwnd); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{}; HDC dc=BeginPaint(hwnd,&ps);
            RECT r{}; GetClientRect(hwnd,&r);
            FillPickerRect(dc,r,g_bg);
            RoundPickerRect(dc,r,g_bg,g_border,PickerPx(14));
            RECT title{PickerPx(12),PickerPx(5),r.right-PickerPx(170),PickerPx(37)};
            PickerText(dc,L"Recently closed",title,g_pickerTitleFont,g_text,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
            RECT search{PickerPx(12),PickerPx(42),r.right-PickerPx(12),PickerPx(74)};
            RoundPickerRect(dc,search,g_searchBg,g_border,PickerPx(8));
            int x=PickerPx(24),y=PickerPx(57),d=PickerPx(4);
            HPEN pen=CreatePen(PS_SOLID,PickerPx(1),g_muted);
            if(pen) {
                HGDIOBJ oldPen=SelectObject(dc,pen);
                HGDIOBJ oldBrush=SelectObject(dc,GetStockObject(NULL_BRUSH));
                Ellipse(dc,x-d,y-d,x+d+1,y+d+1);
                MoveToEx(dc,x+d,y+d,nullptr); LineTo(dc,x+d+PickerPx(4),y+d+PickerPx(4));
                SelectObject(dc,oldBrush); SelectObject(dc,oldPen); DeleteObject(pen);
            }
            RECT divider{PickerPx(12),r.bottom-PickerPx(42),r.right-PickerPx(12),r.bottom-PickerPx(42)+1};
            FillPickerRect(dc,divider,g_border);
            EndPaint(hwnd,&ps); return 0;
        }
        case WM_MEASUREITEM: {
            auto* item=reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if(item->CtlID==ID_LIST) { item->itemHeight=PickerPx(48); return TRUE; }
            break;
        }
        case WM_DRAWITEM: {
            auto* item=reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if(item->CtlID==ID_LIST) { DrawPickerRow(*item); return TRUE; }
            if(item->CtlType==ODT_BUTTON) { DrawPickerButton(*item); return TRUE; }
            break;
        }
        case WM_CTLCOLOREDIT:
            SetTextColor(reinterpret_cast<HDC>(wParam),g_text);
            SetBkColor(reinterpret_cast<HDC>(wParam),g_searchBg);
            return reinterpret_cast<LRESULT>(g_pickerSearchBrush);
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORLISTBOX:
            SetTextColor(reinterpret_cast<HDC>(wParam),g_muted);
            SetBkColor(reinterpret_cast<HDC>(wParam),g_bg);
            return reinterpret_cast<LRESULT>(g_pickerBgBrush);
        case WM_COMMAND:
            if(LOWORD(wParam)==ID_SEARCH && HIWORD(wParam)==EN_CHANGE) { PopulatePicker(); return 0; }
            if(LOWORD(wParam)==IDOK) { OpenPickerSelection(hwnd); return 0; }
            if(LOWORD(wParam)==ID_RESTORE_ALL && HIWORD(wParam)==BN_CLICKED) { RestoreAllFromPicker(hwnd); return 0; }
            if(LOWORD(wParam)==ID_CLEAR && HIWORD(wParam)==BN_CLICKED) {
                if(g_confirmClear) RemovePickerHistory(true,0);
                else {
                    g_confirmClear=true;
                    SetWindowTextW(g_pickerClear,L"Confirm clear");
                    SetWindowTextW(g_pickerStatus,L"Clear all closed tabs? Click Confirm clear.");
                    InvalidateRect(g_pickerClear,nullptr,TRUE);
                }
                return 0;
            }
            if(LOWORD(wParam)==IDCANCEL) { DestroyWindow(hwnd); return 0; }
            break;
        case WM_ACTIVATE:
            if(LOWORD(wParam)==WA_INACTIVE && g_pickerWindow==hwnd && IsWindowVisible(hwnd))
                PostMessageW(hwnd,WM_CLOSE,0,0);
            break;
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_NCDESTROY:
            g_pickerWindow=nullptr; g_pickerTarget=nullptr;
            g_pickerSearch=g_pickerList=g_pickerStatus=nullptr;
            g_pickerClear=g_pickerRestoreAll=g_pickerClose=nullptr;
            g_pickerRows.clear(); g_pickerListOriginal=nullptr;
            g_hoverRow=-1; g_pressedId=0; g_confirmClear=false;
            if(g_pickerFont) DeleteObject(g_pickerFont);
            if(g_pickerSmallFont) DeleteObject(g_pickerSmallFont);
            if(g_pickerTitleFont) DeleteObject(g_pickerTitleFont);
            if(g_pickerBgBrush) DeleteObject(g_pickerBgBrush);
            if(g_pickerSearchBrush) DeleteObject(g_pickerSearchBrush);
            if(g_folderIcon) DestroyIcon(g_folderIcon);
            g_pickerFont=g_pickerSmallFont=g_pickerTitleFont=nullptr;
            g_pickerBgBrush=g_pickerSearchBrush=nullptr; g_folderIcon=nullptr;
            break;
    }
    return DefWindowProcW(hwnd,msg,wParam,lParam);
}

static void ShowHistoryPicker(HWND target) {
    if(!target || !IsWindow(target)) return;
    if(g_pickerWindow) DestroyWindow(g_pickerWindow);
    HINSTANCE instance=GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc=PickerWndProc; cls.hInstance=instance;
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW); cls.lpszClassName=PICKER_CLASS;
    if(!RegisterClassW(&cls) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return;
    using GetDpiForWindowFn=UINT(WINAPI*)(HWND);
    auto getDpi=reinterpret_cast<GetDpiForWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"),"GetDpiForWindow"));
    g_pickerDpi=getDpi?getDpi(target):96; if(!g_pickerDpi) g_pickerDpi=96;
    LoadPickerTheme();
    RECT anchor{}; GetWindowRect(target,&anchor);
    MONITORINFO monitor{}; monitor.cbSize=sizeof(monitor);
    if(!GetMonitorInfoW(MonitorFromWindow(target,MONITOR_DEFAULTTONEAREST),&monitor))
        monitor.rcWork=anchor;
    size_t rows;
    { std::lock_guard<std::mutex> lk(g_mutex); rows=g_closedTabStack.size(); }
    if(rows<1) rows=1;
    if(rows>6) rows=6;
    int width=PickerPx(440),height=PickerPx(130+static_cast<int>(rows)*48);
    int workWidth=monitor.rcWork.right-monitor.rcWork.left;
    int workHeight=monitor.rcWork.bottom-monitor.rcWork.top;
    if(width>workWidth) width=workWidth;
    if(height>workHeight) height=workHeight;
    int x=anchor.right-width-PickerPx(12),y=anchor.top+PickerPx(54);
    if(x+width>monitor.rcWork.right) x=monitor.rcWork.right-width;
    if(x<monitor.rcWork.left) x=monitor.rcWork.left;
    if(y+height>monitor.rcWork.bottom) y=monitor.rcWork.bottom-height;
    if(y<monitor.rcWork.top) y=monitor.rcWork.top;
    g_pickerTarget=target;
    HWND hwnd=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_CONTROLPARENT,
        PICKER_CLASS,L"Recently closed tabs",WS_POPUP|WS_CLIPCHILDREN,
        x,y,width,height,target,nullptr,instance,nullptr);
    if(!hwnd) { g_pickerTarget=nullptr; return; }
    g_pickerWindow=hwnd;
    // Fixed-size, borderless flyout: the region is set once, not recursively
    // in WM_SIZE, since SetWindowRgn itself sends window-position messages.
    HRGN region=CreateRoundRectRgn(0,0,width+1,height+1,PickerPx(14),PickerPx(14));
    if(region && !SetWindowRgn(hwnd,region,TRUE)) DeleteObject(region);
    LayoutPicker(hwnd); PopulatePicker();
    ShowWindow(hwnd,SW_SHOW); SetForegroundWindow(hwnd); SetFocus(g_pickerSearch);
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
    // Ensure PostThreadMessage can be used as soon as this worker starts.
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    while (g_bRunning && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!msg.hwnd && msg.message == MSG_RESTORE) {
            RefreshSettings();
            // 1 is the flyout's explicit Restore all button; 0 and 2 are
            // keyboard requests. Evaluate keyboard mode now, not in the hook.
            bool all = msg.wParam == 1 || g_restoreAll.load();
            if (all) g_restoreAllPending = true;
            RestoreRequestedTabs(reinterpret_cast<HWND>(msg.lParam), all);
            if (all || msg.wParam != 0) g_restoreAllPending = false;
            continue;
        }
        if (!msg.hwnd && msg.message == MSG_HISTORY_PICKER) {
            RefreshSettings();
            ShowHistoryPicker(reinterpret_cast<HWND>(msg.lParam));
            continue;
        }
        if (!msg.hwnd && msg.message == MSG_RESTORE_SELECTED) {
            RefreshSettings();
            HWND target = g_selectedTarget;
            uint64_t id = g_selectedHistoryId;
            g_selectedTarget = nullptr;
            g_selectedHistoryId = 0;
            if (target && IsWindow(target)) {
                SetForegroundWindow(target);
                RestoreHistoryEntry(id, target);
            }
            continue;
        }
        if (g_pickerWindow && msg.message==WM_KEYDOWN &&
            (msg.hwnd==g_pickerWindow || IsChild(g_pickerWindow,msg.hwnd))) {
            if (msg.wParam==VK_ESCAPE) { DestroyWindow(g_pickerWindow); continue; }
            if (msg.wParam==VK_RETURN &&
                (msg.hwnd==g_pickerSearch || msg.hwnd==g_pickerList)) {
                OpenPickerSelection(g_pickerWindow); continue;
            }
        }
        if (g_pickerWindow && IsDialogMessageW(g_pickerWindow, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_pickerWindow) DestroyWindow(g_pickerWindow);
    UnregisterClassW(PICKER_CLASS, GetModuleHandleW(nullptr));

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
        if (kb->vkCode == 'T' || kb->vkCode == 'Y') {
            bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            if (ctrl && shift && !alt && IsExplorerWindowForeground() &&
                g_dwRestoreThreadId) {
                HWND target = GetForegroundWindow();
                bool all = kb->vkCode == 'T' && g_restoreAll;
                if (all && g_restoreAllPending.exchange(true)) return 1;
                UINT message = kb->vkCode == 'T' ? MSG_RESTORE : MSG_HISTORY_PICKER;
                if (PostThreadMessageW(g_dwRestoreThreadId, message,
                                       all ? 2 : 0, reinterpret_cast<LPARAM>(target))) {
                    return 1;
                }
                if (all) g_restoreAllPending = false;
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
        // Settings fallback piggybacks on the existing 750/1500 ms loop.
        RefreshSettings();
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
                    const bool placeholder = g_restorePlaceholders.erase(kv.first) != 0;
                    if (!kv.second.empty() && !(placeholder && IsThisPCPath(kv.second))) {
                        RememberClosedLocationLocked(kv.second);
                        changed = true;
                    }
                }
            }
            // Once a placeholder reaches a real filesystem destination, it
            // behaves like any other tracked tab. Also discard markers for
            // handles that disappeared before a poll could observe them.
            for (auto it=g_restorePlaceholders.begin(); it!=g_restorePlaceholders.end();) {
                auto tab=currentMap.find(*it);
                if ((tab==currentMap.end() && !IsWindow(*it)) ||
                    (tab!=currentMap.end() && !tab->second.empty() && !IsThisPCPath(tab->second)))
                    it=g_restorePlaceholders.erase(it);
                else ++it;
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
    RefreshSettings();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) {
        return;
    }

    WhTool_ModUninit();
    ExitProcess(0);
}
