// ==WindhawkMod==
// @id              explorer-persistent-tab-history
// @name            Explorer Persistent Tab History
// @description     Persistent tab and window history with optional session restoration
// @version         0.6.1
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak
// @license         MIT
// @include         explorer.exe
// @compilerOptions -lshlwapi -lole32 -loleaut32 -lshell32 -luuid -lgdi32 -ladvapi32 -lruntimeobject
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Persistent Tab History

Press Ctrl+Shift+T in an active File Explorer window to reopen the last
closed folder tab or entire closed Explorer window, newest closure first.
Enable Restore all closed tabs to reopen the entire saved history from oldest
to newest, preserving closed window groups.

Press Ctrl+Shift+Y to open the Explorer tabs picker. The Windows view shows
other open windows and expandable closed window groups. Switch or restore
a whole window using its button; expand groups to access individual tabs.
The Closed tabs view lists every recoverable tab, including group members.
Restore or remove a single tab without consuming its remaining window group,
or use Restore all to reopen the saved history and dismiss the flyout.
Clear history requires a second confirmation click.

History is saved locally and survives restarting Explorer or Windows.
By default, history retains unique folder locations, newest closure first,
and skips locations already open in the target Explorer window. Enable
Allow duplicate tabs to remember and restore individual duplicate closures.
The configurable history limit defaults to 100 closed tabs, counting tabs
in window groups individually. Settings apply
without disabling and re-enabling the mod.

Enable Continue where you left off to recover the last open Explorer session
on the next launch, including separate windows. This does not launch Explorer
at Windows startup. Recently closed history is independent of session recovery.

Experimental: Enable tab groups adds a native Groups preview and sample
inline marker when the Explorer layout permits. No real grouping or saved
groups yet; turn it off to return to the normal tab strip.

Local files: %LOCALAPPDATA%\ExplorerTabHistory\history.json and session.json

Based on File Explorer Reopen Closed Tab by Armaninyow (MIT).
Disable the original mod before enabling this one.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- historyLimit: 100
  $name: Maximum closed tabs
  $description: Total saved closed tabs (1 to 1000), including tabs within closed windows.
- restoreAll: false
  $name: Restore all closed tabs
  $description: Ctrl+Shift+T reopens all saved closure actions instead of only the most recent tab or window.
- allowDuplicateTabs: false
  $name: Allow duplicate tabs
  $description: Preserve duplicate folder locations when saving and restoring. Turning this off removes older duplicate history locations.
- continueSession: false
  $name: Continue where you left off
  $description: Restore previously open Explorer windows and tabs on the next new session, including after a restart.
- enableTabGroups: false
  $name: Enable tab groups (experimental)
  $description: Test the native Groups dropdown and inline sample marker. Does not alter tab history or session recovery.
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
#include <oleacc.h>
#include <vector>
#include <string>
#include <map>
#include <set>
#include <algorithm>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <memory>
#if __has_include(<xamlom.h>) && __has_include(<winrt/Microsoft.UI.Xaml.Controls.h>) && __has_include(<winrt/Microsoft.UI.Xaml.Markup.h>)
#define EPH_NATIVE_GROUPS 1
#include <ocidl.h>
#include <xamlom.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#else
#define EPH_NATIVE_GROUPS 0
#endif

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
struct ObservedTab {
    HWND hwnd = nullptr;
    HWND root = nullptr;
    std::wstring path;
    DWORD process = 0;
};
using Paths = std::vector<std::wstring>;
using Windows = std::vector<Paths>;
static std::vector<ObservedTab> g_knownTabs;
static std::map<HWND,uint64_t> g_destroyOrder;
static uint64_t g_destroySequence=0;
// Native new tabs can briefly show This PC during a restore. Only track
// their real destination, not a transient default-location placeholder.
static std::set<HWND> g_restorePlaceholders;

// Undo stack: back = most recently closed.
struct HistoryEntry {
    uint64_t id;
    Paths paths;
    bool window = false;
};
static std::vector<HistoryEntry> g_closedTabStack;
static uint64_t g_nextHistoryId = 1;
static size_t g_historyLimit = 100;
static std::atomic_bool g_restoreAll{false};
static std::atomic_bool g_allowDuplicateTabs{false};
static std::atomic_bool g_restoreAllPending{false};
static std::atomic_bool g_continueSession{false};
static std::atomic_bool g_sessionRestorePending{false};
static std::atomic_bool g_reseedTabs{false};
static std::atomic_bool g_endingSession{false};
static std::atomic<ULONGLONG> g_lastAutoRestoreTick{0};
static Windows g_sessionWindows;
static bool g_sessionLastClosed = false;
static std::wstring g_sessionFile;
static bool g_sessionWritable = false;
static constexpr UINT MSG_RESTORE_SESSION = WM_APP + 4;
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
static HWINEVENTHOOK g_hDestroyHook = NULL;
static std::atomic_bool g_bExplorerForeground{false};


// ---------------------------------------------------------------------------
// Persistent history. JSON strings are tabs; nested arrays are window actions.
// Both formats are oldest-first and legacy plain-string files remain readable.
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

static size_t HistoryTabCount(const std::vector<HistoryEntry>& entries) {
    size_t count = 0;
    for (const auto& entry : entries) count += entry.paths.size();
    return count;
}

static bool ContainsPath(const Paths& paths, const std::wstring& path) {
    return std::any_of(paths.begin(), paths.end(),
        [&](const auto& p) { return SameLocation(p, path); });
}

static Paths UniquePaths(const Paths& paths) {
    Paths result;
    for (const auto& path : paths) if (!path.empty() && !ContainsPath(result, path)) result.push_back(path);
    return result;
}

static void RemoveDuplicateHistoryLocked() {
    // Keep the newest occurrence of each location, retaining window identity
    // even when only one of its original tabs remains after deduplication.
    Paths seen;
    for (auto it = g_closedTabStack.rbegin(); it != g_closedTabStack.rend(); ++it) {
        Paths unique;
        for (const auto& path : it->paths) {
            if (!ContainsPath(seen, path)) { unique.push_back(path); seen.push_back(path); }
        }
        it->paths = std::move(unique);
    }
    g_closedTabStack.erase(std::remove_if(g_closedTabStack.begin(), g_closedTabStack.end(),
        [](const auto& e) { return e.paths.empty(); }), g_closedTabStack.end());
}

static void RememberClosedLocked(Paths paths, bool window) {
    paths.erase(std::remove_if(paths.begin(), paths.end(), [](const auto& p) { return p.empty(); }), paths.end());
    if (paths.empty()) return;
    g_closedTabStack.push_back({g_nextHistoryId++, std::move(paths), window});
    if (!g_allowDuplicateTabs) RemoveDuplicateHistoryLocked();
}

static void TrimHistoryLocked() {
    // Limit counts folders, not rows. Remove whole old actions so groups stay
    // intact, except if a single window itself exceeds the configured limit.
    while (g_closedTabStack.size() > 1 && HistoryTabCount(g_closedTabStack) > g_historyLimit)
        g_closedTabStack.erase(g_closedTabStack.begin());
    if (!g_closedTabStack.empty() && g_closedTabStack.front().paths.size() > g_historyLimit)
        g_closedTabStack.front().paths.resize(g_historyLimit);
}

static void AppendJsonPath(std::string& out, const std::wstring& path) {
    static constexpr char hex[] = "0123456789abcdef";
    out += '"';
    for (wchar_t c : path) {
        if (c == L'\\' || c == L'"') { out += '\\'; out += static_cast<char>(c); }
        else if (c >= 32 && c <= 126) out += static_cast<char>(c);
        else {
            out += "\\u";
            for (int shift = 12; shift >= 0; shift -= 4) out += hex[(static_cast<unsigned>(c) >> shift) & 15];
        }
    }
    out += '"';
}

static std::string EntriesJson(const std::vector<HistoryEntry>& entries) {
    // Existing string entries remain valid. Nested arrays represent windows.
    std::string out = "[\n";
    for (size_t i = 0; i < entries.size(); ++i) {
        if (i) out += ",\n";
        const auto& entry = entries[i];
        out += "  ";
        if (entry.window) out += '[';
        for (size_t j = 0; j < entry.paths.size(); ++j) {
            if (j) out += ", ";
            AppendJsonPath(out, entry.paths[j]);
        }
        if (entry.window) out += ']';
    }
    return out + "\n]\n";
}

static bool ParseEntriesJson(const std::string& text, std::vector<HistoryEntry>& entries) {
    size_t i = 0, total = 0;
    auto space = [&]() { while (i < text.size() && (text[i]==' ' || text[i]=='\t' || text[i]=='\r' || text[i]=='\n')) ++i; };
    auto take = [&](char c) { space(); if (i >= text.size() || text[i] != c) return false; ++i; return true; };
    auto readPath = [&](std::wstring& path) {
        if (!take('"')) return false;
        while (i < text.size()) {
            unsigned char c = static_cast<unsigned char>(text[i++]);
            if (c == '"') { ++total; return !path.empty() && total <= 10000; }
            if (c == '\\') {
                if (i >= text.size()) return false;
                switch (text[i++]) {
                    case '"': path += L'"'; break;
                    case '\\': path += L'\\'; break;
                    case '/': path += L'/'; break;
                    case 'b': path += L'\b'; break;
                    case 'f': path += L'\f'; break;
                    case 'n': path += L'\n'; break;
                    case 'r': path += L'\r'; break;
                    case 't': path += L'\t'; break;
                    case 'u': {
                        if (text.size()-i < 4) return false;
                        unsigned value = 0;
                        for (int j=0; j<4; ++j) {
                            char digit=text[i++];
                            int n=digit>='0'&&digit<='9'?digit-'0':digit>='a'&&digit<='f'?digit-'a'+10:digit>='A'&&digit<='F'?digit-'A'+10:-1;
                            if (n<0) return false;
                            value=(value<<4)|static_cast<unsigned>(n);
                        }
                        if (!value) return false;
                        path += static_cast<wchar_t>(value); break;
                    }
                    default: return false;
                }
            } else {
                if (c<32 || c>126) return false;
                path += static_cast<wchar_t>(c);
            }
            if (path.size()>32767) return false;
        }
        return false;
    };
    if (!take('[')) return false;
    if (take(']')) { space(); return i==text.size(); }
    do {
        HistoryEntry entry{};
        entry.window=take('[');
        do {
            std::wstring path;
            if (!readPath(path)) return false;
            entry.paths.push_back(std::move(path));
            if (!entry.window) break;
            if (take(']')) break;
            if (!take(',')) return false;
        } while (true);
        entries.push_back(std::move(entry));
        if (take(']')) { space(); return i==text.size(); }
    } while (take(','));
    return false;
}


static bool AtomicSave(const std::wstring& destination, const std::string& data) {
    if (data.size() > MAX_HISTORY_FILE_BYTES) return false;
    const std::wstring temp = destination + L".tmp";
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
        ok = MoveFileExW(temp.c_str(), destination.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }
    if (!ok) {
        Wh_Log(L"History: atomic save failed; keeping previous file.");
        DeleteFileW(temp.c_str());
    }
    return ok;
}

static bool SaveHistoryLocked() {
    return g_historyWritable && AtomicSave(g_historyFile, EntriesJson(g_closedTabStack));
}

static void SaveSessionLocked(const Windows& windows, bool lastClosed) {
    if (windows.empty()) return; // never erase the last recoverable session
    if (g_sessionWindows == windows && g_sessionLastClosed == lastClosed) return;
    std::vector<HistoryEntry> entries;
    for (const auto& paths : windows) entries.push_back({0, paths, true});
    std::string data = lastClosed ? "{\"lastClosed\":true,\"windows\":" : "{\"lastClosed\":false,\"windows\":";
    data += EntriesJson(entries) + "}";
    if (g_sessionWritable && !AtomicSave(g_sessionFile, data)) return;
    g_sessionWindows = windows;
    g_sessionLastClosed = lastClosed;
}

static bool ReadLocalFile(const std::wstring& path, std::string& data, bool& missing) {
    missing = false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { missing = GetLastError()==ERROR_FILE_NOT_FOUND; return false; }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file,&size) && size.QuadPart>0 && size.QuadPart<=MAX_HISTORY_FILE_BYTES;
    if (ok) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD read=0;
        ok=ReadFile(file,data.data(),static_cast<DWORD>(data.size()),&read,nullptr) && read==data.size();
    }
    CloseHandle(file);
    return ok;
}

