#include "stdafx.h"
#include "d3d9.h"

import ComVars;

std::once_flag of;

void MainLoop()
{
    std::call_once(of, []()
    {
        WFP::onGameInitEvent().executeAll();
    });

    WFP::onGameProcessEvent().executeAll();

    static bool oldMenuState = GameFlowManager::IsPaused();
    bool curMenuState = GameFlowManager::IsPaused();
    if (curMenuState != oldMenuState)
    {
        if (curMenuState)
            WFP::onMenuEnterEvent().executeAll();
        else
            WFP::onMenuExitEvent().executeAll();
    }
    oldMenuState = curMenuState;
    if (curMenuState)
        WFP::onMenuDrawingEvent().executeAll();
}

void Init()
{
    auto pattern = hook::pattern("A1 ? ? ? ? 68 ? ? ? ? 50 FF 15");
    hWnd.SetAddress(*pattern.get_first<HWND*>(1));
    WindowRect.SetAddress(*pattern.get_first<tagRECT*>(6));

    pattern = hook::pattern("A1 ? ? ? ? 33 FF 3B C7 74 ? A1");
    dwWindowedMode.SetAddress(*pattern.get_first<uint32_t*>(1));

    pattern = find_pattern("A1 ? ? ? ? 56 8B F0 75", "A1 ? ? ? ? 83 F8 ? 74 ? 40");
    g_RacingResolution.SetAddress(*pattern.get_first<int*>(1));

    pattern = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? A3 ? ? ? ? E8");
    static auto MainLoopHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        MainLoop();
    });

    pattern = hook::pattern("A1 ? ? ? ? 3B C3 74 ? ? ? 75");
    GameFlowManager::pRaceCoordinator = *pattern.get_first<int**>(1);

    pattern = hook::pattern("A0 ? ? ? ? 84 C0 74 ? C6 05 ? ? ? ? ? E9");
    bExitFEOptionsSystem.SetAddress(*pattern.get_first<uint8_t*>(1));

    pattern = hook::pattern("8B 0D ? ? ? ? 3B CB 74 ? E8 ? ? ? ? 83 FF");
    cFEng::pInstance = *pattern.get_first<void**>(2);
    cFEng::MakeLoadedPackagesDirty = (decltype(cFEng::MakeLoadedPackagesDirty))injector::GetBranchDestination(pattern.get_first(10)).as_int();

    // actualDeltaTime is set by Timebase.ixx (its Delta hook at 0x5812ED).

    pattern = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? 85 C0 74 ? ? ? 50 FF 51");
    static auto BeforeResetHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        WFP::onBeforeReset().executeAll();
    });

    pattern = hook::pattern("A1 ? ? ? ? ? ? 83 C4 ? 50 FF 92");
    Direct3DDevice.SetAddress(*pattern.get_first<IDirect3DDevice9**>(1));
    static auto BeforeEndSceneHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        WFP::onEndScene().executeAll();
    });

    // Real pixels before anything asks for a monitor's size. Without it Windows scales GetMonitorInfo by the display
    // scaling (2560x1440 at 150 % reads 1707x960) while EnumDisplaySettings lists the real modes, so the desktop size
    // is not found in the mode list. Per monitor, so a second screen with another scaling reads right too.
    // (looked up by name: targetver.h keeps the Windows headers below Windows 10)
    if (auto setDpi = reinterpret_cast<BOOL(WINAPI*)(HANDLE)>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")))
        setDpi(reinterpret_cast<HANDLE>(-4));   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2

    // Pick the monitor first. The window, the resolution list and the desktop size all follow it.
    // [DISPLAY] Monitor: 0 = primary display.
    if (const int monitor = CIniReader(WSF_INI).ReadInteger("DISPLAY", "Monitor", 0); monitor > 0)
        for (const auto& d : ListDisplays())
            if (d.number == monitor) SetTargetMonitor(d.monitor);

    WFP::onInitEvent().executeAll();
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);   // once, after every start-up patch

    static auto futures = WFP::onInitEventAsync().executeAllAsync();

    WFP::onGameInitEvent() += []()
    {
        for (auto& f : futures.get())
            f.wait();
        futures.get().clear();
    };
}

// Stand-alone build (NFSU2UltimateFix.asi with Timebase.ixx).
extern "C" void WidescreenFix_Init()
{
    std::call_once(CallbackHandler::flag, []()
    {
        CallbackHandler::RegisterCallbackAtGetSystemTimeAsFileTime(Init, hook::pattern("C7 00 80 02 00 00 C7 01 E0 01 00 00"));
    });
}

extern "C" __declspec(dllexport) void InitializeASI()
{
    WidescreenFix_Init();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        if (!IsUALPresent()) { InitializeASI(); }
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        WFP::onShutdownEvent().executeAll();
    }
    return TRUE;
}
