module;

#include <stdafx.h>
#include <d3d9.h>

export module Misc;

import ComVars;
import Diagnostics;

// EAXSound::Update (call 0x5814A8) gets its time from Timebase.ixx (HighFPSAudioFix). No extra dt clamp here.

// SkipIntro (from NFSU2_SkipIntro)
//  - The EA logo and THX logo can be skipped with a button, as the safety notice (PSA) already can.
//  - Both screens (EALogoBumperScreen vtable 0x7907F4, THXMovieScreen 0x790868) share NotificationMessage 0x4C53A0 (slot 2).
//    That handler only reacts to "movie is over" (0xC3960EB9). The PSA screen also takes PAD_ACCEPT / PAD_START.
//  - The handler in those two slots turns a button press into "movie is over", so the screen ends the way it normally does.
//
// Front-end parts that count per frame instead of per time (all v1.2 sites byte-checked)
//  - Camera blends in the garage and shops (FindAnimationTime 0x44D190) advance on the 60 Hz FE tick,
//    but read the frame's RealTimeElapsed 0x865198 (5 reads). They run far too slow at high frame rates.
//    Fix: point those reads at a separate fixed 1/60 (not at 0x7875BC).
//  - Showroom mouse turn (0x4A5E16): one frame's mouse movement x 0.5 is used as a rate and multiplied by dt again,
//    so the car turns slower the higher the frame rate.
//    Fix: sum the movement and hand it on as a rate once per 1/60 s (cleared when the button goes down).
//  - Pulse of the selected preview (0x5388A7 / 0x5388BA) adds 0.03 per frame from the shared constant 0x788150.
//    That constant stays untouched because GetTimestep reads it too. Fix: a separate step of 0.03 x 60 x dt.
namespace FERate
{
    float kTick = 1.0f / 60.0f;
    float pulseStep = 0.03f;

    LARGE_INTEGER freq = {};
    int64_t windowStart = 0;
    int sumX = 0, sumY = 0;
    float rateX = 0.0f, rateY = 0.0f;
    void TurnSampler(SafetyHookContext& ctx)
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const int64_t tick = freq.QuadPart / 60;
        if (*reinterpret_cast<const uint8_t*>(0x8763F8) || now.QuadPart - windowStart > tick * 6)   // pressed now / a pause (no hook call)
        {
            sumX = sumY = 0; rateX = rateY = 0.0f;
            windowStart = now.QuadPart;
        }
        sumX += *reinterpret_cast<const int*>(0x8763E4);
        sumY += *reinterpret_cast<const int*>(0x8763E8);
        if (now.QuadPart - windowStart >= tick)
        {
            rateX = sumX * 0.5f; rateY = sumY * 0.5f;
            sumX = sumY = 0;
            windowStart = std::max(windowStart + tick, now.QuadPart - tick);   // under 60 fps: no growing lag
        }
        *reinterpret_cast<float*>(ctx.esi + 0x248) = rateX;
        *reinterpret_cast<float*>(ctx.esi + 0x24C) = rateY;
    }

    void Install()
    {
        const uintptr_t blendLoads[] = { 0x44D1E0, 0x44D230, 0x44D280 }, blendMuls[] = { 0x44D2A1, 0x44D2C4 };
        bool blend = true;
        for (uintptr_t a : blendLoads) blend &= Bytes(a, { 0xD9, 0x05, 0x98, 0x51, 0x86, 0x00 });
        for (uintptr_t a : blendMuls) blend &= Bytes(a, { 0xD8, 0x0D, 0x98, 0x51, 0x86, 0x00 });
        if (blend)
        {
            for (uintptr_t a : blendLoads) injector::WriteMemory(a + 2, &kTick, true);
            for (uintptr_t a : blendMuls) injector::WriteMemory(a + 2, &kTick, true);
        }

        const bool pulse = Bytes(0x5388A7, { 0xD8, 0x05, 0x50, 0x81, 0x78, 0x00 }) && Bytes(0x5388BA, { 0xD8, 0x05, 0x50, 0x81, 0x78, 0x00 }) &&
                           Game::pRealTimeElapsed;
        if (pulse)
        {
            injector::WriteMemory(0x5388A9, &pulseStep, true);
            injector::WriteMemory(0x5388BC, &pulseStep, true);
            WFP::onGameProcessEvent() += []() { pulseStep = 0.03f * 60.0f * std::clamp(*Game::pRealTimeElapsed, 0.0f, 0.1f); };
        }

        static SafetyHookMid turn;
        const bool mouse = Bytes(0x4A5E16, { 0xDB, 0x05, 0xE4, 0x63, 0x87, 0x00, 0xD8, 0x0D, 0x60, 0x42, 0x78, 0x00 }) &&
                           Bytes(0x4A5E28, { 0xDB, 0x05, 0xE8, 0x63, 0x87, 0x00 }) && Bytes(0x4A5E3A, { 0x8B, 0x0D, 0xAC, 0x51, 0x86, 0x00 });
        if (mouse)
        {
            QueryPerformanceFrequency(&freq);
            injector::MakeNOP(0x4A5E16, 0x24, true);              // the two rates (36 bytes up to 0x4A5E3A) are computed by the fix now
            turn = safetyhook::create_mid(0x4A5E16, TurnSampler);
        }
        DiagNote("FE frame rate fixes: camera blends %s, preview pulse %s, showroom mouse turn %s", blend ? "on" : "NOT (other code)",
                 pulse ? "on" : "NOT (other code)", mouse && turn ? "on" : "NOT (other code)");
    }
}