static void LoadSessionLocked() {
    std::string data;
    bool missing;
    if (!ReadLocalFile(g_sessionFile,data,missing)) { g_sessionWritable=missing; return; }
    const std::string closed="{\"lastClosed\":true,\"windows\":", active="{\"lastClosed\":false,\"windows\":";
    bool wasClosed=data.rfind(closed,0)==0;
    const auto& prefix=wasClosed?closed:active;
    std::vector<HistoryEntry> entries;
    if (data.rfind(prefix,0)!=0 || data.back()!='}' || !ParseEntriesJson(data.substr(prefix.size(),data.size()-prefix.size()-1),entries)) return;
    for (const auto& entry:entries) if (!entry.window) return;
    for (auto& entry:entries) g_sessionWindows.push_back(std::move(entry.paths));
    g_sessionLastClosed=wasClosed;
    g_sessionWritable=true;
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

    size_t before = HistoryTabCount(g_closedTabStack);
    if (previousDuplicates && !allowDuplicates) RemoveDuplicateHistoryLocked();
    TrimHistoryLocked();
    if (before != HistoryTabCount(g_closedTabStack)) SaveHistoryLocked();
    Wh_Log(L"Settings applied: history limit=%u, restore all=%d, duplicates=%d",
        static_cast<unsigned>(g_historyLimit), restoreAll ? 1 : 0, allowDuplicates ? 1 : 0);
}

static void RefreshSettings() {
    std::lock_guard<std::mutex> lk(g_mutex);
    const size_t limit = ReadHistoryLimit();
    const bool restoreAll = Wh_GetIntSetting(L"restoreAll") != 0;
    const bool allowDuplicates = Wh_GetIntSetting(L"allowDuplicateTabs") != 0;
    g_continueSession = Wh_GetIntSetting(L"continueSession") != 0;
    ApplySettingsLocked(limit, restoreAll, allowDuplicates);
}

static void LoadHistoryLocked() {
    g_continueSession = Wh_GetIntSetting(L"continueSession") != 0;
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
    g_sessionFile = dir + L"\\session.json";
    LoadSessionLocked();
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
    std::vector<HistoryEntry> entries;
    if (!ok || !ParseEntriesJson(data, entries)) {
        // Preserve the unreadable file for manual recovery rather than silently
        // replacing it with an empty history.
        Wh_Log(L"History: invalid file; keeping it untouched, using session history.");
        return;
    }
    // Load each closure or deduplicate older occurrences depending on the
    // saved setting. Preserve chronological order of the retained entries.
    size_t before = HistoryTabCount(entries);
    for (auto& entry : entries) RememberClosedLocked(std::move(entry.paths), entry.window);
    g_historyWritable = true;
    TrimHistoryLocked();
    if (before != HistoryTabCount(g_closedTabStack)) SaveHistoryLocked();
    Wh_Log(L"History: loaded %u entries.", static_cast<unsigned>(g_closedTabStack.size()));
}

// ---------------------------------------------------------------------------
// COM helper — enumerate all open Explorer tabs.
// Returns a map of HWND -> current path.
// ---------------------------------------------------------------------------

using TabInfo = ObservedTab;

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
                    HWND root=GetAncestor(hwnd,GA_ROOT);
                    wchar_t cls[64]{};
                    DWORD process=0;
                    if (root && GetClassNameW(root,cls,ARRAYSIZE(cls)) && wcscmp(cls,L"CabinetWClass")==0) {
                        GetWindowThreadProcessId(root,&process);
                        tabs.push_back({hwnd,root,std::move(folderPath),process});
                    }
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

static bool NavigateTab(HWND hwndExplorer, HWND newTab, const std::wstring& path) {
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
    ULONGLONG deadline = GetTickCount64() + 4000;
    bool valid = false;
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

    return NavigateTab(hwndExplorer, newTab, path);
}

// ---------------------------------------------------------------------------
// Reopen one tab from the undo stack — must NOT be called from inside
// LowLevelKeyboardProc. Called from the dedicated restore thread instead.
// ---------------------------------------------------------------------------

static HWND OpenNewExplorerWindow(const std::wstring& path) {
    bool valid=false;
    auto before=GetCurrentTabs(&valid);
    if (!valid) return nullptr;
    std::set<HWND> roots;
    for (const auto& t:before) roots.insert(t.root);
    // Explicit /n asks the shell for a separate Explorer window. Confirm its
    // identity and destination before opening any additional tabs in it.
    if (path.find(L'"')!=std::wstring::npos) return nullptr;
    std::wstring args=L"/n,\"" + (IsThisPCPath(path)?std::wstring(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"):path) + L"\"";
    wchar_t windowsDir[MAX_PATH]{};
    UINT length=GetWindowsDirectoryW(windowsDir,ARRAYSIZE(windowsDir));
    if (!length || length>=ARRAYSIZE(windowsDir)) return nullptr;
    std::wstring executable=std::wstring(windowsDir)+L"\\explorer.exe";
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",executable.c_str(),args.c_str(),nullptr,SW_SHOWNORMAL))<=32) return nullptr;
    ULONGLONG deadline=GetTickCount64()+6000;
    while (g_bRunning && GetTickCount64()<deadline) {
        auto tabs=GetCurrentTabs(&valid);
        if (valid) {
            HWND found=nullptr;
            for (const auto& t:tabs) if (!roots.count(t.root) && SameLocation(t.path,path)) {
                if (found && found!=t.root) return nullptr;
                found=t.root;
            }
            if (found) return found;
        }
        Sleep(75);
    }
    return nullptr;
}

// Return only paths that failed, so a partial restore never reopens tabs that
// were already confirmed. Each group uses its own new window.
static Paths RestoreWindowPaths(Paths paths, HWND reuse = nullptr, HWND reuseTab = nullptr) {
    if (!g_allowDuplicateTabs) paths=UniquePaths(paths);
    if (paths.empty()) return {};
    HWND root=reuse;
    if (reuse && reuseTab) {
        bool valid=false;
        auto current=GetCurrentTabs(&valid);
        bool same=valid && std::any_of(current.begin(),current.end(),[&](const auto& t){ return t.hwnd==reuseTab && SameLocation(t.path,paths.front()); });
        if (!same && !NavigateTab(reuse,reuseTab,paths.front())) return paths;
    } else {
        root=OpenNewExplorerWindow(paths.front());
        if (!root) return paths;
    }
    Paths failed;
    for (size_t i=1;i<paths.size();++i) {
        if (!g_bRunning || !IsWindow(root)) { failed.insert(failed.end(),paths.begin()+i,paths.end()); break; }
        if (!OpenAsTab(root,paths[i])) { failed.insert(failed.end(),paths.begin()+i,paths.end()); break; }
    }
    return failed;
}

static bool RestoreHistoryEntry(uint64_t id, HWND target) {
    HistoryEntry entry;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto it=std::find_if(g_closedTabStack.begin(),g_closedTabStack.end(),[&](const auto& e){return e.id==id;});
        if (it==g_closedTabStack.end()) return true;
        entry=*it;
    }
    Paths failed;
    if (entry.window) failed=RestoreWindowPaths(entry.paths);
    else if (!target || !IsWindow(target) || !OpenAsTab(target,entry.paths.front())) failed=entry.paths;
    bool complete=failed.empty();
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto it=std::find_if(g_closedTabStack.begin(),g_closedTabStack.end(),[&](const auto& e){return e.id==id;});
        if (it!=g_closedTabStack.end()) {
            if (failed.empty()) g_closedTabStack.erase(it);
            else {
                Paths remaining;
                for (const auto& path:it->paths) {
                    auto match=std::find_if(failed.begin(),failed.end(),[&](const auto& p){return SameLocation(p,path);});
                    if (match!=failed.end()) { remaining.push_back(path); failed.erase(match); }
                }
                if (remaining.empty()) g_closedTabStack.erase(it);
                else it->paths=std::move(remaining);
            }
            SaveHistoryLocked();
        }
    }
    if (!complete) Wh_Log(L"History: incomplete restore; remaining tabs retained.");
    return complete;
}


// Child selections are indexed against the exact displayed group snapshot.
// A dedup/limit change may shift indices; never guess which duplicate was clicked.
static bool RemoveHistoryChild(const HistoryEntry& expected,size_t index,bool& sessionOnly) {
    std::lock_guard<std::mutex> lk(g_mutex);
    auto it=std::find_if(g_closedTabStack.begin(),g_closedTabStack.end(),[&](const auto& e){return e.id==expected.id;});
    if (it==g_closedTabStack.end() || it->paths!=expected.paths || index>=it->paths.size()) return false;
    auto before=g_closedTabStack;
    it->paths.erase(it->paths.begin()+index);
    if (it->paths.empty()) g_closedTabStack.erase(it);
    sessionOnly=!g_historyWritable;
    if (g_historyWritable && !SaveHistoryLocked()) {
        g_closedTabStack=std::move(before);
        return false;
    }
    return true;
}

