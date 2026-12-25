module;

#include <stdafx.h>
#include <roapi.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#include <windows.gaming.input.h>
#include <atomic>
#include <vector>
#include <cmath>
#include <algorithm>
#pragma comment(lib, "runtimeobject.lib")

export module Rumble;

import ComVars;
import Diagnostics;
import DualSense;

// Controller vibration driven by what the car does ([CONTROLLER] Rumble)
// The NFSU2_Script Lua mod "rumble" does the same through the Lua host; when it is loaded this module stays off.
// The game computes its own pad rumble but never sends it (stub 0x4022C0), and it would buzz constantly, so it is not used.
//
//  1. Effects
//     - Crash: Collision_AddImpulse (0x5A9620) for a collision of the player car. Its ImpulseTotal gives a decaying
//       pulse on both body motors (roughly: scrapes 2..5, walls 15..25, crashes 45..150).
//       A weak but growing collision is a scrape (short buzz).
//     - Landing: no wheel on the ground for more than 0.25 s, then down again: a thud.
//     - Nitrous: a hum on the small motor while it burns (Car.NosActivation +0x460 is neither 0 nor 0x7FFFFFFF).
//     - Right trigger: throttle pressed and a driven wheel spins or slides (Wheel.SlipVelocity > 0, Sliding).
//     - Left trigger: brake / handbrake pressed and a wheel locks or slides (SlipVelocity < 0, BrakeLocked).
//  2. Output runs on its own thread, first match wins:
//     - DualSense / DualShock 4 (DualSense.ixx: motors, on the DualSense also the adaptive triggers)
//     - Windows.Gaming.Input (Xbox One / Series: two motors + two impulse triggers)
//     - XInput (two motors)
//     Nothing vibrates outside a running race (pause, menus, replay playback).
//  3. Game data, as used by the NFSU2_Script natives:
//     - Players 0x8900B4, Player+4 Car. GameState 0x8654A4, RaceTime 0x86518C.
//     - Car +0x28 PhysicsClass, +0x30 Controls (Throttle +0x20C, Handbrake +0x210, Brake +0x214),
//       +0x34 Mover (Wheels +0x38), +0x3C CollisionBody, +0x40 CarState, +0x42C ForwardSpeed.
//     - Wheel +0x10C BrakeLocked, +0x118 SlipVelocity, +0x11C OnGround, +0x160 Sliding.
//     - Collision +0x8 StartTime, +0x60 ImpulseTotal, +0x64 Contact (+0x238 / +0x23C bodies).

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;
namespace WGI = ABI::Windows::Gaming::Input;

namespace RB
{
    // settings ([CONTROLLER])
    std::atomic<bool> bEnabled{ true };     // also read by the output thread
    float fStrength = 1.0f, fTriggers = 1.0f;
    constexpr float kCrash = 1.0f, kCrashMin = 6.0f, kCrashFull = 70.0f, kScrape = 0.25f, kNitro = 0.3f, kLanding = 0.6f;
    constexpr float kSpin = 0.8f, kSpinStart = 1.0f, kSpinRange = 6.0f, kLock = 0.8f, kLockStart = 1.0f, kLockRange = 6.0f;
    constexpr float kSlideFloor = 0.3f, kSlideSlip = 0.5f, kPedal = 0.1f;

    // ---------------------------------------------------------------- output thread
    CRITICAL_SECTION lock;
    float want[4] = {};                        // left motor, right motor, left trigger, right trigger, 0..1
    bool wantDriving = false;                  // a race on the road (the DualSense's trigger resistance)
    DWORD wantAt = 0;
    std::atomic<bool> run{ false };
    std::atomic<int> backend{ 0 };             // 0 none, 1 Windows.Gaming.Input, 2 XInput
    constexpr DWORD kStaleMs = 250;
    struct PadVibration { WORD left, right; };
    typedef DWORD(WINAPI* XInputSetState_t)(DWORD, PadVibration*);
    std::atomic<XInputSetState_t> xset{ nullptr };

    void Set(float l, float r, float lt, float rt, bool driving = false)
    {
        EnterCriticalSection(&lock);
        want[0] = l; want[1] = r; want[2] = lt; want[3] = rt;
        wantDriving = driving;
        wantAt = GetTickCount();
        LeaveCriticalSection(&lock);
    }