// Two sound gates that lock up after a long stall
//  - The age of a stamp (0x43E5C0) is the 32-bit 10 MHz ticker difference read as a signed number; negative reads as 0.
//  - After more than 214.7 s without the gate passing (minimised, long pause) the age wraps negative.
//    The gate then stays shut for another 214.7 s.
//  - Gate 1: the 750 ms gate of the sound object at 0x47B163 (stamp +0xA0, set at 0x47B058). Its next request hangs.
//    By its track table 0x7ECD80 this is most likely the EA Trax player; the fix does not depend on that.
//  - Gate 2: EAXFrontEnd's 100 ms gate (0x4793F2, stamp +0xE8, set at 0x4694C7). The front-end sound object is never released.
// Both stamps come from the ticker 0x43BDF0 and can never lie in the future, so a "negative" age is moved to half the range
// (TickerUnwrap, ComVars).
namespace SoundGates
{
    template <int Stamp>
    void Check(SafetyHookContext& ctx)
    {
        TickerUnwrap(*reinterpret_cast<uint32_t*>(ctx.esi + Stamp));
    }

    void Install()
    {
        auto music = hook::pattern("8B 8E A0 00 00 00 51 E8 ? ? ? ? D8 1D");          // 0x47B15C
        auto fe = hook::pattern("8B 86 E8 00 00 00 50 E8 ? ? ? ? D8 1D");             // 0x4793EB
        static SafetyHookMid musicGate, feGate;
        if (music.size() == 1 && Game::GetTicker) musicGate = safetyhook::create_mid(music.get_first(), Check<0xA0>);
        if (fe.size() == 1 && Game::GetTicker) feGate = safetyhook::create_mid(fe.get_first(), Check<0xE8>);
        DiagNote("Sound gates after 214.7 s: music player %s, front end %s", musicGate ? "on" : "NOT (other code)", feGate ? "on" : "NOT (other code)");
    }
}

// Two start problems get a message instead of silence or a crash
//  - A speed2.exe still hanging in the background makes every new start quit after 3 s without a word
//    (0x5B7B20, _exit at 0x580E15).
//  - A start from a network path (\\server\...) overruns a stack buffer (0x6F78DC: length 1 - pointer) and crashes.
namespace StartChecks
{
    uintptr_t fnExit = 0;
    void __cdecl StillRunningExit(int code)
    {
        MessageBoxA(nullptr, "Need for Speed Underground 2 is still running in the background (speed2.exe).\n\n"
                    "End it in the Task Manager, then start the game again.", "NFSU2UltimateFix", MB_ICONWARNING | MB_OK | MB_TOPMOST);
        reinterpret_cast<void(__cdecl*)(int)>(fnExit)(code);
    }
    void Install()
    {
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
        if (exe[0] == L'\\' && exe[1] == L'\\' && exe[2] != L'?' && exe[2] != L'.')
        {
            MessageBoxA(nullptr, "The game was started from a network path (\\\\server\\...). It crashes there (a game bug).\n\n"
                        "Copy or map the game folder to a drive letter and start it from there.", "NFSU2UltimateFix", MB_ICONERROR | MB_OK | MB_TOPMOST);
            ExitProcess(0);
        }
        if (*reinterpret_cast<const uint16_t*>(0x580E13) == 0x006A && *reinterpret_cast<const uint8_t*>(0x580E15) == 0xE8)
        {
            fnExit = injector::GetBranchDestination(0x580E15).as_int();   // _exit 0x75D5A4
            injector::MakeCALL(0x580E15, StillRunningExit, true);
        }
    }
}