static bool RestoreHistoryChild(const HistoryEntry& expected,size_t index,HWND target) {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto it=std::find_if(g_closedTabStack.begin(),g_closedTabStack.end(),[&](const auto& e){return e.id==expected.id;});
        if (it==g_closedTabStack.end() || it->paths!=expected.paths || index>=it->paths.size()) return false;
        path=it->paths[index];
    }
    if (!target || !IsWindow(target) || !OpenAsTab(target,path)) return false;
    bool sessionOnly=false;
    if (!RemoveHistoryChild(expected,index,sessionOnly)) {
        Wh_Log(L"History: restored tab but history changed or could not be saved; retained remaining history.");
        return false;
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
static constexpr int ID_WINDOWS_VIEW = 105;
static constexpr int ID_TABS_VIEW = 106;
static HWND g_pickerWindow = nullptr;
static HWND g_pickerTarget = nullptr;
static HWND g_pickerSearch = nullptr;
static HWND g_pickerList = nullptr;
static HWND g_pickerStatus = nullptr;
static HWND g_pickerClear = nullptr;
static HWND g_pickerRestoreAll = nullptr;
static HWND g_pickerClose = nullptr;
static HWND g_pickerWindowsView = nullptr;
static HWND g_pickerTabsView = nullptr;
static UINT g_pickerDpi = 96;
static HFONT g_pickerFont = nullptr;
static HFONT g_pickerSmallFont = nullptr;
static HFONT g_pickerTitleFont = nullptr;
static HICON g_folderIcon = nullptr;
static HICON g_explorerIcon = nullptr;
static HICON g_computerIcon = nullptr;
static HBRUSH g_pickerBgBrush = nullptr;
static HBRUSH g_pickerSearchBrush = nullptr;
static WNDPROC g_pickerListOriginal = nullptr;
enum class PickerRowKind { Header, OpenWindow, OpenChild, ClosedWindow, ClosedTab };
enum class PickerAction { None, Main, Primary, Remove };
struct PickerRow {
    PickerRowKind kind;
    std::wstring title;
    std::wstring detail;
    std::shared_ptr<const HistoryEntry> history;
    size_t childIndex=0;
    HWND root=nullptr;
    DWORD process=0;
    bool expanded=false;
    bool indented=false;
    std::wstring path;
    HWND tab=nullptr;
};
struct PickerOpenWindow {
    HWND root;
    DWORD process;
    Paths paths;
    std::vector<HWND> tabHandles;
};
static std::vector<PickerRow> g_pickerRows;
static std::vector<PickerOpenWindow> g_pickerOpenWindows;
static std::set<HWND> g_expandedOpen;
static std::set<uint64_t> g_expandedClosed;
static bool g_pickerShowTabs=false;
static std::shared_ptr<const HistoryEntry> g_selectedHistory;
static bool g_selectedIsChild=false;
static size_t g_selectedChildIndex=0;
static HWND g_selectedTarget=nullptr;

static bool g_confirmClear = false;
static int g_hoverRow = -1;
static size_t g_pressedToken = 0;
static PickerAction g_pressedAction=PickerAction::None;
static PickerAction g_hoverAction=PickerAction::None;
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

static std::wstring WindowTitle(size_t count) {
    return L"Explorer window \u00b7 "+std::to_wstring(count)+(count==1?L" tab":L" tabs");
}
static std::wstring PathDescription(const std::wstring& path) {
    if (path.empty()) return L"Location unavailable";
    return IsThisPCPath(path)?L"File Explorer location":path;
}
static std::wstring WindowSummary(const Paths& paths) {
    std::wstring names;
    for (const auto& path:paths) {
        if (!names.empty()) names+=L" \u00b7 ";
        names+=path.empty()?L"Unknown location":FolderName(path);
    }
    return names;
}

static bool IsLiveExplorerWindow(HWND root, DWORD process) {
    wchar_t cls[64]{};
    DWORD actual=0;
    return root && IsWindow(root) && GetAncestor(root,GA_ROOT)==root &&
        GetClassNameW(root,cls,ARRAYSIZE(cls)) && wcscmp(cls,L"CabinetWClass")==0 &&
        GetWindowThreadProcessId(root,&actual)!=0 && actual==process;
}

static std::vector<PickerOpenWindow> CollectOtherWindows(HWND invoking) {
    bool valid=false;
    auto current=GetCurrentTabs(&valid);
    {
        // A partial COM enumeration is not a reliable live snapshot. Merge
        // live cached HWNDs and use cached locations for views still loading.
        std::lock_guard<std::mutex> lk(g_mutex);
        for (const auto& cached:g_knownTabs) {
            auto existing=std::find_if(current.begin(),current.end(),[&](const auto& t){return t.hwnd==cached.hwnd && t.root==cached.root;});
            if (existing!=current.end()) {
                if (existing->path.empty()) existing->path=cached.path;
            } else if (!valid) current.push_back(cached);
        }
    }
    std::vector<PickerOpenWindow> windows;
    std::set<HWND> seenTabs;
    for (const auto& tab:current) {
        if (tab.root==invoking || !IsLiveExplorerWindow(tab.root,tab.process) ||
            !IsWindow(tab.hwnd) || GetAncestor(tab.hwnd,GA_ROOT)!=tab.root ||
            !seenTabs.insert(tab.hwnd).second) continue;
        auto it=std::find_if(windows.begin(),windows.end(),[&](const auto& w){return w.root==tab.root;});
        if (it==windows.end()) windows.push_back({tab.root,tab.process,{tab.path},{tab.hwnd}});
        else {
            it->paths.push_back(tab.path);
            it->tabHandles.push_back(tab.hwnd);
        }
    }
    return windows;
}

static std::wstring PickerFolderName(const std::wstring& path) {
    return path.empty()?L"Unknown location":FolderName(path);
}
static bool PickerMatches(const std::wstring& title,const Paths& paths,const wchar_t* query) {
    if (!query || !*query || StrStrIW(title.c_str(),query)) return true;
    return std::any_of(paths.begin(),paths.end(),[&](const auto& path){
        return StrStrIW(path.c_str(),query) || StrStrIW(PickerFolderName(path).c_str(),query);
    });
}
static bool PickerParent(const PickerRow& row) {
    return row.kind==PickerRowKind::OpenWindow || row.kind==PickerRowKind::ClosedWindow;
}
static bool PickerClosed(const PickerRow& row) {
    return row.kind==PickerRowKind::ClosedWindow || row.kind==PickerRowKind::ClosedTab;
}
static int PickerRowHeight(const PickerRow& row) {
    if (row.kind==PickerRowKind::Header) return PickerPx(25);
    return PickerPx(PickerParent(row)?50:42);
}

static bool PickerRowActionable(size_t index) {
    return index<g_pickerRows.size() && g_pickerRows[index].kind!=PickerRowKind::Header;
}
static int FindPickerAction(int start,int step) {
    for (int i=start;i>=0 && static_cast<size_t>(i)<g_pickerRows.size();i+=step) {
        if (PickerRowActionable(static_cast<size_t>(i))) return i;
    }
    return -1;
}

static void LayoutPicker(HWND hwnd) {
    if (!g_pickerSearch || !g_pickerList || !g_pickerStatus ||
        !g_pickerClear || !g_pickerRestoreAll || !g_pickerClose ||
        !g_pickerWindowsView || !g_pickerTabsView) return;
    RECT rect{}; GetClientRect(hwnd, &rect);
    int p = PickerPx(12), width = rect.right, height = rect.bottom;
    int header = PickerPx(42), searchH = PickerPx(32);
    int footer = height - PickerPx(42);
    int closeW=PickerPx(30), clearW=PickerPx(105), restoreW=PickerPx(112);
    MoveWindow(g_pickerClose, width-p-closeW, PickerPx(6), closeW, PickerPx(28), TRUE);
    MoveWindow(g_pickerClear, width-p-closeW-clearW-PickerPx(4), PickerPx(6),
               clearW, PickerPx(28), TRUE);
    MoveWindow(g_pickerSearch, p+PickerPx(28), header+PickerPx(7),
               Positive(width-2*p-PickerPx(36)), PickerPx(22), TRUE);
    int segmentY=header+searchH+PickerPx(9), segmentH=PickerPx(31);
    int half=Positive((width-2*p-PickerPx(7))/2);
    MoveWindow(g_pickerWindowsView,p+PickerPx(3),segmentY+PickerPx(3),half,segmentH-PickerPx(6),TRUE);
    MoveWindow(g_pickerTabsView,p+PickerPx(4)+half,segmentY+PickerPx(3),half,segmentH-PickerPx(6),TRUE);
    int listTop=segmentY+segmentH+PickerPx(5);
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
    int length=GetWindowTextLengthW(g_pickerSearch);
    std::vector<wchar_t> filter(static_cast<size_t>(length)+1,L'\0');
    GetWindowTextW(g_pickerSearch,filter.data(),length+1);
    std::vector<HistoryEntry> entries;
    size_t limit;
    { std::lock_guard<std::mutex> lk(g_mutex); entries=g_closedTabStack; limit=g_historyLimit; }
    if (GetCapture()==g_pickerList) ReleaseCapture();
    SendMessageW(g_pickerList,WM_SETREDRAW,FALSE,0);
    SendMessageW(g_pickerList,LB_RESETCONTENT,0,0);
    g_pickerRows.clear(); g_hoverRow=-1; g_pressedToken=0; g_hoverAction=PickerAction::None;
    auto addRow=[&](PickerRow row) {
        g_pickerRows.push_back(std::move(row));
        LRESULT index=SendMessageW(g_pickerList,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(g_pickerRows.back().title.c_str()));
        if (index<0) { g_pickerRows.pop_back(); return; }
        SendMessageW(g_pickerList,LB_SETITEMHEIGHT,index,PickerRowHeight(g_pickerRows.back()));
    };
    auto addChild=[&](const std::shared_ptr<const HistoryEntry>& entry,size_t index,bool indent) {
        const auto& path=entry->paths[index];
        PickerRow row{PickerRowKind::ClosedTab,PickerFolderName(path),PathDescription(path)};
        row.history=entry; row.childIndex=index; row.indented=indent; row.path=path;
        if (g_pickerShowTabs && entry->window)
            row.detail=L"Closed window ("+std::to_wstring(entry->paths.size())+(entry->paths.size()==1?L" tab) ":L" tabs) ")+L"\u00b7 "+row.detail;
        addRow(std::move(row));
    };
    size_t openCount=0,openMatches=0,closedMatches=0;
    for (const auto& window:g_pickerOpenWindows) {
        if (!IsLiveExplorerWindow(window.root,window.process)) continue;
        ++openCount;
        if (g_pickerShowTabs) continue;
        auto title=WindowTitle(window.paths.size());
        if (!PickerMatches(title,window.paths,filter.data())) continue;
        if (!openMatches++) addRow({PickerRowKind::Header,L"OTHER OPEN WINDOWS",L""});
        bool expanded=g_expandedOpen.count(window.root)!=0;
        PickerRow row{PickerRowKind::OpenWindow,title,WindowSummary(window.paths)};
        row.root=window.root; row.process=window.process; row.expanded=expanded;
        addRow(std::move(row));
        if (expanded) for (size_t i=0;i<window.paths.size();++i) {
            const auto& path=window.paths[i];
            PickerRow child{PickerRowKind::OpenChild,PickerFolderName(path),PathDescription(path)};
            child.root=window.root; child.process=window.process; child.indented=true; child.path=path;
            child.tab=window.tabHandles[i];
            addRow(std::move(child));
        }
    }
    for (auto it=entries.rbegin();it!=entries.rend();++it) {
        auto entry=std::make_shared<const HistoryEntry>(*it);
        if (g_pickerShowTabs) {
            for (size_t i=0;i<entry->paths.size();++i) {
                if (!PickerMatches(PickerFolderName(entry->paths[i]),Paths{entry->paths[i]},filter.data())) continue;
                if (!closedMatches++) addRow({PickerRowKind::Header,L"ALL CLOSED TABS",L""});
                addChild(entry,i,false);
            }
        } else if (entry->window) {
            auto title=WindowTitle(entry->paths.size());
            if (!PickerMatches(title,entry->paths,filter.data())) continue;
            if (!closedMatches++) addRow({PickerRowKind::Header,L"RECENTLY CLOSED WINDOWS",L""});
            bool expanded=g_expandedClosed.count(entry->id)!=0;
            PickerRow row{PickerRowKind::ClosedWindow,title,WindowSummary(entry->paths)};
            row.history=entry; row.expanded=expanded;
            addRow(std::move(row));
            if (expanded) for (size_t i=0;i<entry->paths.size();++i) addChild(entry,i,true);
        }
    }
    int first=FindPickerAction(0,1);
    if (first>=0) { SendMessageW(g_pickerList,LB_SETCURSEL,first,0); SendMessageW(g_pickerList,LB_SETTOPINDEX,0,0); }
    SendMessageW(g_pickerList,WM_SETREDRAW,TRUE,0);
    InvalidateRect(g_pickerList,nullptr,TRUE);
    std::wstring status;
    if (length) status=std::to_wstring(openMatches+closedMatches)+L" matches \u00b7 ";
    status+=std::to_wstring(openCount)+L" other \u00b7 "+std::to_wstring(HistoryTabCount(entries))+L" closed \u00b7 limit "+std::to_wstring(limit);
    SetWindowTextW(g_pickerStatus,status.c_str());
    SetWindowTextW(g_pickerTabsView,(L"Closed tabs \u00b7 "+std::to_wstring(HistoryTabCount(entries))).c_str());
    InvalidateRect(g_pickerWindowsView,nullptr,TRUE); InvalidateRect(g_pickerTabsView,nullptr,TRUE);
    EnableWindow(g_pickerClear,!entries.empty()); EnableWindow(g_pickerRestoreAll,!entries.empty());
    g_confirmClear=false; SetWindowTextW(g_pickerClear,L"Clear history");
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
static void FitPickerHeight() {
    if (!g_pickerWindow) return;
    int contentHeight=0;
    for (const auto& row:g_pickerRows) contentHeight+=PickerRowHeight(row);
    if (contentHeight<PickerPx(48)) contentHeight=PickerPx(48);
    if (contentHeight>PickerPx(360)) contentHeight=PickerPx(360);
    RECT window{}; GetWindowRect(g_pickerWindow,&window);
    MONITORINFO monitor{}; monitor.cbSize=sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(g_pickerWindow,MONITOR_DEFAULTTONEAREST),&monitor)) return;
    int width=window.right-window.left;
    int height=PickerPx(166)+contentHeight;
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
    if (ok) FitPickerHeight();
    if (!ok) SetWindowTextW(g_pickerStatus,L"Could not save changes. History retained.");
    else if (sessionOnly) SetWindowTextW(g_pickerStatus,L"Session history updated; disk unavailable.");
}

static void RemovePickerRow(size_t index) {
    if (index>=g_pickerRows.size()) return;
    const auto row=g_pickerRows[index];
    if (!PickerClosed(row) || !row.history) return;
    if (row.kind==PickerRowKind::ClosedWindow) { RemovePickerHistory(false,row.history->id); return; }
    bool sessionOnly=false;
    bool ok=RemoveHistoryChild(*row.history,row.childIndex,sessionOnly);
    PopulatePicker(); FitPickerHeight();
    if (!ok) SetWindowTextW(g_pickerStatus,L"History changed or could not be saved.");
    else if (sessionOnly) SetWindowTextW(g_pickerStatus,L"Session history updated; disk unavailable.");
}

