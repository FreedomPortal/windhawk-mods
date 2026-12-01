// ==WindhawkMod==
// @id              taskbar-instant-autohide
// @name            Taskbar instant auto-hide
// @description     Hides the auto-hidden taskbar right after the pointer leaves it, also while an app flashes, but keeps it up for thumbnails and menus
// @version         1.1
// @author          Faci Labs
// @github          https://github.com/FreedomPortal
// @include         explorer.exe
// @compilerOptions -luser32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Taskbar instant auto-hide

![Demo](https://raw.githubusercontent.com/FreedomPortal/asset-hosting/refs/heads/main/taskbar-instant-autohide.gif)

For Windows' *Automatically hide the taskbar* (turn it on first).

1. **No wait after the pointer leaves.** Explorer's auto-hide timer is
   shortened to the *Hide delay*.
2. **Flashing apps don't hold the taskbar up.** Windows keeps the taskbar
   shown while a taskbar button flashes for attention. The mod lets it hide
   anyway (the button still flashes when you bring the taskbar back).
3. **Thumbnails, jump lists and menus still keep it up.** While the pointer
   is on a taskbar popup (thumbnail preview, jump list...), a taskbar menu is
   open or the taskbar itself is active, the taskbar stays.
4. **Keep-open range.** An optional margin around the taskbar and its popups
   (for mods that animate or resize them, like *Dock Animation*): the
   taskbar stays while the pointer is inside it. Bigger = steadier, but the
   taskbar hides a little later after you move away.

Part 2 uses Explorer's symbols (`CTaskListWnd::PermitAutoHide`, in
taskbar.dll on Windows 11 and explorer.exe on Windows 10); Windhawk
downloads them the first time. If they can't be found, the rest still works.

Don't run it together with *Better Taskbar Autohide*: both change the same
Explorer check.

If the taskbar still lingers right after enabling the mod, turn auto-hide off
and on once in Windows' taskbar settings (Explorer set its timer before the
mod loaded).

## Credits
Part 2 builds on **Better Taskbar Autohide** (`taskbar-autohide-better`) by
[Cirn09](https://github.com/Cirn09) ([blog](https://blog.cirn09.xyz/)): the
idea of hooking `CTaskListWnd::PermitAutoHide`, and the symbol names used
here. Thank you!
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- hideDelay: 0
  $name: Hide delay (ms)
  $description: Wait after the pointer leaves the taskbar. 0 = as fast as Windows allows (about 10 ms).
- keepRange: 0
  $name: Keep-open range (px)
  $description: Extra margin around the taskbar and its popups (thumbnails, jump lists) where the pointer still keeps the taskbar up. Helps with mods that move or resize them, like Dock Animation. 0 = no margin. Scales with display scaling.
- hideWhenAppFlashes: true
  $name: Hide even while an app flashes for attention
- keepForPopups: true
  $name: Keep the taskbar up while a thumbnail, jump list or menu is in use
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <windhawk_utils.h>

// Explorer's auto-hide timer on every taskbar (Windows 11, tested).
constexpr UINT_PTR kHideTimerId = 2;

struct {
    int hideDelay;
    int keepRange;
    bool hideWhenAppFlashes;
    bool keepForPopups;
} g_settings;

static bool ClassIs(HWND hwnd, const wchar_t* name) {
    WCHAR cls[64];
    return hwnd && GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) &&
           wcscmp(cls, name) == 0;
}

static bool IsTaskbarWindow(HWND hwnd) {
    return ClassIs(hwnd, L"Shell_TrayWnd") ||
           ClassIs(hwnd, L"Shell_SecondaryTrayWnd");
}

// --- Taskbar UI detection ------------------------------------------------
// Only windows of the taskbar's own threads count, so Explorer dialogs
// (Properties, Run, copy progress, folder windows) never keep it up.

struct TaskbarThreads {
    DWORD ids[8];
    int count;

    bool Has(DWORD id) const {
        for (int i = 0; i < count; i++) {
            if (ids[i] == id) {
                return true;
            }
        }
        return false;
    }
    void Add(HWND hwnd) {
        DWORD id = GetWindowThreadProcessId(hwnd, nullptr);
        if (id && !Has(id) && count < (int)ARRAYSIZE(ids)) {
            ids[count++] = id;
        }
    }
};

