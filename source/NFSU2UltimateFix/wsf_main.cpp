#include "stdafx.h"
#include "d3d9.h"

import ComVars;
import Diagnostics;

std::once_flag of;

// The xinput tables (Input.ixx, global module fragment) declare the game's hash under this name.
int bStringHash(const char* str) { return static_cast<int>(StringHash(str)); }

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

// Game data several modules read (ComVars, namespace Game). Each comes from one instruction that uses it and must be
// the v1.2 address. One that is not found stays nullptr; the features that read it check that and stay off.
void ResolveGameData()
{
    PatternCheck chk("Game data");
    auto operand = [&](const char* what, const char* pat, ptrdiff_t at, uintptr_t v12, uint8_t** site = nullptr) -> uintptr_t
    {
        auto p = hook::pattern(pat);
        if (!chk.Need(p, what)) return 0;
        const uintptr_t v = *p.get_first<uintptr_t>(at);
        if (v != v12) { chk.Miss(what); return 0; }
        if (site) *site = p.get_first<uint8_t>();
        return v;
    };
    Game::pGameFlowState = reinterpret_cast<int*>(operand("GameFlow state", "DB 44 24 1C D8 0D ? ? ? ? D8 1D ? ? ? ? DF E0 F6 C4 41 75 0D 83 3D ? ? ? ? 03", 0x19, 0x8654A4));   // 0x50B4A8 (RenderCursor)
    Game::pRaceMode = reinterpret_cast<int*>(operand("race mode", "8B 0D ? ? ? ? 85 C9 75 06 B8 03 00 00 00 C3", 2, 0x89E7B0));                                   // 0x4A7C40
    Game::pPlayers = reinterpret_cast<uintptr_t*>(operand("player list", "8B 0D ? ? ? ? 0F B6 71 21", 2, 0x8900B4));                                               // 0x403D19
    Game::pRealTimeElapsed = reinterpret_cast<float*>(operand("RealTimeElapsed", "D9 05 ? ? ? ? 50 D8 0D ? ? ? ? E8 ? ? ? ? 8B 4F 08 50 E8", 2, 0x865198, &Game::pFEngClockSite));   // 0x5662E9 (FEng clock)
    Game::pEAXSound = reinterpret_cast<uint8_t**>(operand("EAXSound", "6A 01 6A FF E8 ? ? ? ? 8B 0D ? ? ? ? 6A 00 E8", 0x0B, 0x82B884));                          // 0x5CCDCD
    auto ticker = hook::pattern("E8 ? ? ? ? 89 86 A0 00 00 00 83 BE C0 00 00 00");                                                                                 // 0x47B053 (a sound gate's stamp)
    if (chk.Need(ticker, "ticker"))
    {
        const uintptr_t fn = injector::GetBranchDestination(ticker.get_first()).as_int();
        if (fn == 0x43BDF0) Game::GetTicker = reinterpret_cast<uint32_t(__cdecl*)()>(fn);
        else chk.Miss("ticker");
    }
    chk.Report();
}

void Init()
{
    DiagnosticsIniSetup();   // the INI taken over / updated before anything reads it (was at DLL load)

    // Every other module needs these: one of them missing leaves the whole fix off.
    PatternCheck core("NFSU2UltimateFix");
    auto pWindow = hook::pattern("A1 ? ? ? ? 68 ? ? ? ? 50 FF 15");   // twice on v1.2 (0x5B9A7A, 0x5D26C7): the first is the window and its rectangle
    core.Need(pWindow, "game window", 2);
    auto pWindowed = hook::pattern("A1 ? ? ? ? 33 FF 3B C7 74 ? A1");
    auto pRacingRes = FindCounted("A1 ? ? ? ? 56 8B F0 75", "A1 ? ? ? ? 83 F8 ? 74 ? 40");   // counted in full once (core.Counted)
    auto pMainLoop = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? A3 ? ? ? ? E8");
    auto pRaceCoordinator = hook::pattern("A1 ? ? ? ? 3B C3 74 ? ? ? 75");
    auto pExitFE = hook::pattern("A0 ? ? ? ? 84 C0 74 ? C6 05 ? ? ? ? ? E9");
    auto pFEng = hook::pattern("8B 0D ? ? ? ? 3B CB 74 ? E8 ? ? ? ? 83 FF");
    auto pReset = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? 85 C0 74 ? ? ? 50 FF 51");
    auto pDevice = hook::pattern("A1 ? ? ? ? ? ? 83 C4 ? 50 FF 92");
    core.Need(pWindowed, "windowed mode"); core.Counted(pRacingRes, "racing resolution"); core.Need(pMainLoop, "main loop");
    core.Need(pRaceCoordinator, "race coordinator"); core.Need(pExitFE, "FE options exit"); core.Need(pFEng, "cFEng");
    core.Need(pReset, "device reset"); core.Need(pDevice, "D3D device");
    if (!core.Report())
    {
        MessageBoxA(nullptr, ("This SPEED2.EXE is not the one NFSU2UltimateFix was made for (v1.2 US). Not found:" + core.List("\n- ") +
            "\n\nNFSU2UltimateFix stays off; the game runs as without it.").c_str(), "NFSU2UltimateFix", MB_ICONWARNING | MB_OK | MB_TOPMOST);
        return;
    }

    hWnd.SetAddress(*pWindow.get_first<HWND*>(1));
    WindowRect.SetAddress(*pWindow.get_first<tagRECT*>(6));
    dwWindowedMode.SetAddress(*pWindowed.get_first<uint32_t*>(1));

    g_RacingResolution.SetAddress(*pRacingRes.get_first<int*>(1));

    static auto MainLoopHook = safetyhook::create_mid(pMainLoop.get_first(), [](SafetyHookContext& regs)
    {
        MainLoop();
    });

    GameFlowManager::pRaceCoordinator = *pRaceCoordinator.get_first<int**>(1);

    bExitFEOptionsSystem.SetAddress(*pExitFE.get_first<uint8_t*>(1));

    cFEng::pInstance = *pFEng.get_first<void**>(2);
    cFEng::MakeLoadedPackagesDirty = (decltype(cFEng::MakeLoadedPackagesDirty))injector::GetBranchDestination(pFEng.get_first(10)).as_int();

    // actualDeltaTime is set by Timebase.ixx (its Delta hook at 0x5812ED).

    static auto BeforeResetHook = safetyhook::create_mid(pReset.get_first(), [](SafetyHookContext& regs)
    {
        WFP::onBeforeReset().executeAll();
    });

    Direct3DDevice.SetAddress(*pDevice.get_first<IDirect3DDevice9**>(1));
    static auto BeforeEndSceneHook = safetyhook::create_mid(pDevice.get_first(), [](SafetyHookContext& regs)
    {
        WFP::onEndScene().executeAll();
    });

    ResolveGameData();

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