static void TogglePickerGroup(size_t index) {
    if (index>=g_pickerRows.size() || !PickerParent(g_pickerRows[index])) return;
    const auto row=g_pickerRows[index];
    int oldTop=static_cast<int>(SendMessageW(g_pickerList,LB_GETTOPINDEX,0,0));
    if (row.kind==PickerRowKind::OpenWindow) {
        if (!g_expandedOpen.erase(row.root)) g_expandedOpen.insert(row.root);
    } else if (row.history) {
        if (!g_expandedClosed.erase(row.history->id)) g_expandedClosed.insert(row.history->id);
    }
    PopulatePicker(); FitPickerHeight();
    for (size_t i=0;i<g_pickerRows.size();++i) {
        const auto& candidate=g_pickerRows[i];
        if (candidate.kind==row.kind && (row.kind==PickerRowKind::OpenWindow?candidate.root==row.root:
            candidate.history && row.history && candidate.history->id==row.history->id)) {
            SendMessageW(g_pickerList,LB_SETCURSEL,i,0);
            if (oldTop>=0 && static_cast<size_t>(oldTop)<=i) SendMessageW(g_pickerList,LB_SETTOPINDEX,oldTop,0);
            break;
        }
    }
}

// A live tab is identified by its Shell browser HWND, not by its display
// name, path or position (which can change even while the picker is open).
static bool IsLivePickerTab(HWND root,DWORD process,HWND tab) {
    wchar_t cls[64]{};
    return IsLiveExplorerWindow(root,process) && tab && IsWindow(tab) &&
        GetParent(tab)==root && GetClassNameW(tab,cls,ARRAYSIZE(cls)) &&
        wcscmp(cls,L"ShellTabWindowClass")==0;
}

static HWND ActiveExplorerTab(HWND root) {
    // Explorer places the active ShellTabWindowClass first in child Z-order.
    return FindWindowExW(root,nullptr,L"ShellTabWindowClass",nullptr);
}

static bool PickerModifiersDown() {
    for (int key:{VK_CONTROL,VK_SHIFT,VK_MENU,VK_LWIN,VK_RWIN,VK_TAB}) {
        if (GetAsyncKeyState(key)&0x8000) return true;
    }
    return false;
}

static bool CycleExplorerTab() {
    INPUT input[4]{};
    for (auto& event:input) event.type=INPUT_KEYBOARD;
    input[0].ki.wVk=VK_CONTROL;
    input[1].ki.wVk=VK_TAB;
    input[2].ki.wVk=VK_TAB; input[2].ki.dwFlags=KEYEVENTF_KEYUP;
    input[3].ki.wVk=VK_CONTROL; input[3].ki.dwFlags=KEYEVENTF_KEYUP;
    UINT sent=SendInput(ARRAYSIZE(input),input,sizeof(INPUT));
    if (sent==ARRAYSIZE(input)) return true;
    // Release any injected key whose down event was accepted if the input
    // batch was only partially submitted.
    if (sent>0 && sent<ARRAYSIZE(input)) {
        if (sent==2) SendInput(1,&input[2],sizeof(INPUT));
        SendInput(1,&input[3],sizeof(INPUT));
    }
    return false;
}

static bool SwitchToExplorerTab(HWND root,DWORD process,HWND tab) {
    // Only cycle existing tabs using Explorer's native Ctrl+Tab shortcut.
    // Confirm selection by HWND, including duplicate paths, and never
    // navigate, create a tab, or send more keys after foreground is lost.
    const auto live=[&]{
        return g_bRunning && GetForegroundWindow()==root && !IsIconic(root) &&
            IsLivePickerTab(root,process,tab);
    };
    if (!live()) return false;
    HWND active=ActiveExplorerTab(root);
    if (active==tab) return true;
    if (!active) return false;
    // Count native tab windows, not the potentially incomplete COM snapshot.
    size_t count=0;
    for (HWND child=nullptr;
        (child=FindWindowExW(root,child,L"ShellTabWindowClass",nullptr))!=nullptr && count<1000;)
        ++count;
    const auto deadline=GetTickCount64()+5000;
    std::set<HWND> visited{active};
    for (size_t step=1;step<count && live() && GetTickCount64()<deadline;++step) {
        // The previous input batch may still be releasing its modifiers.
        const auto releaseDeadline=GetTickCount64()+120;
        while (live() && PickerModifiersDown() && GetTickCount64()<releaseDeadline) Sleep(10);
        if (PickerModifiersDown() || ActiveExplorerTab(root)!=active) return false;
        if (!live() || !CycleExplorerTab()) return false;
        const auto stepDeadline=GetTickCount64()+450;
        HWND next=nullptr;
        do {
            if (!live()) return false;
            next=ActiveExplorerTab(root);
            if (next && next!=active) break;
            Sleep(15);
        } while (GetTickCount64()<stepDeadline && GetTickCount64()<deadline);
        if (next==tab) return true;
        if (!next || !visited.insert(next).second) return false;
        active=next;
    }
    return false;
}

static void OpenPickerRow(HWND hwnd,size_t index,PickerAction action=PickerAction::Main) {
    if (!hwnd || !PickerRowActionable(index)) return;
    const auto row=g_pickerRows[index];
    if (action==PickerAction::Remove) { RemovePickerRow(index); return; }
    if (PickerParent(row) && action==PickerAction::Main) { TogglePickerGroup(index); return; }
    if (row.kind==PickerRowKind::OpenWindow || row.kind==PickerRowKind::OpenChild) {
        HWND target=row.root;
        const bool switchTab=row.kind==PickerRowKind::OpenChild;
        if (!IsLiveExplorerWindow(target,row.process) ||
            (switchTab && !IsLivePickerTab(target,row.process,row.tab))) {
            g_pickerOpenWindows=CollectOtherWindows(g_pickerTarget);
            PopulatePicker(); FitPickerHeight(); return;
        }
        if (IsIconic(target)) ShowWindowAsync(target,SW_RESTORE);
        bool focused=SetForegroundWindow(target)!=FALSE;
        DestroyWindow(hwnd);
        if (!focused && IsLiveExplorerWindow(target,row.process)) focused=SetForegroundWindow(target)!=FALSE;
        if (!focused) { if (IsLiveExplorerWindow(target,row.process)) FlashWindow(target,TRUE); return; }
        if (switchTab) {
            // Give an asynchronously restored/activated window time to become
            // ready, and let keyboard activation modifiers be released.
            const auto deadline=GetTickCount64()+350;
            while (g_bRunning && GetForegroundWindow()==target &&
                   (IsIconic(target) || PickerModifiersDown()) && GetTickCount64()<deadline)
                Sleep(15);
            if (!SwitchToExplorerTab(target,row.process,row.tab))
                Wh_Log(L"Picker: could not activate requested existing tab.");
        }
        return;
    }
    if (!row.history) return;
    g_selectedHistory=row.history;
    g_selectedIsChild=row.kind==PickerRowKind::ClosedTab;
    g_selectedChildIndex=row.childIndex;
    g_selectedTarget=g_pickerTarget;
    DestroyWindow(hwnd);
    if (!PostThreadMessageW(GetCurrentThreadId(),MSG_RESTORE_SELECTED,0,0)) g_selectedHistory.reset();
}
static void OpenPickerSelection(HWND hwnd,PickerAction action=PickerAction::Main) {
    if (!g_pickerList || !hwnd) return;
    LRESULT selected=SendMessageW(g_pickerList,LB_GETCURSEL,0,0);
    if (selected>=0) OpenPickerRow(hwnd,static_cast<size_t>(selected),action);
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
    int row=-1;
    size_t token=0;
    PickerAction action=PickerAction::None;
};

// Shared action rectangles keep click handling aligned with owner drawing at
// every DPI, including child rows and scroll positions.
static RECT PickerRemoveRect(const RECT& r) {
    return {r.right-PickerPx(30),r.top+PickerPx(6),r.right-PickerPx(4),r.bottom-PickerPx(6)};
}
static RECT PickerPrimaryRect(const PickerRow& row,const RECT& r) {
    int right=r.right-PickerPx(PickerClosed(row)?34:5);
    int width=PickerPx(row.kind==PickerRowKind::ClosedWindow?93:row.kind==PickerRowKind::OpenWindow?88:row.kind==PickerRowKind::OpenChild?70:55);
    int center=(r.top+r.bottom)/2;
    return {right-width,center-PickerPx(12),right,center+PickerPx(12)};
}
static PickerHit HitTestPicker(HWND hwnd,LPARAM lParam) {
    POINT point{static_cast<short>(LOWORD(lParam)),static_cast<short>(HIWORD(lParam))};
    RECT client{}; GetClientRect(hwnd,&client);
    if (!PtInRect(&client,point)) return {};
    LRESULT top=SendMessageW(hwnd,LB_GETTOPINDEX,0,0);
    if (top<0) return {};
    for (size_t index=static_cast<size_t>(top);index<g_pickerRows.size();++index) {
        RECT rect{};
        if (SendMessageW(hwnd,LB_GETITEMRECT,index,reinterpret_cast<LPARAM>(&rect))==LB_ERR) break;
        if (rect.top>=client.bottom) break;
        if (!PtInRect(&rect,point)) continue;
        if (!PickerRowActionable(index)) return {};
        const auto& row=g_pickerRows[index];
        auto remove=PickerRemoveRect(rect),primary=PickerPrimaryRect(row,rect);
        auto action=PickerClosed(row)&&PtInRect(&remove,point)?PickerAction::Remove:
                    PtInRect(&primary,point)?PickerAction::Primary:PickerAction::Main;
        return {static_cast<int>(index),index+1,action};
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
                    PickerText(dc,filtered?L"No matching folders or windows":(g_pickerShowTabs?L"No closed tabs":L"No windows here. Try Closed tabs."),
                               rect,g_pickerFont,g_muted,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
                    ReleaseDC(hwnd,dc);
                }
            }
            return result;
        }
        case WM_MOUSEMOVE: {
            PickerHit hit=HitTestPicker(hwnd,lParam);
            int row=hit.row;
            if (row!=g_hoverRow || hit.action!=g_hoverAction) {
                g_hoverRow=row; g_hoverAction=hit.action; InvalidateRect(hwnd,nullptr,FALSE);
            }
            TRACKMOUSEEVENT event{sizeof(event),TME_LEAVE,hwnd,0};
            TrackMouseEvent(&event);
            break;
        }
        case WM_MOUSELEAVE:
            g_hoverRow=-1; g_hoverAction=PickerAction::None; InvalidateRect(hwnd,nullptr,FALSE);
            break;
        case WM_LBUTTONDOWN: {
            PickerHit hit=HitTestPicker(hwnd,lParam);
            if(hit.token) {
                // Pin the actual row token before selection can scroll.
                // PopulatePicker clears the token when the row model changes.
                g_pressedToken=hit.token;
                g_pressedAction=hit.action;
                if(hit.action!=PickerAction::Remove) {
                    SetFocus(hwnd);
                    SendMessageW(hwnd,LB_SETCURSEL,hit.row,0);
                }
                SetCapture(hwnd);
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }
            return 0; // section headers and blank space are not actions
        }
        case WM_LBUTTONUP:
            if(g_pressedToken) {
                const size_t pressed=g_pressedToken;
                const auto action=g_pressedAction;
                const PickerHit hit=HitTestPicker(hwnd,lParam);
                g_pressedToken=0;
                if(GetCapture()==hwnd) ReleaseCapture();
                // If content or scroll position changed mid-click, do nothing.
                // Never act on a different entry or on the selected row.
                if (pressed==hit.token && action==hit.action && PickerRowActionable(static_cast<size_t>(hit.row)))
                    OpenPickerRow(g_pickerWindow,static_cast<size_t>(hit.row),action);
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            g_pressedToken=0; break;
        case WM_KEYDOWN:
            if(wParam==VK_DELETE) {
                LRESULT selected=SendMessageW(hwnd,LB_GETCURSEL,0,0);
                if (selected>=0) RemovePickerRow(static_cast<size_t>(selected));
                return 0;
            }
            if (wParam==VK_SPACE) { OpenPickerSelection(g_pickerWindow,PickerAction::Primary); return 0; }
            if (wParam==VK_LEFT || wParam==VK_RIGHT) {
                LRESULT selected=SendMessageW(hwnd,LB_GETCURSEL,0,0);
                if (selected>=0 && PickerRowActionable(static_cast<size_t>(selected))) {
                    const auto& row=g_pickerRows[selected];
                    if (PickerParent(row) && row.expanded!=(wParam==VK_RIGHT)) TogglePickerGroup(static_cast<size_t>(selected));
                }
                return 0;
            }
            if (wParam==VK_UP || wParam==VK_DOWN || wParam==VK_HOME || wParam==VK_END) {
                int selected=static_cast<int>(SendMessageW(hwnd,LB_GETCURSEL,0,0));
                int step=(wParam==VK_UP || wParam==VK_END)?-1:1;
                int start=wParam==VK_HOME?0:wParam==VK_END?static_cast<int>(g_pickerRows.size())-1:selected+step;
                int next=FindPickerAction(start,step);
                if (next>=0) SendMessageW(hwnd,LB_SETCURSEL,next,0);
                return 0;
            }
            if (wParam==VK_PRIOR || wParam==VK_NEXT) {
                auto result=CallWindowProcW(g_pickerListOriginal,hwnd,msg,wParam,lParam);
                int selected=static_cast<int>(SendMessageW(hwnd,LB_GETCURSEL,0,0));
                if (selected>=0 && !PickerRowActionable(static_cast<size_t>(selected))) {
                    int next=FindPickerAction(selected,wParam==VK_PRIOR?-1:1);
                    if (next<0) next=FindPickerAction(selected,wParam==VK_PRIOR?1:-1);
                    if (next>=0) SendMessageW(hwnd,LB_SETCURSEL,next,0);
                }
                return result;
            }
            break;
    }
    return CallWindowProcW(g_pickerListOriginal,hwnd,msg,wParam,lParam);
}

