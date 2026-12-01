module;

#include <stdafx.h>
#include <d3d9.h>

export module Windowed;

import ComVars;
import Diagnostics;

// Display mode and monitor
//  1. [DISPLAY] WindowedMode picks the display mode. [DISPLAY] Monitor picks the monitor:
//     0 = primary, n = monitor n of ListDisplays (1 = primary, then left to right).
//  2. The monitor is chosen in wsf_main.cpp before any module init. The window, the resolution list and GetDesktopRes follow it.
//  3. The game keeps its own D3D adapter variable (always 0), passed to every adapter call and to CreateDevice.
//     Right after Direct3DCreate9 the hook sets it to the adapter of the chosen monitor.
//  4. When started in a window, the menu (OptionsMenu.ixx) switches window modes and monitors at once.
//     The device stays windowed; only the window's frame, size and place change.
//  5. Switching between exclusive fullscreen and a window, or the monitor in exclusive fullscreen, needs a new device.
//     Those changes apply at the next start.
export int WindowedModeAtStart();
export int MonitorAtStart();
export int WindowedModeRunning();
export int MonitorRunning();
export bool WindowModeLive(int mode);       // switches to mode 1..4 at once; false = only at the next start
export bool MonitorLive(int monitor);       // moves the window to that monitor at once; false = only at the next start
export void WindowPlace(int w, int h);      // frame, size and place for a w x h picture (after a resolution change)
export int RenderScaleRunning();            // back buffer size relative to the window's picture size, in percent (100 = same)
export void RenderScalePresent(uintptr_t esp);   // called right before the game's Present (Timebase.ixx, 0x5D2BC6): filtered shrink
export void RenderScaleBySwapChain(bool on);    // DeviceEx.ixx shrinks into its own FLIPEX swap chain instead

namespace WM
{
    int nModeAtStart = 0, nModeRunning = 0;
    int nScale = 100;                           // [DISPLAY] RenderScale, read at start; window modes only
    bool bBySwapChain = false;                  // the shrink is done by DeviceEx.ixx
    SafetyHookInline shSetSize;                 // 0x5B9A60(w, h): the device's size -> screen size 0x870980 and present parameters
    uint32_t* pParams = nullptr;                // its D3DPRESENT_PARAMETERS 0x86F870 (+0x10 MultiSampleType, +0x18 SwapEffect)
    void __cdecl SetSizeHook(int w, int h)
    {
        shSetSize.unsafe_ccall<void>(w * nScale / 100, h * nScale / 100);
        // The game picks DISCARD when the card offers it (D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD, 0x5B9AB1).
        // With DISCARD, Present takes no source rectangle and the filtered shrink cannot work, so COPY is forced.
        // MSAA needs DISCARD, so with MSAA D3D's own shrink is used.
        if (pParams && pParams[4] == D3DMULTISAMPLE_NONE) pParams[6] = D3DSWAPEFFECT_COPY;
    }