static TaskbarThreads GetTaskbarThreads() {
    TaskbarThreads t = {};
    t.Add(FindWindowW(L"Shell_TrayWnd", nullptr));
    HWND hwnd = nullptr;
    while ((hwnd = FindWindowExW(nullptr, hwnd, L"Shell_SecondaryTrayWnd",
                                 nullptr))) {
        t.Add(hwnd);
    }
    return t;
}

static bool OnTaskbarThread(const TaskbarThreads& t, HWND hwnd) {
    return hwnd && t.Has(GetWindowThreadProcessId(hwnd, nullptr));
}

static bool PointerOverTaskbar(POINT pt) {
    HWND hwnd = WindowFromPoint(pt);
    HWND root = hwnd ? GetAncestor(hwnd, GA_ROOT) : nullptr;
    return IsTaskbarWindow(root);
}

struct RangeScan {
    POINT pt;
    bool found;
};

static BOOL CALLBACK RangeProc(HWND hwnd, LPARAM lParam) {
    RangeScan* scan = (RangeScan*)lParam;
    RECT rc;
    if (!IsWindowVisible(hwnd) || !GetWindowRect(hwnd, &rc) ||
        IsRectEmpty(&rc)) {
        return TRUE;
    }
    // Skip big invisible host windows that cover much of a screen.
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST), &mi)) {
        LONGLONG area = (LONGLONG)(rc.right - rc.left) * (rc.bottom - rc.top);
        LONGLONG mon = (LONGLONG)(mi.rcMonitor.right - mi.rcMonitor.left) *
                       (mi.rcMonitor.bottom - mi.rcMonitor.top);
        if (area * 2 > mon) {
            return TRUE;
        }
    }
    UINT dpi = GetDpiForWindow(hwnd);
    int range = MulDiv(g_settings.keepRange, dpi ? dpi : 96, 96);
    InflateRect(&rc, range, range);
    if (PtInRect(&rc, scan->pt)) {
        scan->found = true;
        return FALSE;
    }
    return TRUE;
}

// Should the taskbar stay up even though the pointer isn't on it?
// Cheapest checks first; the window scan only runs with a keep-open range.
static bool TaskbarUiInUse(POINT pt) {
    TaskbarThreads t = GetTaskbarThreads();
    if (!t.count) {
        return false;
    }

    // The taskbar or one of its popups is active (jump list, overflow...).
    if (OnTaskbarThread(t, GetForegroundWindow())) {
        return true;
    }

    // Pointer on a taskbar popup (thumbnail, jump list...).
    HWND under = WindowFromPoint(pt);
    if (OnTaskbarThread(t, under ? GetAncestor(under, GA_ROOT) : nullptr)) {
        return true;
    }

    // A taskbar menu is open.
    HWND menu = nullptr;
    while ((menu = FindWindowExW(nullptr, menu, L"#32768", nullptr))) {
        if (IsWindowVisible(menu) && OnTaskbarThread(t, menu)) {
            return true;
        }
    }

    // Keep-open range around the taskbar threads' windows.
    if (g_settings.keepRange > 0) {
        RangeScan scan = {pt, false};
        for (int i = 0; i < t.count && !scan.found; i++) {
            EnumThreadWindows(t.ids[i], RangeProc, (LPARAM)&scan);
        }
        if (scan.found) {
            return true;
        }
    }
    return false;
}

// --- Part 1: shorter auto-hide timer -------------------------------------

using SetTimer_t = decltype(&SetTimer);
SetTimer_t SetTimer_Original;

UINT_PTR WINAPI SetTimer_Hook(HWND hWnd,
                              UINT_PTR nIDEvent,
                              UINT uElapse,
                              TIMERPROC lpTimerFunc) {
    if (nIDEvent == kHideTimerId && IsTaskbarWindow(hWnd)) {
        UINT wanted = g_settings.hideDelay < USER_TIMER_MINIMUM
                          ? USER_TIMER_MINIMUM
                          : (UINT)g_settings.hideDelay;
        if (wanted < uElapse) {
            uElapse = wanted;
        }
    }
    return SetTimer_Original(hWnd, nIDEvent, uElapse, lpTimerFunc);
}

// Each tick of the hide timer: skip it while taskbar UI is in use, so the
// short interval never hides the taskbar under a thumbnail or jump list.
using DispatchMessageW_t = decltype(&DispatchMessageW);
DispatchMessageW_t DispatchMessageW_Original;