static void DrawPickerRow(const DRAWITEMSTRUCT& item) {
    if (item.itemID==static_cast<UINT>(-1) || item.itemID>=g_pickerRows.size()) return;
    const auto& row=g_pickerRows[item.itemID];
    RECT r=item.rcItem;
    FillPickerRect(item.hDC,r,g_bg);
    if (row.kind==PickerRowKind::Header) {
        RECT label{r.left+PickerPx(8),r.top,r.right-PickerPx(8),r.bottom};
        PickerText(item.hDC,row.title,label,g_pickerSmallFont,g_muted,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS); return;
    }
    bool parent=PickerParent(row),closed=PickerClosed(row);
    bool selected=(item.itemState&ODS_SELECTED)!=0;
    bool hover=static_cast<int>(item.itemID)==g_hoverRow;
    RECT tile=r; tile.top+=PickerPx(1); tile.bottom-=PickerPx(1); tile.right-=PickerPx(1);
    if (row.indented) tile.left+=PickerPx(19);
    if (selected || hover || (parent && row.expanded)) {
        COLORREF fill=selected||row.expanded?g_selected:g_hover;
        RoundPickerRect(item.hDC,tile,fill,fill,PickerPx(8));
    }
    COLORREF mainColor=selected?g_selectedText:g_text, detailColor=selected?g_selectedText:g_muted;
    if (parent) {
        int x=r.left+PickerPx(12),y=(r.top+r.bottom)/2,d=PickerPx(3);
        HPEN pen=CreatePen(PS_SOLID,PickerPx(1),detailColor);
        if (pen) {
            auto old=SelectObject(item.hDC,pen);
            if (row.expanded) { MoveToEx(item.hDC,x-d,y-d,nullptr); LineTo(item.hDC,x,y); LineTo(item.hDC,x+d+1,y-d-1); }
            else { MoveToEx(item.hDC,x-d,y-d,nullptr); LineTo(item.hDC,x,y); LineTo(item.hDC,x-d-1,y+d+1); }
            SelectObject(item.hDC,old); DeleteObject(pen);
        }
    }
    int icon=PickerPx(parent?25:19);
    int iconX=r.left+PickerPx(parent?23:row.indented?31:8);
    HICON image=parent?(g_explorerIcon?g_explorerIcon:g_folderIcon):
        (IsThisPCPath(row.path)&&g_computerIcon?g_computerIcon:g_folderIcon);
    if (image) DrawIconEx(item.hDC,iconX,(r.top+r.bottom-icon)/2,image,icon,icon,0,nullptr,DI_NORMAL);
    auto primary=PickerPrimaryRect(row,r),remove=PickerRemoveRect(r);
    RECT title{iconX+icon+PickerPx(7),r.top+PickerPx(parent?6:3),primary.left-PickerPx(6),r.top+PickerPx(parent?26:22)};
    RECT detail{title.left,title.bottom,title.right,r.bottom-PickerPx(4)};
    PickerText(item.hDC,row.title,title,g_pickerFont,mainColor,DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
    PickerText(item.hDC,row.detail,detail,g_pickerSmallFont,detailColor,DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
    if (parent || (hover && g_hoverAction==PickerAction::Primary))
        RoundPickerRect(item.hDC,primary,g_bg,g_border,PickerPx(5));
    const wchar_t* label=row.kind==PickerRowKind::ClosedWindow?L"Restore window":
        row.kind==PickerRowKind::ClosedTab?L"Restore":row.kind==PickerRowKind::OpenChild?L"Switch tab":L"Switch window";
    PickerText(item.hDC,label,primary,g_pickerSmallFont,g_accent,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    if (closed) {
        if (hover && g_hoverAction==PickerAction::Remove) RoundPickerRect(item.hDC,remove,g_bg,g_border,PickerPx(6));
        DrawPickerX(item.hDC,remove,detailColor);
    }
    if ((item.itemState&ODS_FOCUS) && GetFocus()==g_pickerList) {
        RECT focus=tile; InflateRect(&focus,-PickerPx(2),-PickerPx(2)); DrawFocusRect(item.hDC,&focus);
    }
}

static void DrawPickerButton(const DRAWITEMSTRUCT& item) {
    RECT r=item.rcItem;
    bool disabled=(item.itemState&ODS_DISABLED)!=0;
    bool pressed=(item.itemState&ODS_SELECTED)!=0;
    bool segment=item.CtlID==ID_WINDOWS_VIEW || item.CtlID==ID_TABS_VIEW;
    bool activeSegment=segment && (g_pickerShowTabs==(item.CtlID==ID_TABS_VIEW));
    COLORREF fill=pressed?g_hover:(segment&&!activeSegment?g_searchBg:g_bg);
    COLORREF line=segment&&!activeSegment?fill:g_border;
    if (item.CtlID==ID_CLEAR && g_confirmClear) line=g_accent;
    FillPickerRect(item.hDC,r,segment?g_searchBg:g_bg);
    RoundPickerRect(item.hDC,r,fill,line,PickerPx(7));
    if (item.CtlID==IDCANCEL) DrawPickerX(item.hDC,r,disabled?g_muted:g_accent);
    else {
        wchar_t text[128]{}; GetWindowTextW(item.hwndItem,text,ARRAYSIZE(text));
        COLORREF color=disabled?g_muted:segment&&!activeSegment?g_text:g_accent;
        PickerText(item.hDC,text,r,g_pickerSmallFont,color,DT_SINGLELINE|DT_CENTER|DT_VCENTER|DT_END_ELLIPSIS);
    }
    if (item.itemState&ODS_FOCUS) { InflateRect(&r,-2,-2); DrawFocusRect(item.hDC,&r); }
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
            wchar_t winDir[MAX_PATH]{};
            UINT dirLen=GetWindowsDirectoryW(winDir,ARRAYSIZE(winDir));
            if (dirLen && dirLen<ARRAYSIZE(winDir)) {
                std::wstring exe=std::wstring(winDir)+L"\\explorer.exe";
                ExtractIconExW(exe.c_str(),0,&g_explorerIcon,nullptr,1);
            }
            PIDLIST_ABSOLUTE pc=nullptr;
            if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_ComputerFolder,0,nullptr,&pc)) && pc) {
                SHFILEINFOW pcInfo{};
                if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pc),0,&pcInfo,sizeof(pcInfo),SHGFI_PIDL|SHGFI_ICON|SHGFI_SMALLICON))
                    g_computerIcon=pcInfo.hIcon;
            }
            CoTaskMemFree(pc);
            auto add=[&](const wchar_t* cls,const wchar_t* label,DWORD style,int id)->HWND{
                return CreateWindowExW(0,cls,label,WS_CHILD|WS_VISIBLE|style,
                    0,0,1,1,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance,nullptr);
            };
            g_pickerClear=add(L"BUTTON",L"Clear history",WS_TABSTOP|BS_OWNERDRAW,ID_CLEAR);
            g_pickerClose=add(L"BUTTON",L"Close",WS_TABSTOP|BS_OWNERDRAW,IDCANCEL);
            g_pickerSearch=add(L"EDIT",L"",WS_TABSTOP|ES_AUTOHSCROLL,ID_SEARCH);
            g_pickerWindowsView=add(L"BUTTON",L"Windows",WS_TABSTOP|BS_OWNERDRAW,ID_WINDOWS_VIEW);
            g_pickerTabsView=add(L"BUTTON",L"Closed tabs",WS_TABSTOP|BS_OWNERDRAW,ID_TABS_VIEW);
            g_pickerList=add(L"LISTBOX",L"",WS_TABSTOP|WS_VSCROLL|LBS_NOTIFY|
                             LBS_NOINTEGRALHEIGHT|LBS_OWNERDRAWVARIABLE|LBS_HASSTRINGS,ID_LIST);
            g_pickerStatus=add(L"STATIC",L"",SS_LEFT|SS_ENDELLIPSIS,0);
            g_pickerRestoreAll=add(L"BUTTON",L"Restore all",WS_TABSTOP|BS_OWNERDRAW,ID_RESTORE_ALL);
            if(!g_pickerSearch||!g_pickerList||!g_pickerStatus||!g_pickerClear||
               !g_pickerRestoreAll||!g_pickerClose||!g_pickerWindowsView||!g_pickerTabsView) return -1;
            g_pickerListOriginal=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                g_pickerList,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(PickerListProc)));
            if(!g_pickerListOriginal) return -1;
            SendMessageW(g_pickerSearch,0x1501,TRUE,reinterpret_cast<LPARAM>(L"Search folders and windows..."));
            SendMessageW(g_pickerSearch,WM_SETFONT,reinterpret_cast<WPARAM>(g_pickerSmallFont),TRUE);
            SendMessageW(g_pickerStatus,WM_SETFONT,reinterpret_cast<WPARAM>(g_pickerSmallFont),TRUE);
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
            PickerText(dc,L"Explorer tabs",title,g_pickerTitleFont,g_text,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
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
            RECT segment{PickerPx(12),PickerPx(83),r.right-PickerPx(12),PickerPx(114)};
            RoundPickerRect(dc,segment,g_searchBg,g_border,PickerPx(8));
            RECT divider{PickerPx(12),r.bottom-PickerPx(42),r.right-PickerPx(12),r.bottom-PickerPx(42)+1};
            FillPickerRect(dc,divider,g_border);
            EndPaint(hwnd,&ps); return 0;
        }
        case WM_MEASUREITEM: {
            auto* item=reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if(item->CtlID==ID_LIST) {
                item->itemHeight=item->itemID<g_pickerRows.size()?PickerRowHeight(g_pickerRows[item->itemID]):PickerPx(48);
                return TRUE;
            }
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
            if ((LOWORD(wParam)==ID_WINDOWS_VIEW || LOWORD(wParam)==ID_TABS_VIEW) && HIWORD(wParam)==BN_CLICKED) {
                g_pickerShowTabs=LOWORD(wParam)==ID_TABS_VIEW;
                PopulatePicker(); FitPickerHeight(); return 0;
            }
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
            g_pickerClear=g_pickerRestoreAll=g_pickerClose=g_pickerWindowsView=g_pickerTabsView=nullptr;
            g_pickerRows.clear(); g_pickerOpenWindows.clear(); g_pickerListOriginal=nullptr;
            g_hoverRow=-1; g_pressedToken=0; g_confirmClear=false;
            if(g_pickerFont) DeleteObject(g_pickerFont);
            if(g_pickerSmallFont) DeleteObject(g_pickerSmallFont);
            if(g_pickerTitleFont) DeleteObject(g_pickerTitleFont);
            if(g_pickerBgBrush) DeleteObject(g_pickerBgBrush);
            if(g_pickerSearchBrush) DeleteObject(g_pickerSearchBrush);
            if(g_folderIcon) DestroyIcon(g_folderIcon);
            if(g_explorerIcon) DestroyIcon(g_explorerIcon);
            if(g_computerIcon) DestroyIcon(g_computerIcon);
            g_explorerIcon=g_computerIcon=nullptr;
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
    g_pickerOpenWindows=CollectOtherWindows(target);
    g_expandedOpen.clear(); g_expandedClosed.clear();
    // Retain the selected segment between openings, so repeated individual
    // recoveries don't force the user to switch views again.
    { std::lock_guard<std::mutex> lk(g_mutex);
      bool hasClosedWindow=false;
      for (auto it=g_closedTabStack.rbegin();it!=g_closedTabStack.rend();++it)
          if (it->window) { g_expandedClosed.insert(it->id); hasClosedWindow=true; break; }
      if (!hasClosedWindow && g_pickerOpenWindows.empty() && !g_closedTabStack.empty()) g_pickerShowTabs=true;
    }
    int width=PickerPx(440),height=PickerPx(214);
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
        PICKER_CLASS,L"Explorer tabs",WS_POPUP|WS_CLIPCHILDREN,
        x,y,width,height,target,nullptr,instance,nullptr);
    if(!hwnd) { g_pickerTarget=nullptr; return; }
    g_pickerWindow=hwnd;
    // Fixed-size, borderless flyout: the region is set once, not recursively
    // in WM_SIZE, since SetWindowRgn itself sends window-position messages.
    HRGN region=CreateRoundRectRgn(0,0,width+1,height+1,PickerPx(14),PickerPx(14));
    if(region && !SetWindowRgn(hwnd,region,TRUE)) DeleteObject(region);
    LayoutPicker(hwnd); PopulatePicker(); FitPickerHeight();
    ShowWindow(hwnd,SW_SHOW); SetForegroundWindow(hwnd); SetFocus(g_pickerSearch);
}