    // D3D shrinks a bigger back buffer into the window without a filter (every n-th pixel), which gains nothing.
    // Fix: back buffer -> window-sized target (linear filter; at 200 % a 2 x 2 average) -> top-left corner of the back buffer.
    // Present then shows only that corner through its source rectangle (the swap effect is COPY, see SetSizeHook).
    IDirect3DSurface9* shrinkRT = nullptr;
    RECT shrinkRect = {};
    void ReleaseShrink() { if (shrinkRT) { shrinkRT->Release(); shrinkRT = nullptr; } }
    void Shrink(uintptr_t esp)
    {
        IDirect3DDevice9* device = Direct3DDevice;
        if (!device || !WindowedModeWrapper::GameHWND) return;
        RECT client;
        if (!GetClientRect(WindowedModeWrapper::GameHWND, &client) || client.right <= 0 || client.bottom <= 0) return;
        IDirect3DSwapChain9* chain = nullptr;
        if (FAILED(device->GetSwapChain(0, &chain))) return;
        D3DPRESENT_PARAMETERS pp = {};
        IDirect3DSurface9* bb = nullptr;
        const bool ok = SUCCEEDED(chain->GetPresentParameters(&pp)) && pp.SwapEffect == D3DSWAPEFFECT_COPY &&
                        SUCCEEDED(chain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb));
        chain->Release();
        static bool logged = false;   // log the shrink result once
        if (!ok)
        {
            if (!logged) { logged = true; DiagNote("Windowed: render scale - swap effect %u (MSAA?): D3D's own unfiltered shrink", unsigned(pp.SwapEffect)); }
            if (bb) bb->Release();
            return;
        }                     // MSAA: DISCARD, no source rectangle, so D3D's own shrink
        const UINT w = UINT(client.right), h = UINT(client.bottom);
        if (w < pp.BackBufferWidth && h <= pp.BackBufferHeight)
        {
            D3DSURFACE_DESC d = {};
            if (shrinkRT && (FAILED(shrinkRT->GetDesc(&d)) || d.Width != w || d.Height != h)) ReleaseShrink();
            if (!shrinkRT) device->CreateRenderTarget(w, h, pp.BackBufferFormat, D3DMULTISAMPLE_NONE, 0, FALSE, &shrinkRT, nullptr);
            shrinkRect = { 0, 0, LONG(w), LONG(h) };
            const HRESULT a = shrinkRT ? device->StretchRect(bb, nullptr, shrinkRT, nullptr, D3DTEXF_LINEAR) : E_FAIL;
            const HRESULT b = SUCCEEDED(a) ? device->StretchRect(shrinkRT, nullptr, bb, &shrinkRect, D3DTEXF_POINT) : E_FAIL;
            if (SUCCEEDED(b)) *reinterpret_cast<const RECT**>(esp + 4) = &shrinkRect;     // Present(pSourceRect, ...)
            if (!logged)
            {
                logged = true;
                DiagNote("Windowed: render scale - %ux%u shrunk into the window %ux%u: %s (0x%08lX, 0x%08lX)", pp.BackBufferWidth, pp.BackBufferHeight,
                         w, h, SUCCEEDED(b) ? "on" : "FAILED", a, b);
            }
        }
        bb->Release();
    }
    int nMonitorAtStart = 0, nMonitorRunning = 0;

    void SetFlags(int mode)
    {
        WindowedModeWrapper::bScaleWindow = mode == 4 || mode == 5;
        WindowedModeWrapper::bEnableWindowResize = mode == 3;
        WindowedModeWrapper::bBorderlessWindowed = !(mode == 2 || mode == 3);
    }

    // Sets frame, size and place for a w x h picture (0 x 0 = the device's back buffer), centred on the target monitor.
    //  - Borderless fullscreen fills the monitor at the picture's aspect ratio.
    //  - A window keeps the picture's size, but never exceeds the monitor's work area (frame and taskbar included).
    //    Otherwise a screen-sized window looks like borderless fullscreen with its title bar off screen.
    // Frame size at the target monitor's scaling. The process is per-monitor DPI aware (wsf_main.cpp), and plain
    // AdjustWindowRectEx uses the primary monitor's scaling, so on a monitor with another one the client size came out wrong.
    void AdjustFrame(RECT* r, LONG style, LONG exStyle)
    {
        using AdjustFn = BOOL(WINAPI*)(RECT*, DWORD, BOOL, DWORD, UINT);
        using MonitorDpiFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static auto adjust = reinterpret_cast<AdjustFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
        static auto monitorDpi = reinterpret_cast<MonitorDpiFn>(GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor"));
        UINT dx = 0, dy = 0;
        if (adjust && monitorDpi && SUCCEEDED(monitorDpi(GetTargetMonitor(), 0, &dx, &dy)) && dx)   // 0 = MDT_EFFECTIVE_DPI
            adjust(r, style, FALSE, exStyle, dx);
        else
            AdjustWindowRectEx(r, style, FALSE, exStyle);
    }

    void Place(int w = 0, int h = 0)
    {
        using namespace WindowedModeWrapper;
        if (!GameHWND) return;
        if (w <= 0 || h <= 0)
        {
            IDirect3DDevice9* device = Direct3DDevice;
            IDirect3DSwapChain9* chain = nullptr;
            if (!device || FAILED(device->GetSwapChain(0, &chain))) return;
            D3DPRESENT_PARAMETERS pp = {};
            const bool ok = SUCCEEDED(chain->GetPresentParameters(&pp));
            chain->Release();
            if (!ok || !pp.BackBufferWidth || !pp.BackBufferHeight) return;
            w = int(pp.BackBufferWidth) * 100 / nScale; h = int(pp.BackBufferHeight) * 100 / nScale;   // the picture size, without RenderScale
        }

        LONG style = GetWindowLong(GameHWND, GWL_STYLE) & ~(WS_HSCROLL | WS_VSCROLL);
        if (bBorderlessWindowed) style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
        else
        {
            style |= WS_CAPTION | WS_MINIMIZEBOX | WS_SYSMENU;
            style = bEnableWindowResize ? style | (WS_MAXIMIZEBOX | WS_THICKFRAME) : style & ~(WS_MAXIMIZEBOX | WS_THICKFRAME);
        }
        const LONG exStyle = GetWindowLong(GameHWND, GWL_EXSTYLE);
        RECT frame = { 0, 0, 0, 0 };
        AdjustFrame(&frame, style, exStyle);

        MONITORINFO mi = { sizeof(MONITORINFO) };
        GetMonitorInfo(GetTargetMonitor(), &mi);
        const RECT area = bScaleWindow ? mi.rcMonitor : mi.rcWork;
        const int areaW = area.right - area.left - (frame.right - frame.left), areaH = area.bottom - area.top - (frame.bottom - frame.top);
        const float fit = (std::min)(float(areaW) / w, float(areaH) / h);
        if (bScaleWindow || fit < 1.0f) { w = int(w * fit + 0.5f); h = int(h * fit + 0.5f); }
        desiredClientWidth = w; desiredClientHeight = h;

        SetWindowLong(GameHWND, GWL_STYLE, style);
        RECT r = { 0, 0, w, h };
        AdjustFrame(&r, style, exStyle);
        const int outerW = r.right - r.left, outerH = r.bottom - r.top;
        SetWindowPos(GameHWND, nullptr, area.left + (area.right - area.left - outerW) / 2, area.top + (area.bottom - area.top - outerH) / 2,
                     outerW, outerH, SWP_NOZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
}

int WindowedModeAtStart() { return WM::nModeAtStart; }
int MonitorAtStart() { return WM::nMonitorAtStart; }
int WindowedModeRunning() { return WM::nModeRunning; }
int RenderScaleRunning() { return WM::nScale; }
void RenderScalePresent(uintptr_t esp) { if (WM::nScale != 100 && !WM::bBySwapChain) WM::Shrink(esp); }
void RenderScaleBySwapChain(bool on) { WM::bBySwapChain = on; if (on) WM::ReleaseShrink(); }
int MonitorRunning() { return WM::nMonitorRunning; }

void WindowPlace(int w, int h)
{
    if (WM::nModeRunning) WM::Place(w, h);
}

bool WindowModeLive(int mode)
{
    if (!WM::nModeAtStart || !mode || !WindowedModeWrapper::GameHWND) return false;
    WM::SetFlags(mode);
    WM::Place();
    WM::nModeRunning = mode;
    return true;
}

bool MonitorLive(int monitor)
{
    if (!WM::nModeAtStart || !WindowedModeWrapper::GameHWND) return false;
    HMONITOR target = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    for (const auto& d : ListDisplays())
        if (monitor > 0 && d.number == monitor) target = d.monitor;
    SetTargetMonitor(target);
    WM::Place();
    WM::nMonitorRunning = monitor;
    return true;
}

class Windowed
{
public:
    Windowed()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            int32_t nWindowedMode = iniReader.ReadInteger("DISPLAY", "WindowedMode", 0);
            WM::nModeAtStart = WM::nModeRunning = nWindowedMode;
            WM::nMonitorAtStart = WM::nMonitorRunning = iniReader.ReadInteger("DISPLAY", "Monitor", 0);

            if (WM::nMonitorAtStart > 0)
            {
                const HMONITOR target = GetTargetMonitor();
                auto [w, h] = GetDesktopRes();
                auto pD3D = hook::pattern("A3 ? ? ? ? 8B 08 50 FF 51 38 E8");                     // 0x5D2512 mov [g_D3D], eax
                auto pAdapter = hook::pattern("8B 15 ? ? ? ? 6A 01 52 50 FF 51 40");              // 0x5B9B8B CreateDevice(adapter, HAL, ...)
                if (target == MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY))
                    DiagNote("Monitor: %d is the primary or not connected - the primary (%dx%d)", WM::nMonitorAtStart, w, h);
                else if (!pD3D.empty() && !pAdapter.empty())
                {
                    static UINT* adapter = *pAdapter.get_first<UINT*>(2);                       // 0x8709AC
                    static SafetyHookMid adapterHook = safetyhook::create_mid(pD3D.get_first(5), [](SafetyHookContext& regs)
                    {
                        auto* d3d = reinterpret_cast<IDirect3D9*>(regs.eax);
                        for (UINT i = 0, n = d3d->GetAdapterCount(); i < n; ++i)
                            if (d3d->GetAdapterMonitor(i) == GetTargetMonitor())
                            {
                                *adapter = i;
                                *reinterpret_cast<UINT*>(regs.esp) = i;                         // GetDeviceCaps' adapter, pushed just before
                                DiagNote("Monitor: D3D adapter %u", i);
                                break;
                            }
                    });
                    DiagNote("Monitor: %d (%dx%d)", WM::nMonitorAtStart, w, h);
                }
                else DiagNote("Monitor: %d OFF - the D3D init is not the game's v1.2 code", WM::nMonitorAtStart);
            }

            if (nWindowedMode)
            {
                switch (nWindowedMode)
                {
                    case 5:   // old "stretched" value, treated as borderless fullscreen
                    case 4:
                        WindowedModeWrapper::bScaleWindow = true;
                        break;
                    case 3:
                        WindowedModeWrapper::bEnableWindowResize = true;
                    case 2:
                        WindowedModeWrapper::bBorderlessWindowed = false;
                        break;
                    default:
                        break;
                }

                dwWindowedMode = 1;

                // Render scale: the device renders larger than the window, and the picture is shrunk into it at Present.
                WM::nScale = std::clamp(iniReader.ReadInteger("DISPLAY", "RenderScale", 100), 100, 200);
                if (WM::nScale != 100)
                {
                    auto size = hook::pattern("57 33 C0 B9 0E 00 00 00 BF ? ? ? ? F3 AB A1");                               // 0x5B9A60
                    if (size.size() == 1 && (WM::shSetSize = safetyhook::create_inline(size.get_first(), WM::SetSizeHook)))
                    {
                        WM::pParams = *size.get_first<uint32_t*>(9);                                                      // mov edi, 0x86F870
                        WFP::onBeforeReset() += []() { WM::ReleaseShrink(); };
                        DiagNote("Windowed: render scale %d %% (the picture renders larger and is shrunk into the window with a filter)", WM::nScale);
                    }
                    else { DiagNote("Windowed: render scale OFF - the device setup is not the game's v1.2 code"); WM::nScale = 100; }
                }

                auto hooks = IATHook::Replace(GetModuleHandleA(NULL), "USER32.DLL",
                    std::forward_as_tuple("CreateWindowExA", WindowedModeWrapper::CreateWindowExA_Hook),
                    std::forward_as_tuple("CreateWindowExW", WindowedModeWrapper::CreateWindowExW_Hook),
                    std::forward_as_tuple("SetWindowLongA", WindowedModeWrapper::SetWindowLongA_Hook),
                    std::forward_as_tuple("SetWindowLongW", WindowedModeWrapper::SetWindowLongW_Hook),
                    std::forward_as_tuple("AdjustWindowRect", WindowedModeWrapper::AdjustWindowRect_Hook),
                    std::forward_as_tuple("AdjustWindowRectEx", WindowedModeWrapper::AdjustWindowRectEx_Hook),
                    std::forward_as_tuple("SetWindowPos", WindowedModeWrapper::SetWindowPos_Hook)//,
                    //std::forward_as_tuple("ShowCursor", WindowedModeWrapper::ShowCursor_Hook)
                );

                if (hooks.empty())
                {
                    static auto IsCallerFromModule = [](HMODULE hModule) -> bool
                    {
                        for (const auto& entry : std::stacktrace::current(1, 4))
                        {
                            HMODULE hCaller = NULL;
                            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCSTR)entry.native_handle(), &hCaller) && hCaller == hModule)
                                return true;
                        }
                        return false;
                    };

                    static SafetyHookInline shCreateWindowExA = {};
                    shCreateWindowExA = safetyhook::create_inline(CreateWindowExA, static_cast<decltype(&CreateWindowExA)>([](DWORD dw, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) -> HWND
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::CreateWindowExA_Hook(dw, cls, name, style, x, y, w, h, parent, menu, inst, param);
                        return shCreateWindowExA.stdcall<HWND>(dw, cls, name, style, x, y, w, h, parent, menu, inst, param);
                    }));

                    static SafetyHookInline shCreateWindowExW = {};
                    shCreateWindowExW = safetyhook::create_inline(CreateWindowExW, static_cast<decltype(&CreateWindowExW)>([](DWORD dw, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) -> HWND
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::CreateWindowExW_Hook(dw, cls, name, style, x, y, w, h, parent, menu, inst, param);
                        return shCreateWindowExW.stdcall<HWND>(dw, cls, name, style, x, y, w, h, parent, menu, inst, param);
                    }));

                    static SafetyHookInline shSetWindowLongA = {};
                    shSetWindowLongA = safetyhook::create_inline(SetWindowLongA, static_cast<decltype(&SetWindowLongA)>([](HWND hWnd, int idx, LONG val) -> LONG
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::SetWindowLongA_Hook(hWnd, idx, val);
                        return shSetWindowLongA.stdcall<LONG>(hWnd, idx, val);
                    }));

                    static SafetyHookInline shSetWindowLongW = {};
                    shSetWindowLongW = safetyhook::create_inline(SetWindowLongW, static_cast<decltype(&SetWindowLongW)>([](HWND hWnd, int idx, LONG val) -> LONG
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::SetWindowLongW_Hook(hWnd, idx, val);
                        return shSetWindowLongW.stdcall<LONG>(hWnd, idx, val);
                    }));

                    static SafetyHookInline shAdjustWindowRect = {};
                    shAdjustWindowRect = safetyhook::create_inline(AdjustWindowRect, static_cast<decltype(&AdjustWindowRect)>([](LPRECT rect, DWORD style, BOOL menu) -> BOOL
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::AdjustWindowRect_Hook(rect, style, menu);
                        return shAdjustWindowRect.stdcall<BOOL>(rect, style, menu);
                    }));

                    static SafetyHookInline shAdjustWindowRectEx = {};
                    shAdjustWindowRectEx = safetyhook::create_inline(AdjustWindowRectEx, static_cast<decltype(&AdjustWindowRectEx)>([](LPRECT rect, DWORD style, BOOL menu, DWORD exstyle) -> BOOL
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::AdjustWindowRectEx_Hook(rect, style, menu, exstyle);
                        return shAdjustWindowRectEx.stdcall<BOOL>(rect, style, menu, exstyle);
                    }));

                    static SafetyHookInline shSetWindowPos = {};
                    shSetWindowPos = safetyhook::create_inline(SetWindowPos, static_cast<decltype(&SetWindowPos)>([](HWND hWnd, HWND insert, int x, int y, int cx, int cy, UINT flags) -> BOOL
                    {
                        if (IsCallerFromModule(GetModuleHandleA(NULL)))
                            return WindowedModeWrapper::SetWindowPos_Hook(hWnd, insert, x, y, cx, cy, flags);
                        return shSetWindowPos.stdcall<BOOL>(hWnd, insert, x, y, cx, cy, flags);
                    }));
                }

                auto pattern = hook::pattern("B9 ? ? ? ? E8 ? ? ? ? 84 C0 75 ? A1 ? ? ? ? 85 C0 74 ? 6A");
                static auto ShowCursorHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
                {
                    WindowedModeWrapper::ShowCursor_Hook(FALSE);
                });
            }
        };
    }
} Windowed;