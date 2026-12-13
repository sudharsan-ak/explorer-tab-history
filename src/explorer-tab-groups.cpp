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
// @windhawk-module implementation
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