// ---------------------------------------------------------------------------
// Restore thread — processes restore requests posted by the keyboard hook.
// Runs OpenAsTab (COM + SendMessage + wait loop) safely off the hook.
// ---------------------------------------------------------------------------

static Windows GroupOpenTabs(const std::vector<TabInfo>& tabs) {
    std::vector<HWND> roots;
    Windows windows;
    for (const auto& t:tabs) {
        if (t.path.empty()) continue;
        auto it=std::find(roots.begin(),roots.end(),t.root);
        if (it==roots.end()) { roots.push_back(t.root); windows.push_back({t.path}); }
        else windows[it-roots.begin()].push_back(t.path);
    }
    return windows;
}

static bool SamePaths(const Paths& a, const Paths& b) {
    if (a.size()!=b.size()) return false;
    for (size_t i=0;i<a.size();++i) if (!SameLocation(a[i],b[i])) return false;
    return true;
}

static bool SameWindowLocations(const Paths& a, const Paths& b) {
    if (a.size()!=b.size()) return false;
    auto remaining=b;
    for (const auto& path:a) {
        auto it=std::find_if(remaining.begin(),remaining.end(),[&](const auto& p){return SameLocation(path,p);});
        if (it==remaining.end()) return false;
        remaining.erase(it);
    }
    return remaining.empty();
}

static void RestoreSavedSession(HWND target) {
    Windows windows;
    bool lastClosed;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        windows=g_sessionWindows;
        lastClosed=g_sessionLastClosed;
    }
    if (!g_continueSession || !g_bRunning || g_endingSession || windows.empty()) return;
    // Allow the initial window and Windows' own restoration to settle briefly.
    // This is on the restore worker, not the keyboard or polling thread.
    Sleep(700);
    if (!g_continueSession || !g_bRunning || g_endingSession) return;
    bool valid=false;
    auto existing=GetCurrentTabs(&valid);
    for (int retry=0;retry<10 && g_bRunning && (!valid || existing.empty());++retry) { Sleep(100); existing=GetCurrentTabs(&valid); }
    if (!valid || existing.empty()) return;
    g_lastAutoRestoreTick=GetTickCount64();
    // Respect native Explorer restoration if it has already created windows.
    // Match groups one-to-one, including identical groups in different windows.
    auto existingGroups=GroupOpenTabs(existing);
    std::vector<bool> matched(existingGroups.size(),false);
    bool reuseDefault=existing.size()==1 && existing.front().root==target &&
        (existing.front().path.empty() || IsThisPCPath(existing.front().path));
    if (reuseDefault && !existing.front().path.empty()) {
        for (const auto& paths:windows) {
            auto normalized=g_allowDuplicateTabs?paths:UniquePaths(paths);
            if (SameWindowLocations(normalized,Paths{existing.front().path})) { reuseDefault=false; break; }
        }
    }
    Windows failures;
    for (auto paths:windows) {
        if (!g_bRunning || g_endingSession) return; // leave saved snapshot intact
        if (!g_allowDuplicateTabs) paths=UniquePaths(paths);
        bool alreadyOpen=false;
        for (size_t i=0;i<existingGroups.size();++i) {
            if (!matched[i] && SameWindowLocations(paths,existingGroups[i])) {
                matched[i]=true;
                alreadyOpen=true;
                if (reuseDefault) reuseDefault=false;
                break;
            }
        }
        if (alreadyOpen) continue;
        Paths failed;
        if (reuseDefault && IsWindow(target)) {
            reuseDefault=false;
            failed=RestoreWindowPaths(paths,target,existing.front().hwnd);
        } else failed=RestoreWindowPaths(paths);
        if (!failed.empty()) failures.push_back(std::move(failed));
    }
    if (!g_bRunning || g_endingSession) return;
    std::lock_guard<std::mutex> lk(g_mutex);
    // A normal last-window close remains an undo action if auto-restore is
    // disabled. When it is restored automatically, consume that same action
    // (not unrelated historical windows). A crashed live session was never
    // added to closed history, so there is nothing to consume in that case.
    if (lastClosed && windows.size()==1 && !g_closedTabStack.empty()) {
        auto& last=g_closedTabStack.back();
        auto expected=g_allowDuplicateTabs ? windows.front() : UniquePaths(windows.front());
        if (expected.size()>g_historyLimit) expected.resize(g_historyLimit);
        if (last.window && SamePaths(last.paths,expected)) g_closedTabStack.pop_back();
    }
    // Keep unreachable folders recoverable in the picker rather than retrying
    // the same broken session forever at each startup.
    for (auto& failed:failures) RememberClosedLocked(std::move(failed),true);
    TrimHistoryLocked();
    SaveHistoryLocked();
}

static LRESULT CALLBACK SessionGuardProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if (msg==WM_QUERYENDSESSION) { g_endingSession=true; return TRUE; }
    if (msg==WM_ENDSESSION) { g_endingSession=wp!=0; return 0; }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