    DWORD WINAPI PadThread(void*)
    {
        const bool ro = SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED));   // WinRT on its own MTA thread: a pad call never stalls a frame
        ComPtr<WGI::IGamepadStatics> statics;
        if (ro) RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Gaming_Input_Gamepad).Get(), IID_PPV_ARGS(&statics));
        for (const char* n : { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" })
            if (HMODULE m = LoadLibraryA(n))
                if (auto f = reinterpret_cast<XInputSetState_t>(GetProcAddress(m, "XInputSetState"))) { xset = f; break; }

        float sent[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
        bool sentDriving = false;
        DWORD lastList = 0, lastSend = 0;
        std::vector<ComPtr<WGI::IGamepad>> pads;
        int lastBackend = -1;
        while (run)
        {
            const DWORD now = GetTickCount();
            if (statics && now - lastList >= 1000)            // pads come and go
            {
                lastList = now;
                pads.clear();
                ComPtr<ABI::Windows::Foundation::Collections::IVectorView<WGI::Gamepad*>> list;
                unsigned n = 0;
                if (SUCCEEDED(statics->get_Gamepads(&list)) && list && SUCCEEDED(list->get_Size(&n)))
                    for (unsigned i = 0; i < n; ++i) { ComPtr<WGI::IGamepad> g; if (SUCCEEDED(list->GetAt(i, &g)) && g) pads.push_back(g); }
            }
            float w[4];
            EnterCriticalSection(&lock);
            const bool stale = now - wantAt > kStaleMs;
            for (int i = 0; i < 4; ++i) w[i] = stale ? 0.0f : want[i];
            const bool driving = !stale && wantDriving;
            LeaveCriticalSection(&lock);

            const int b = DualSenseConnected() ? 3 : !pads.empty() ? 1 : (xset ? 2 : 0);
            if (b != lastBackend) { lastBackend = b; for (float& s : sent) s = -1.0f; }
            backend = b;
            bool changed = false;
            for (int i = 0; i < 4; ++i) if (fabsf(w[i] - sent[i]) > 0.004f) changed = true;
            if (driving != sentDriving) changed = true;
            // Resend once a second so a pad plugged in later gets the state.
            // Not while switched off: the zeros were already sent, and other programs' vibration stays untouched.
            if (changed || (now - lastSend >= 1000 && (bEnabled || driving)))
            {
                if (b == 3) DualSenseOutput(w[0], w[1], w[2], w[3], driving);   // motors + adaptive triggers
                else if (b == 1) { WGI::GamepadVibration v = { w[0], w[1], w[2], w[3] }; for (auto& g : pads) g->put_Vibration(v); }
                else if (b == 2) { PadVibration v = { WORD(w[0] * 65535.0f), WORD(w[1] * 65535.0f) }; xset.load()(0, &v); }
                for (int i = 0; i < 4; ++i) sent[i] = w[i];
                sentDriving = driving;
                lastSend = now;
            }
            Sleep(8);
        }
        WGI::GamepadVibration off = {};
        for (auto& g : pads) g->put_Vibration(off);
        if (auto x = xset.load()) { PadVibration v = {}; x(0, &v); }
        DualSenseOutput(0.0f, 0.0f, 0.0f, 0.0f, false);
        pads.clear();
        statics.Reset();
        if (ro) RoUninitialize();
        return 0;
    }

    // ---------------------------------------------------------------- game data
    template <class T> T Get(uintptr_t a) { return *reinterpret_cast<const T*>(a); }
    uintptr_t PlayerCar()
    {
        const uintptr_t player = Game::pPlayers[0];
        return player ? Get<uintptr_t>(player + 4) : 0;
    }
    float Clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
    float Ramp(float v, float start, float range) { return Clamp01((v - start) / std::max(0.01f, range)); }

    // ---------------------------------------------------------------- collisions (Collision_AddImpulse 0x5A9620, thiscall)
    // One collision sends many impulses and its ImpulseTotal only grows: each new impulse of the player car's collision
    // sets the crash pulse to what the total has reached; a weak but growing one is a scrape.
    float crash = 0.0f, landing = 0.0f;
    DWORD scrapeUntil = 0;
    struct Seen { uintptr_t col; int start; float total; };
    Seen seen[64] = {};
    unsigned seenNext = 0;
    SafetyHookInline shImpulse = {};
    void __fastcall ImpulseHook(uintptr_t col, void*, void* pos, void* imp, float strength)
    {
        shImpulse.unsafe_thiscall(col, pos, imp, strength);   // updates the collision first
        if (!bEnabled || *Game::pGameFlowState != 6 || !col) return;
        const uintptr_t car = PlayerCar();
        const uintptr_t mine = car ? Get<uintptr_t>(car + 0x3C) : 0;
        const uintptr_t contact = Get<uintptr_t>(col + 0x64);
        if (!mine || !contact || (Get<uintptr_t>(contact + 0x238) != mine && Get<uintptr_t>(contact + 0x23C) != mine)) return;
        const float total = Get<float>(col + 0x60);
        const int start = Get<int>(col + 0x8);
        Seen* s = nullptr;
        for (Seen& e : seen) if (e.col == col && e.start == start) { s = &e; break; }
        if (!s) { s = &seen[seenNext++ % 64]; *s = { col, start, 0.0f }; }
        if (total <= s->total) return;
        s->total = total;
        const float hit = Ramp(total, kCrashMin, kCrashFull - kCrashMin);
        if (hit > 0.0f) crash = std::max(crash, hit);
        else scrapeUntil = (GetTickCount() + 120) | 1;   // never 0 (= none)
    }

    // ---------------------------------------------------------------- per frame
    uintptr_t driveCar = 0;
    bool drive[4] = { false, false, true, true };
    DWORD airSince = 0;
    int lastRaceTime = -1;
    DWORD raceTimeMoved = 0;                   // when RaceTime last changed. With the fixed 200 Hz step (Timebase) a frame
                                               // above 200 fps may run no world step while the race still runs.
    LARGE_INTEGER lastTick = {}, freq = {};

    float Loss(float slip, bool sliding, float start, float range)
    {
        float v = Ramp(slip, start, range);
        if (sliding && slip > kSlideSlip) v = std::max(v, kSlideFloor);
        return v;
    }

    void Start();

    void Frame()
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const float dt = lastTick.QuadPart ? std::min(0.1f, float(now.QuadPart - lastTick.QuadPart) / float(freq.QuadPart)) : 0.0f;
        lastTick = now;
        auto quiet = []() { crash = landing = 0.0f; airSince = 0; Set(0.0f, 0.0f, 0.0f, 0.0f); };
        if (*Game::pGameFlowState != 6) { quiet(); return; }
        const uint8_t* rm = Get<uint8_t*>(0x8650B8);                 // ReplayManager: +0 = playing back
        if (rm && *reinterpret_cast<const int*>(rm) != 0) { quiet(); return; }
        const uintptr_t car = PlayerCar();
        const int raceTime = Get<int>(0x86518C);
        const DWORD ms0 = GetTickCount();
        if (raceTime != lastRaceTime) { lastRaceTime = raceTime; raceTimeMoved = ms0; }
        if (!car || ms0 - raceTimeMoved > 100) { quiet(); return; }  // paused, loading
        // With vibration off, only the DualSense's trigger resistance (its own setting) remains, and only that starts the thread.
        if (!bEnabled)
        {
            crash = landing = 0.0f; airSince = 0;
            if (DualSenseResistance()) { Start(); Set(0.0f, 0.0f, 0.0f, 0.0f, true); }
            return;
        }

        // tyres (only while the car is the physics car)
        float spin = 0.0f, lock = 0.0f;
        int ground = 4;
        const uintptr_t mover = Get<uintptr_t>(car + 0x34);
        if (Get<int>(car + 0x28) == 1 && mover)
        {
            if (driveCar != car)                       // which wheels are driven, once per car
            {
                driveCar = car;
                for (int i = 0; i < 4; ++i)
                    drive[i] = (reinterpret_cast<int(__thiscall*)(uintptr_t, int)>(0x592870)(car + 0x40, i) & 0xFF) == 1;
            }
            ground = 0;
            for (int i = 0; i < 4; ++i)
            {
                const uintptr_t w = Get<uintptr_t>(mover + 0x38 + i * 4);
                if (!w || Get<uint8_t>(w + 0x11C) != 1) continue;
                ++ground;
                const float slip = Get<float>(w + 0x118);
                const bool sliding = Get<uint8_t>(w + 0x160) == 1;
                if (drive[i]) spin = std::max(spin, Loss(slip, sliding, kSpinStart, kSpinRange));
                lock = std::max({ lock, Loss(-slip, sliding, kLockStart, kLockRange), Get<int>(w + 0x10C) == 1 ? 0.7f : 0.0f });
            }
        }

        // landing: no wheel down for more than 0.25 s, then down
        const DWORD ms = GetTickCount();
        if (ground == 0) { if (!airSince) airSince = ms; }
        else
        {
            if (airSince && ms - airSince > 250) landing = std::max(landing, Clamp01((ms - airSince) / 1000.0f));
            airSince = 0;
        }
        crash *= expf(-dt * 5.8f);                     // half in about 0.12 s
        landing *= expf(-dt * 8.0f);

        const uint32_t nosAt = Get<uint32_t>(car + 0x460);            // NosActivation: the burn's start, 0 / 0x7FFFFFFF = off
        const bool nos = nosAt != 0 && nosAt != 0x7FFFFFFF;
        const float n = nos ? kNitro : 0.0f;
        // wrap-safe; 0 = none (cleared once over, so an old stamp cannot come back after 24.8 days)
        if (scrapeUntil && int32_t(scrapeUntil - ms) <= 0) scrapeUntil = 0;
        const float scrape = scrapeUntil ? kScrape : 0.0f;
        const float c = crash * kCrash, l = landing * kLanding;
        const float left = std::max({ c, l, scrape * 0.6f, n * 0.35f });
        const float right = std::max({ c * 0.8f, l * 0.6f, scrape, n });

        const uintptr_t ctl = Get<uintptr_t>(car + 0x30);
        const float throttle = ctl ? Get<float>(ctl + 0x20C) : 0.0f, handbrake = ctl ? Get<float>(ctl + 0x210) : 0.0f, brake = ctl ? Get<float>(ctl + 0x214) : 0.0f;
        const float speed = fabsf(Get<float>(car + 0x42C));
        const float rt = throttle > kPedal ? spin * kSpin : 0.0f;
        const float lt = (brake > kPedal || handbrake > kPedal) && speed > 1.0f ? lock * kLock : 0.0f;
        Set(Clamp01(left * fStrength), Clamp01(right * fStrength), Clamp01(lt * fStrength * fTriggers), Clamp01(rt * fStrength * fTriggers), true);
    }

    // DLL detach: the motors off. At process exit xinput (loaded later than this .asi) has already had its own detach,
    // so a fault inside the call is caught (the game is closing anyway). The mapping check only helps after a FreeLibrary.
    void StopXInputAtExit()
    {
        const XInputSetState_t x = xset.load();
        HMODULE m = nullptr;
        if (!x || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(x), &m)) return;
        PadVibration v = {};
        __try { x(0, &v); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // The output thread starts on first use, so with rumble off from the start no pad is touched.
    bool bInstalled = false;
    void Start()
    {
        if (run.exchange(true)) return;
        if (HANDLE t = CreateThread(nullptr, 0, PadThread, nullptr, 0, nullptr)) CloseHandle(t);
        else run = false;
    }
}

// For the Advanced page: on / off and the two strengths, changeable at any time.
export bool RumbleAvailable() { return RB::bInstalled; }
export bool RumbleEnabled() { return RB::bEnabled; }
export int RumbleStrength() { return int(lrintf(RB::fStrength * 100.0f)); }
export int RumbleTriggers() { return int(lrintf(RB::fTriggers * 100.0f)); }
export void RumbleSet(bool on, int strength, int triggers)
{
    RB::fStrength = std::clamp(strength, 0, 200) / 100.0f;
    RB::fTriggers = std::clamp(triggers, 0, 200) / 100.0f;
    RB::bEnabled = on && RB::bInstalled;
    if (RB::bEnabled) RB::Start();
}

class Rumble
{
public:
    Rumble()
    {
        WFP::onInitEvent() += []()
        {
            using namespace RB;
            CIniReader ini(WSF_INI);
            bEnabled = ini.ReadInteger("CONTROLLER", "Rumble", 1) != 0;
            fStrength = std::clamp(ini.ReadInteger("CONTROLLER", "RumbleStrength", 100), 0, 200) / 100.0f;
            fTriggers = std::clamp(ini.ReadInteger("CONTROLLER", "TriggerRumble", 100), 0, 200) / 100.0f;
            if (GetModuleHandleA("NFSU2_Script.asi"))
            {
                DiagNote("Rumble: off - NFSU2_Script.asi is loaded (its Lua rumble drives the pad)");
                bEnabled = false;
                return;
            }
            // Check the game functions that are called and hooked (v1.2).
            const bool ok = Bytes(0x5A9620, { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x83, 0xEC, 0x34, 0x53, 0x56, 0x8B, 0xF1, 0x57 }) &&
                            Bytes(0x592870, { 0x8B, 0x09, 0xD9, 0x81, 0xC0, 0x01, 0x00, 0x00, 0xD8, 0x1D, 0x54, 0x45, 0x78, 0x00 }) &&
                            Game::pGameFlowState && Game::pPlayers;   // read every frame
            if (!ok) { DiagNote("Rumble: OFF - the game functions it reads are not v1.2 (another plugin?)"); bEnabled = false; return; }
            QueryPerformanceFrequency(&freq);
            InitializeCriticalSection(&lock);
            shImpulse = safetyhook::create_inline(0x5A9620, ImpulseHook);
            bInstalled = true;
            if (bEnabled) Start();
            WFP::onGameProcessEvent() += []() { RB::Frame(); };
            WFP::onShutdownEvent() += []() { RB::run = false; RB::StopXInputAtExit(); };
            DiagNote("Rumble: %s (Windows.Gaming.Input: motors + impulse triggers, XInput fallback; strength %d %%, triggers %d %%; crash hook %s)",
                     bEnabled ? "on" : "off (INI)", int(fStrength * 100), int(fTriggers * 100), shImpulse ? "on" : "FAILED");
        };
    }
} Rumble;