LRESULT WINAPI DispatchMessageW_Hook(const MSG* msg) {
    if (msg && msg->message == WM_TIMER && msg->wParam == kHideTimerId &&
        g_settings.keepForPopups && IsTaskbarWindow(msg->hwnd)) {
        POINT pt;
        // On the taskbar itself, Explorer's own check keeps it up.
        if (GetCursorPos(&pt) && !PointerOverTaskbar(pt) &&
            TaskbarUiInUse(pt)) {
            return 0;
        }
    }
    return DispatchMessageW_Original(msg);
}

// --- Part 2: flashing apps don't hold the taskbar up ---------------------
// Approach and symbol names from "Better Taskbar Autohide"
// (taskbar-autohide-better) by Cirn09, https://github.com/Cirn09

// x86 symbol is __stdcall (this on the stack); x64 has one convention.
using PermitAutoHide_t = BOOL(__stdcall*)(void* pThis);
PermitAutoHide_t PermitAutoHide_Original;

BOOL __stdcall PermitAutoHide_Hook(void* pThis) {
    BOOL permit = PermitAutoHide_Original(pThis);
    if (permit || !g_settings.hideWhenAppFlashes) {
        return permit;
    }
    POINT pt;
    if (g_settings.keepForPopups && GetCursorPos(&pt) &&
        (PointerOverTaskbar(pt) || TaskbarUiInUse(pt))) {
        return permit;
    }
    return TRUE;
}

static void HookPermitAutoHide() {
    // Windows 11: taskbar.dll.
    WindhawkUtils::SYMBOL_HOOK taskbarDllHooks[] = {
        {{
             L"public: virtual int __cdecl CTaskListWnd::PermitAutoHide(void)",
             L"public: virtual int __stdcall CTaskListWnd::PermitAutoHide(void)",
         },
         (void**)&PermitAutoHide_Original,
         (void*)PermitAutoHide_Hook},
    };
    // Windows 10: explorer.exe itself.
    WindhawkUtils::SYMBOL_HOOK explorerExeHooks[] = {
        {{
             L"public: virtual int __cdecl CTaskListWnd::PermitAutoHide(void)",
             L"public: virtual int __stdcall CTaskListWnd::PermitAutoHide(void)",
         },
         (void**)&PermitAutoHide_Original,
         (void*)PermitAutoHide_Hook},
    };

    bool hooked;
    HMODULE taskbarDll =
        LoadLibraryExW(L"taskbar.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (taskbarDll) {
        hooked = WindhawkUtils::HookSymbols(taskbarDll, taskbarDllHooks,
                                            ARRAYSIZE(taskbarDllHooks));
    } else {
        hooked = WindhawkUtils::HookSymbols(GetModuleHandleW(nullptr),
                                            explorerExeHooks,
                                            ARRAYSIZE(explorerExeHooks));
    }
    if (hooked) {
        Wh_Log(L"PermitAutoHide hooked");
    } else {
        Wh_Log(L"PermitAutoHide not found; flashing apps will still hold "
               L"the taskbar up");
    }
}

// --- Mod entry points ----------------------------------------------------

static void LoadSettings() {
    g_settings.hideDelay = Wh_GetIntSetting(L"hideDelay");
    if (g_settings.hideDelay < 0) {
        g_settings.hideDelay = 0;
    }
    g_settings.keepRange = Wh_GetIntSetting(L"keepRange");
    if (g_settings.keepRange < 0) {
        g_settings.keepRange = 0;
    } else if (g_settings.keepRange > 300) {
        g_settings.keepRange = 300;
    }
    g_settings.hideWhenAppFlashes = Wh_GetIntSetting(L"hideWhenAppFlashes");
    g_settings.keepForPopups = Wh_GetIntSetting(L"keepForPopups");
}

BOOL Wh_ModInit() {
    Wh_Log(L"Init");
    LoadSettings();
    WindhawkUtils::SetFunctionHook(SetTimer, SetTimer_Hook,
                                   &SetTimer_Original);
    WindhawkUtils::SetFunctionHook(DispatchMessageW, DispatchMessageW_Hook,
                                   &DispatchMessageW_Original);
    HookPermitAutoHide();
    return TRUE;
}

void Wh_ModUninit() {
    Wh_Log(L"Uninit");
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}