static DWORD WINAPI RestoreThread(LPVOID) {
    HRESULT hr = CoInitializeEx(nullptr,
                                COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
        return 1;
    }

    MSG msg;
    // Ensure PostThreadMessage can be used as soon as this worker starts.
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    // Hidden top-level window receives Windows logoff/shutdown notifications.
    // Do not convert shutdown-related window teardown into manual closures.
    const wchar_t guardClass[]=L"ExplorerPersistentTabHistorySessionGuard";
    WNDCLASSW guard{};
    guard.lpfnWndProc=SessionGuardProc;
    guard.hInstance=GetModuleHandleW(nullptr);
    guard.lpszClassName=guardClass;
    RegisterClassW(&guard);
    HWND guardWindow=CreateWindowExW(WS_EX_TOOLWINDOW,guardClass,L"",WS_POPUP,0,0,0,0,nullptr,nullptr,guard.hInstance,nullptr);
    while (g_bRunning && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!msg.hwnd && msg.message == MSG_RESTORE_SESSION) {
            RefreshSettings();
            RestoreSavedSession(reinterpret_cast<HWND>(msg.lParam));
            g_reseedTabs=true;
            g_sessionRestorePending=false;
            continue;
        }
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
            auto history=std::move(g_selectedHistory);
            bool child=g_selectedIsChild;
            size_t index=g_selectedChildIndex;
            g_selectedTarget=nullptr;
            if (history && target && IsWindow(target)) {
                SetForegroundWindow(target);
                if (child) RestoreHistoryChild(*history,index,target);
                else RestoreHistoryEntry(history->id,target);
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
    if (guardWindow) DestroyWindow(guardWindow);
    UnregisterClassW(guardClass,guard.hInstance);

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

static void CALLBACK DestroyEventProc(HWINEVENTHOOK,DWORD,HWND hwnd,LONG object,LONG child,DWORD,DWORD) {
    if (!hwnd || object!=OBJID_WINDOW || child!=CHILDID_SELF) return;
    std::lock_guard<std::mutex> lk(g_mutex);
    if (std::any_of(g_knownTabs.begin(),g_knownTabs.end(),[&](const auto& t){return t.root==hwnd || t.hwnd==hwnd;}))
        g_destroyOrder[hwnd]=++g_destroySequence;
}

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

    g_hDestroyHook=SetWinEventHook(EVENT_OBJECT_DESTROY,EVENT_OBJECT_DESTROY,nullptr,DestroyEventProc,0,0,WINEVENT_OUTOFCONTEXT);
    MSG msg;
    while (g_bRunning && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_hDestroyHook) { UnhookWinEvent(g_hDestroyHook); g_hDestroyHook=nullptr; }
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

    bool seeded=false;
    bool armed=false;
    DWORD lastShellProcess=0;
    std::set<HWND> deferredRoots;
    while (g_bRunning) {
        RefreshSettings();
        if (g_sessionRestorePending || g_endingSession) { Sleep(250); continue; }
        DWORD shellProcess=0;
        HWND desktop=GetShellWindow();
        if (desktop) GetWindowThreadProcessId(desktop,&shellProcess);
        // During a shell crash/restart COM can report zero windows. Preserve
        // the last live snapshot and don't mistake the disappearance for undo.
        if (!shellProcess) { Sleep(250); continue; }
        bool shellRestarted=lastShellProcess && lastShellProcess!=shellProcess;
        bool valid=false;
        auto current=GetCurrentTabs(&valid);
        if (valid) {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_endingSession) continue;
            lastShellProcess=shellProcess;
            if (shellRestarted) {
                g_knownTabs.clear();
                g_destroyOrder.clear();
                g_restorePlaceholders.clear();
                deferredRoots.clear();
                // A rapid second crash after restoration should not loop.
                auto lastRestore=g_lastAutoRestoreTick.load();
                armed=!lastRestore || GetTickCount64()-lastRestore>15000;
                seeded=true;
            }
            // Carry forward paths for views still loading and existing HWNDs
            // omitted by a transient COM scan. Do not overwrite known paths
            // with empty transitional views.
            if (g_reseedTabs.exchange(false)) {
                g_knownTabs.clear();
                g_destroyOrder.clear();
                if (!shellRestarted) armed=false;
                deferredRoots.clear();
                seeded=true;
            }
            for (auto& t:current) {
                auto old=std::find_if(g_knownTabs.begin(),g_knownTabs.end(),[&](const auto& p){return p.hwnd==t.hwnd && p.root==t.root;});
                if (t.path.empty() && old!=g_knownTabs.end()) t.path=old->path;
            }
            for (const auto& old:g_knownTabs) {
                if (IsWindow(old.hwnd) && IsWindow(old.root) &&
                    std::none_of(current.begin(),current.end(),[&](const auto& t){return t.hwnd==old.hwnd;})) current.push_back(old);
            }
            // A whole window may be tearing down its tab children before its
            // root HWND disappears. Defer this ambiguous state for one scan.
            std::set<HWND> nextDeferred;
            for (const auto& old:g_knownTabs) {
                if (!IsWindow(old.root) || deferredRoots.count(old.root)) continue;
                if (std::none_of(current.begin(),current.end(),[&](const auto& t){return t.root==old.root;})) nextDeferred.insert(old.root);
            }
            for (const auto& old:g_knownTabs) if (nextDeferred.count(old.root)) current.push_back(old);
            deferredRoots=std::move(nextDeferred);
            if (!seeded) {
                // Don't inject a historical session into windows already open
                // when the mod is enabled/recompiled. Arm for the next launch.
                armed=current.empty();
                seeded=true;
            }
            if (armed && !current.empty()) {
                auto lastRestore=g_lastAutoRestoreTick.load();
                if (g_continueSession && !g_sessionWindows.empty() && (!lastRestore || GetTickCount64()-lastRestore>15000 || g_sessionLastClosed)) {
                    HWND target=current.front().root;
                    g_sessionRestorePending=true;
                    if (PostThreadMessageW(g_dwRestoreThreadId,MSG_RESTORE_SESSION,0,reinterpret_cast<LPARAM>(target))) {
                        armed=false;
                        continue;
                    }
                    g_sessionRestorePending=false;
                }
                armed=false;
            }
            struct Closure { HWND root; Paths paths; bool window; uint64_t order; };
            std::vector<Closure> closures;
            auto orderOf=[&](HWND hwnd){ auto it=g_destroyOrder.find(hwnd);return it==g_destroyOrder.end()?uint64_t(0):it->second; };
            for (const auto& old:g_knownTabs) {
                if (std::any_of(current.begin(),current.end(),[&](const auto& t){return t.hwnd==old.hwnd;})) continue;
                bool placeholder=g_restorePlaceholders.erase(old.hwnd)!=0;
                if (old.path.empty() || (placeholder && IsThisPCPath(old.path))) continue;
                bool closedWindow=!IsWindow(old.root);
                if (closedWindow) {
                    auto found=std::find_if(closures.begin(),closures.end(),[&](const auto& c){return c.window && c.root==old.root;});
                    if (found!=closures.end()) { found->paths.push_back(old.path); continue; }
                }
                closures.push_back({old.root,{old.path},closedWindow,orderOf(closedWindow?old.root:old.hwnd)});
            }
            std::stable_sort(closures.begin(),closures.end(),[](const auto& a,const auto& b){return a.order<b.order;});
            for (auto& c:closures) RememberClosedLocked(c.paths,c.window);
            if (!closures.empty()) { TrimHistoryLocked(); SaveHistoryLocked(); }
            for (auto it=g_restorePlaceholders.begin();it!=g_restorePlaceholders.end();) {
                auto tab=std::find_if(current.begin(),current.end(),[&](const auto& t){return t.hwnd==*it;});
                if ((tab==current.end() && !IsWindow(*it)) || (tab!=current.end() && !tab->path.empty() && !IsThisPCPath(tab->path))) it=g_restorePlaceholders.erase(it);
                else { if (tab!=current.end()) tab->path.clear(); ++it; }
            }
            if (current.empty()) {
                // Chrome-style: sequential manual window closures leave only
                // the final window in the next startup session. Earlier windows
                // remain available through Ctrl+Shift+T / picker.
                if (!closures.empty() && closures.back().window) SaveSessionLocked(Windows{closures.back().paths},true);
                armed=true;
            } else {
                auto windows=GroupOpenTabs(current);
                // A real tab must be observed; otherwise preserve the last
                // nonempty checkpoint rather than persisting an unloaded view.
                if (!windows.empty()) SaveSessionLocked(windows,false);
            }
            g_knownTabs=std::move(current);
            for (auto it=g_destroyOrder.begin();it!=g_destroyOrder.end();) {
                if (std::none_of(g_knownTabs.begin(),g_knownTabs.end(),[&](const auto& t){return t.hwnd==it->first || t.root==it->first;})) it=g_destroyOrder.erase(it);
                else ++it;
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

// ---------------------------------------------------------------------------
// Native tab groups: experimental UI proof (runs only in real Explorer).
// No group metadata, navigation, history mutation, or fake TabViewItem.
// ---------------------------------------------------------------------------
#if EPH_NATIVE_GROUPS
namespace native_groups {
namespace x = winrt::Microsoft::UI::Xaml;
namespace c = winrt::Microsoft::UI::Xaml::Controls;
namespace m = winrt::Microsoft::UI::Xaml::Media;
using Object = winrt::Windows::Foundation::IInspectable;
using Point = winrt::Windows::Foundation::Point;

constexpr CLSID kTapClass = {0xa55cf21e,0x72e3,0x4afd,{0xbb,0x27,0x5d,0x4a,0x70,0xa5,0xae,0x51}};
constexpr UINT kRefresh = WM_APP + 42;
constexpr UINT kCleanup = WM_APP + 43;
constexpr double kGap = 92;
std::atomic_bool enabled{false};
std::atomic_bool stopping{false};
std::mutex lifecycle;
HANDLE worker = nullptr;
HANDLE wake = nullptr;

constexpr wchar_t kHeaderXaml[] = LR"XAML(
<DropDownButton xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
 Height="28" Margin="8,0,6,0" Padding="8,2" CornerRadius="6"
 VerticalAlignment="Center" Background="Transparent" BorderThickness="0">
 <StackPanel Orientation="Horizontal" Spacing="6">
  <FontIcon Glyph="&#xE8B7;" FontSize="14"/>
  <TextBlock Text="Groups" FontSize="12"/>
 </StackPanel>
 <DropDownButton.Flyout>
  <MenuFlyout Placement="BottomEdgeAlignedLeft">
   <MenuFlyoutItem Text="Tab groups (preview)" IsEnabled="False"/>
  </MenuFlyout>
 </DropDownButton.Flyout>
</DropDownButton>)XAML";

constexpr wchar_t kChipXaml[] = LR"XAML(
<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
 Width="80" Height="24" CornerRadius="5" Background="#DCEAF7"
 BorderBrush="#6494BE" BorderThickness="1">
 <TextBlock Text="Sample" HorizontalAlignment="Center"
  VerticalAlignment="Center" FontSize="12" Foreground="#244B70"/>
</Border>)XAML";

// All XAML objects below are accessed only from the TAP's owning UI thread.
struct Preview {
    c::TabView tab{nullptr};
    Object header{nullptr};
    c::Grid grid{nullptr};
    c::Canvas canvas{nullptr};
    c::TabViewItem anchor{nullptr};
    x::Thickness originalMargin{};
    x::Thickness appliedMargin{};
    bool reserved = false;
    bool inlineRejected = false;

    static bool SameMargin(x::Thickness a, x::Thickness b) {
        return a.Left == b.Left && a.Top == b.Top &&
               a.Right == b.Right && a.Bottom == b.Bottom;
    }

    void ClearInline() noexcept {
        try {
            if (grid && canvas) {
                uint32_t index = 0;
                if (grid.Children().IndexOf(canvas, index))
                    grid.Children().RemoveAt(index);
            }
        } catch (...) {}
        try {
            if (reserved && anchor && SameMargin(anchor.Margin(), appliedMargin))
                anchor.ClearValue(x::FrameworkElement::MarginProperty());
        } catch (...) {}
        reserved = false;
        canvas = nullptr;
        grid = nullptr;
        anchor = nullptr;
    }

    void Clear() noexcept {
        ClearInline();
        try {
            if (tab && header && tab.TabStripHeader() == header)
                tab.ClearValue(c::TabView::TabStripHeaderProperty());
        } catch (...) {}
        header = nullptr;
        tab = nullptr;
    }

    static void Find(x::DependencyObject root, c::Grid& foundGrid,
                     std::vector<c::TabViewItem>& items, bool inList,
                     int& budget) {
        if (!root || --budget <= 0) return;
        if (auto g = root.try_as<c::Grid>(); g && g.Name() == L"TabContainerGrid")
            foundGrid = g;
        if (auto f = root.try_as<x::FrameworkElement>(); f && f.Name() == L"TabListView")
            inList = true;
        if (inList) {
            if (auto item = root.try_as<c::TabViewItem>()) {
                if (item.Visibility() == x::Visibility::Visible) items.push_back(item);
                return;
            }
        }
        const int count = m::VisualTreeHelper::GetChildrenCount(root);
        for (int i = 0; i < count && budget > 0; ++i)
            Find(m::VisualTreeHelper::GetChild(root, i), foundGrid, items, inList, budget);
    }

    static Point Origin(x::UIElement item, x::UIElement relative) {
        return item.TransformToVisual(relative).TransformPoint(Point{0,0});
    }

    void UpdateInline() {
        if (!tab || !header || inlineRejected || !tab.XamlRoot()) return;
        if (tab.TabStripHeader() != header) { ClearInline(); return; }
        c::Grid foundGrid{nullptr};
        std::vector<c::TabViewItem> items;
        int budget = 400;
        Find(tab, foundGrid, items, false, budget);
        if (!foundGrid || items.size() < 2 || items.size() > 4 ||
            tab.ActualWidth() < 720) {
            ClearInline();
            return;
        }
        auto next = items[1];
        // Never replace a pre-existing margin or a native binding.
        if (reserved && (next != anchor || grid != foundGrid ||
                         !SameMargin(anchor.Margin(), appliedMargin)))
            ClearInline();
        if (!reserved) {
            if (next.ReadLocalValue(x::FrameworkElement::MarginProperty()) !=
                x::DependencyProperty::UnsetValue()) return;
            auto last = items.back();
            auto lastPos = Origin(last, foundGrid);
            // Keep room for the group chip, add button and window caption controls.
            if (last.ActualWidth() <= 0 ||
                lastPos.X + last.ActualWidth() + kGap + 200 > foundGrid.ActualWidth())
                return;
            grid = foundGrid;
            anchor = next;
            originalMargin = anchor.Margin();
            appliedMargin = originalMargin;
            appliedMargin.Left += kGap;
            auto chip = x::Markup::XamlReader::Load(kChipXaml).as<x::UIElement>();
            canvas = c::Canvas();
            canvas.IsHitTestVisible(false);
            canvas.HorizontalAlignment(x::HorizontalAlignment::Stretch);
            canvas.VerticalAlignment(x::VerticalAlignment::Stretch);
            c::Grid::SetColumnSpan(canvas, std::max(1u, grid.ColumnDefinitions().Size()));
            c::Grid::SetRowSpan(canvas, std::max(1u, grid.RowDefinitions().Size()));
            c::Canvas::SetZIndex(canvas, 10);
            canvas.Children().Append(chip);
            grid.Children().Append(canvas);
            reserved = true;
            anchor.Margin(appliedMargin);
            // Wait for the real layout to settle before placing the chip.
            canvas.Visibility(x::Visibility::Collapsed);
            return;
        }
        auto previous = items[0];
        auto a = Origin(anchor, grid);
        auto p = Origin(previous, grid);
        auto last = items.back();
        auto l = Origin(last, grid);
        if (a.X - (p.X + previous.ActualWidth()) < 82 ||
            l.X + last.ActualWidth() + 180 > grid.ActualWidth() || a.X < kGap) {
            ClearInline();
            inlineRejected = true; // avoid repeated shifting on an unsupported layout
            return;
        }
        canvas.Visibility(x::Visibility::Visible);
        auto origin = Origin(canvas, grid);
        auto chip = canvas.Children().GetAt(0);
        double left = a.X - origin.X - 86;
        double top = a.Y - origin.Y + (anchor.ActualHeight() - 24) / 2;
        if (left < 0 || top < 0) { ClearInline(); inlineRejected = true; return; }
        c::Canvas::SetLeft(chip, left);
        c::Canvas::SetTop(chip, top);
    }
};

struct Tap;
std::mutex tapMutex;
winrt::com_ptr<Tap> activeTap;
std::atomic<HWND> uiWindow{nullptr};

struct Tap : winrt::implements<Tap, ::IObjectWithSite, ::IVisualTreeServiceCallback> {
    winrt::com_ptr<::IXamlDiagnostics> diagnostics;
    winrt::com_ptr<::IVisualTreeService> service;
    std::mutex nodesMutex;
    std::set<InstanceHandle> nodes;
    std::map<InstanceHandle, Preview> previews;
    HWND window = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring windowClass;
    DWORD uiThread = 0;
    std::atomic_bool detached{false};

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto self = reinterpret_cast<Tap*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Tap*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self) {
            if (msg == kRefresh) {
                if (enabled && !stopping) SetTimer(hwnd, 1, 350, nullptr);
                else { KillTimer(hwnd, 1); self->ClearPreviews(); }
                return 0;
            }
            if (msg == WM_TIMER && wp == 1) {
                if (enabled && !stopping) self->Refresh();
                else { KillTimer(hwnd, 1); self->ClearPreviews(); }
                return 0;
            }
            if (msg == kCleanup) {
                KillTimer(hwnd, 1);
                self->ClearPreviews();
                DestroyWindow(hwnd);
                return 1;
            }
            if (msg == WM_NCDESTROY) {
                KillTimer(hwnd, 1);
                self->ClearPreviews();
                self->window = nullptr;
                HWND expected = hwnd;
                uiWindow.compare_exchange_strong(expected, nullptr);
                self->detached = true;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
        }
        return DefWindowProcW(hwnd,msg,wp,lp);
    }

    void ClearPreviews() noexcept {
        for (auto& entry : previews) entry.second.Clear();
        previews.clear();
    }

    static bool ExplorerTabView(c::TabView const& tab) {
        if (!tab || tab.Name() != L"TabView" || !tab.XamlRoot()) return false;
        x::DependencyObject parent = tab;
        for (int i=0; i<8 && parent; ++i) {
            if (winrt::get_class_name(parent) == L"FileExplorerExtensions.FileExplorerTabControl")
                return true;
            parent = m::VisualTreeHelper::GetParent(parent);
        }
        return false;
    }

    void Refresh() noexcept {
        if (GetCurrentThreadId() != uiThread) return;
        try {
            std::set<InstanceHandle> snapshot;
            { std::lock_guard<std::mutex> lock(nodesMutex); snapshot = nodes; }
            for (auto it=previews.begin(); it!=previews.end();) {
                if (!snapshot.count(it->first) || !it->second.tab.XamlRoot()) {
                    it->second.Clear();
                    it=previews.erase(it);
                } else ++it;
            }
            for (auto id : snapshot) {
                if (!enabled || stopping) break;
                try {
                    auto it = previews.find(id);
                    if (it == previews.end()) {
                        Object object{nullptr};
                        if (FAILED(diagnostics->GetIInspectableFromHandle(
                            id, reinterpret_cast<::IInspectable**>(winrt::put_abi(object)))) || !object)
                            continue;
                        auto tab = object.try_as<c::TabView>();
                        if (!tab || !tab.DispatcherQueue().HasThreadAccess() || !ExplorerTabView(tab))
                            continue;
                        // Refuse to overwrite native/other-mod content or binding.
                        if (tab.TabStripHeader() ||
                            tab.ReadLocalValue(c::TabView::TabStripHeaderProperty()) !=
                            x::DependencyProperty::UnsetValue()) continue;
                        auto& entry = previews[id];
                        entry.tab = tab;
                        entry.header = x::Markup::XamlReader::Load(kHeaderXaml);
                        tab.TabStripHeader(entry.header);
                        it = previews.find(id);
                        Wh_Log(L"Groups preview: native header installed.");
                    }
                    try {
                        it->second.UpdateInline();
                    } catch (...) {
                        it->second.ClearInline();
                        it->second.inlineRejected = true;
                    }
                } catch (...) {
                    auto it=previews.find(id);
                    if (it!=previews.end()) {
                        it->second.Clear();
                        previews.erase(it);
                    }
                }
            }
        } catch (...) {}
    }

    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) noexcept override {
        if (!site) {
            detached = true;
            // Native diagnostics may disconnect independently of Windhawk.
            // Undo UI changes only on the thread which owns the XAML objects.
            if (auto hwnd = uiWindow.load()) PostMessageW(hwnd, kCleanup, 0, 0);
            return S_OK;
        }
        try {
            if (stopping || !enabled) return E_ABORT;
            { std::lock_guard<std::mutex> lock(tapMutex);
              if (activeTap) return E_ABORT; }
            winrt::check_hresult(site->QueryInterface(IID_PPV_ARGS(diagnostics.put())));
            winrt::check_hresult(site->QueryInterface(IID_PPV_ARGS(service.put())));
            uiThread = GetCurrentThreadId();
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&WindowProc), &instance)) return E_FAIL;
            windowClass = L"ExplorerTabHistory.Groups." +
                std::to_wstring(reinterpret_cast<uintptr_t>(instance));
            WNDCLASSW wc{};
            wc.hInstance = instance;
            wc.lpfnWndProc = WindowProc;
            wc.lpszClassName = windowClass.c_str();
            if (!RegisterClassW(&wc)) return HRESULT_FROM_WIN32(GetLastError());
            window = CreateWindowExW(0, windowClass.c_str(), L"", 0, 0,0,0,0,
                HWND_MESSAGE, nullptr, instance, this);
            if (!window) {
                UnregisterClassW(windowClass.c_str(), instance);
                return E_FAIL;
            }
            {
                std::lock_guard<std::mutex> lock(tapMutex);
                if (activeTap) {
                    DestroyWindow(window);
                    UnregisterClassW(windowClass.c_str(), instance);
                    return E_FAIL;
                }
                activeTap.copy_from(this);
                uiWindow.store(window);
            }
            return S_OK;
        } catch (...) { return winrt::to_hresult(); }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return diagnostics ? diagnostics->QueryInterface(iid, out) : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation, VisualElement e,
                                                  VisualMutationType mutation) noexcept override {
        if (stopping || detached) return S_OK;
        try {
            std::lock_guard<std::mutex> lock(nodesMutex);
            if (mutation == Remove) nodes.erase(e.Handle);
            else if (mutation == Add && e.Type &&
                     wcscmp(e.Type, L"Microsoft.UI.Xaml.Controls.TabView") == 0)
                nodes.insert(e.Handle);
        } catch (...) {}
        return S_OK;
    }
};