namespace SkipIntro
{
    constexpr uint32_t PAD_ACCEPT = 0x406415E3, PAD_START = 0xB5AF2461, MOVIE_DONE = 0xC3960EB9;
    typedef int(__fastcall* Notify_t)(void*, void*, uint32_t, void*, int, int);
    Notify_t original = nullptr;
    int __fastcall Handler(void* self, void* edx, uint32_t msg, void* obj, int a, int b)
    {
        if (msg == PAD_ACCEPT || msg == PAD_START) msg = MOVIE_DONE;
        return original(self, edx, msg, obj, a, b);
    }
    void Install()
    {
        constexpr uintptr_t kHandler = 0x4C53A0, kSlots[] = { 0x7907F4 + 8, 0x790868 + 8 };
        static const uint8_t kBytes[] = { 0x81, 0x7C, 0x24, 0x04, 0xB9, 0x0E, 0x96, 0xC3, 0x75 };   // cmp [esp+4], MOVIE_DONE / jne
        if (memcmp(reinterpret_cast<const void*>(kHandler), kBytes, sizeof(kBytes)) != 0) return;
        original = reinterpret_cast<Notify_t>(kHandler);
        for (uintptr_t s : kSlots)
            if (*reinterpret_cast<const uintptr_t*>(s) == kHandler)   // another plugin's handler stays
                injector::WriteMemory<uintptr_t>(s, reinterpret_cast<uintptr_t>(&Handler), true);
    }

    // SkipIntro = 2, as in ThirteenAG's widescreen fix: no intro at all.
    //  - Each intro screen's constructor hands its movie file name to the movie object (FEngSetMovieName 0x50C9B0).
    //  - With a file that does not exist the screen has nothing to play and ends at once.
    //  - Opening FMV, EA logo, PSA and THX logo. Each site is patched only if it pushes the expected name.
    void InstallNoIntro()
    {
        static constexpr const char* kNone = "SkipThis";
        int done = 0;
        auto skip = [&](uint8_t* push, const char* name)
        {
            if (push[0] != 0x68 || strcmp(*reinterpret_cast<const char* const*>(push + 1), name) != 0) return;
            injector::WriteMemory<const char*>(push + 1, kNone, true);
            ++done;
        };
        auto screens = hook::pattern("8B F1 50 89 74 24 08 E8 ? ? ? ? 8B 46 04 68 ? ? ? ? 68 ? ? ? ? 50");   // 0x4A887B, 0x4A894B
        for (size_t i = 0; i < screens.size(); ++i)
        {
            skip(screens.get(i).get<uint8_t>(15), "FMVOpening");
            skip(screens.get(i).get<uint8_t>(15), "ealogo");
        }
        auto psa = hook::pattern("C7 06 ? ? ? ? E8 ? ? ? ? 8B 46 04 68 ? ? ? ? 68 ? ? ? ? 50");             // 0x4A8B65
        if (psa.size() == 1) skip(psa.get_first<uint8_t>(14), "PSA");
        auto thx = hook::pattern("56 57 8B F1 50 89 74 24 0C E8 ? ? ? ? 68 ? ? ? ? 33 C0");                  // 0x4A8CDC
        if (thx.size() == 1) skip(thx.get_first<uint8_t>(14), "THX_logo");
        DiagNote("SkipIntro: %d of 4 intro movies skipped", done);
    }
}

class Misc
{
public:
    Misc()
    {
        // Patched synchronously in the init event, not on a worker thread.
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            const int nSkipIntro = iniReader.ReadInteger("GENERAL", "SkipIntro", 1);
            bool bNoOpticalDriveFix = iniReader.ReadInteger("GENERAL", "NoOpticalDriveFix", 1) != 0;

            if (nSkipIntro == 2) SkipIntro::InstallNoIntro();       // no intro at all
            else if (nSkipIntro != 0) SkipIntro::Install();         // the logos can be skipped with a button
            FERate::Install();
            SoundGates::Install();
            StartChecks::Install();

            // FPS limit, per-frame time constants and cutscene frame rate are handled in Timebase.ixx ([HIGHFPS]).

            // The check's je +58h (+14) and jmp +0Ch (+35) get the distances 78h and 0. Another plugin (an earlier .asi)
            // may have done the same already; anything else at those jumps is left alone.
            auto pattern = hook::pattern("56 8B 35 ? ? ? ? A1 ? ? ? ? 85 C0 ? ? E8");
            PatternCheck chk("Misc NoOpticalDriveFix");
            if (bNoOpticalDriveFix && chk.Need(pattern, "optical drive check") && chk.Report())
            {
                uint8_t* je = pattern.get_first<uint8_t>(14);
                uint8_t* jmp = pattern.get_first<uint8_t>(35);
                if (je[0] == 0x74 && je[1] == 0x58 && jmp[0] == 0xEB && jmp[1] == 0x0C)
                {
                    injector::WriteMemory<uint8_t>(je + 1, 0x78, true);
                    injector::WriteMemory<uint8_t>(jmp + 1, 0x00, true);
                }
                else if (je[0] == 0x74 && je[1] == 0x78 && jmp[0] == 0xEB && jmp[1] == 0x00)
                    DiagNote("Misc NoOpticalDriveFix: already done by another plugin");
                else
                    DiagNote("Misc NoOpticalDriveFix: OFF - another plugin changed the check (%02X %02X / %02X %02X)", je[0], je[1], jmp[0], jmp[1]);
            }
        };
    }
} Misc;