struct Factory : winrt::implements<Factory, ::IClassFactory> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        if (!enabled || stopping) return E_ABORT;
        try { return winrt::make_self<Tap>().as<::IObjectWithSite>()->QueryInterface(iid, out); }
        catch (...) { return winrt::to_hresult(); }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

BOOL CALLBACK FindOwnExplorerWindow(HWND hwnd, LPARAM data) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    wchar_t cls[40]{};
    if (pid == GetCurrentProcessId() && GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) &&
        wcscmp(cls,L"CabinetWClass") == 0) {
        *reinterpret_cast<BOOL*>(data) = TRUE;
        return FALSE;
    }
    return TRUE;
}

bool OwnExplorerWindow() {
    BOOL found = FALSE;
    EnumWindows(FindOwnExplorerWindow, reinterpret_cast<LPARAM>(&found));
    return found;
}

bool RunWorker(HMODULE self) {
    // No XAML runtime is loaded by this experiment; wait for Explorer's own.
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return true;
    bool attempted = false;
    bool advised = false;
    winrt::com_ptr<Tap> tap;
    while (!stopping) {
        if (enabled && !attempted && OwnExplorerWindow()) {
            auto udk = GetModuleHandleW(L"FrameworkUdk.dll");
            auto xaml = GetModuleHandleW(L"Microsoft.UI.Xaml.dll");
            if (udk && xaml) {
                using InitFn = HRESULT(WINAPI*)(LPCWSTR,DWORD,LPCWSTR,LPCWSTR,CLSID,LPCWSTR);
                auto init = reinterpret_cast<InitFn>(GetProcAddress(udk, "InitializeXamlDiagnosticsEx"));
                wchar_t selfPath[32768]{}, xamlPath[32768]{};
                auto a = GetModuleFileNameW(self,selfPath,ARRAYSIZE(selfPath));
                auto b = GetModuleFileNameW(xaml,xamlPath,ARRAYSIZE(xamlPath));
                attempted = true;
                if (init && a && b && a < ARRAYSIZE(selfPath) && b < ARRAYSIZE(xamlPath)) {
                    HRESULT hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
                    // Bounded search; do not steal a competing diagnostics session.
                    for (unsigned n=1; n<=256 && enabled && !stopping; ++n) {
                        auto endpoint = L"WinUIVisualDiagConnection" + std::to_wstring(n);
                        hr = init(endpoint.c_str(),GetCurrentProcessId(),xamlPath,selfPath,kTapClass,nullptr);
                        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) break;
                    }
                    if (!stopping) Wh_Log(L"Groups preview: diagnostics attach result 0x%08X", hr);
                } else if (!stopping) Wh_Log(L"Groups preview: WinUI diagnostics unavailable.");
            }
        }
        if (!tap) {
            std::lock_guard<std::mutex> lock(tapMutex);
            tap = activeTap;
        }
        if (tap && tap->detached) {
            // Don't reattach to a different diagnostics core in this preview.
            WaitForSingleObject(wake, INFINITE);
            continue;
        }
        if (tap && enabled && !advised) {
            auto callback = tap.as<::IVisualTreeServiceCallback>();
            HRESULT hr = tap->service->AdviseVisualTreeChange(callback.get());
            advised = SUCCEEDED(hr);
            if (!stopping) Wh_Log(L"Groups preview: tree subscription 0x%08X",hr);
            if (advised) PostMessageW(uiWindow.load(), kRefresh, 0, 0);
            else { WaitForSingleObject(wake, 2000); continue; }
        } else if (tap && !enabled && advised) {
            // UI removes only its own elements; no history/session changes.
            PostMessageW(uiWindow.load(), kRefresh, 0, 0);
            auto callback = tap.as<::IVisualTreeServiceCallback>();
            if (SUCCEEDED(tap->service->UnadviseVisualTreeChange(callback.get()))) {
                advised = false;
                std::lock_guard<std::mutex> lock(tap->nodesMutex);
                tap->nodes.clear();
            }
        }
        WaitForSingleObject(wake, (!enabled && !advised) ? INFINITE : 750);
    }
    if (!tap) {
        std::lock_guard<std::mutex> lock(tapMutex);
        tap = activeTap;
    }
    bool safeToRelease = true;
    if (tap) {
        if (advised) {
            auto callback = tap.as<::IVisualTreeServiceCallback>();
            if (FAILED(tap->service->UnadviseVisualTreeChange(callback.get())))
                safeToRelease = false;
        }
        HWND hwnd = uiWindow.load();
        DWORD_PTR result = 0;
        if (hwnd && (!SendMessageTimeoutW(hwnd,kCleanup,0,0,
                SMTO_ABORTIFHUNG|SMTO_BLOCK,3000,&result) || result != 1))
            safeToRelease = false;
        if (!uiWindow.load())
            UnregisterClassW(tap->windowClass.c_str(),tap->instance);
    }
    // When callback removal or UI cleanup fails, retain our module reference
    // until Explorer exits. Never unload code still callable by the UI thread.
    CoUninitialize();
    return safeToRelease;
}

DWORD WINAPI WorkerProc(void* parameter) noexcept {
    HMODULE module = static_cast<HMODULE>(parameter);
    bool safeToRelease = false;
    try { safeToRelease = RunWorker(module); } catch (...) {}
    if (safeToRelease) FreeLibraryAndExitThread(module,0);
    return 0;
}

void ApplySetting() {
    std::lock_guard<std::mutex> lock(lifecycle);
    if (stopping) return;
    enabled = Wh_GetIntSetting(L"enableTabGroups") != 0;
    if (enabled && !worker) {
        wake = CreateEventW(nullptr,FALSE,FALSE,nullptr);
        HMODULE self = nullptr;
        if (wake && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&WorkerProc), &self)) {
            worker = CreateThread(nullptr,0,WorkerProc,self,0,nullptr);
            if (!worker) FreeLibrary(self);
        }
        if (!worker && wake) { CloseHandle(wake); wake=nullptr; }
    }
    if (auto hwnd = uiWindow.load()) PostMessageW(hwnd,kRefresh,0,0);
    if (wake) SetEvent(wake);
}

void Stop() {
    HANDLE thread = nullptr;
    {
        std::lock_guard<std::mutex> lock(lifecycle);
        stopping = true;
        enabled = false;
        thread = worker;
        if (wake) SetEvent(wake);
        if (auto hwnd=uiWindow.load()) PostMessageW(hwnd,kRefresh,0,0);
    }
    if (!thread) return;
    // The worker holds a DLL reference independently until it exits. If Explorer
    // is busy, don't block its shutdown indefinitely or destroy its UI off-thread.
    if (WaitForSingleObject(thread,5000)==WAIT_OBJECT_0) {
        CloseHandle(thread);
        CloseHandle(wake);
        worker=nullptr;
        wake=nullptr;
    } else {
        Wh_Log(L"Groups preview: cleanup timed out; restart Explorer before retesting.");
    }
}
} // namespace native_groups

// combaseapi.h declares this name without the export attribute. Keep the
// explicit export required by the XAML diagnostics loader.
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdll-attribute-on-redeclaration"
#endif
extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(
    REFCLSID clsid, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out=nullptr;
    if (!IsEqualCLSID(clsid,native_groups::kTapClass)) return CLASS_E_CLASSNOTAVAILABLE;
    if (!native_groups::enabled || native_groups::stopping) return E_ABORT;
    try { return winrt::make_self<native_groups::Factory>().as<::IClassFactory>()->QueryInterface(iid,out); }
    catch (...) { return winrt::to_hresult(); }
}
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#endif

static void ApplyNativeGroupsSetting() {
#if EPH_NATIVE_GROUPS
    native_groups::ApplySetting();
#else
    if (Wh_GetIntSetting(L"enableTabGroups"))
        Wh_Log(L"Groups preview: this Windhawk compiler lacks WinUI/XAML diagnostics headers.");
#endif
}
static void StopNativeGroups() {
#if EPH_NATIVE_GROUPS
    native_groups::Stop();
#endif
}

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

    ApplyNativeGroupsSetting();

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
    if (g_isToolModProcessLauncher) {
        ApplyNativeGroupsSetting();
        return;
    }
    RefreshSettings();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) {
        StopNativeGroups();
        return;
    }

    WhTool_ModUninit();
    ExitProcess(0);
}

