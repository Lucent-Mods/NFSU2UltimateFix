module;

#include <stdafx.h>
#include <d3d9.h>
#include <string>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <cstdio>
#include <intrin.h>

export module Timebase;

import ComVars;
import Diagnostics;
import SMAA;
import Windowed;

// for the in-game options (OptionsMenu.ixx): the limiter reads both every frame, so a change applies at once
export bool TimebaseActive();
export int  TimebaseFPSLimit();
export void TimebaseSetFPSLimit(int fps);
export bool TimebaseSmoothPacing();
export void TimebaseSetSmoothPacing(bool smooth);
export float TimebaseRefreshRate();

// NFSU2 time base.
//
//  1. Frame limiter
//     - Replaces the game's busy-wait (Delta 0x57EAD0, LimitMinimumVideoTimeElapsed 0x865558) with a high-resolution
//       waitable timer plus a 0.3 ms spin on a fixed QPC schedule.
//     - FPSLimit -1 = refresh rate, -3 = refresh rate - 3 % (for G-Sync / FreeSync, so V-Sync never holds Present back).
//  2. Frame pacing
//     - 0 = low latency: wait at the loop's front, before input and simulation, like vanilla.
//     - 1 = smooth / async: wait right before Present, for even frame times.
//     - Just in time: the loop waits at its front until the next present slot minus the expected work of a frame
//       (95th percentile of the last 64 frames' loop front -> Present, + 0.5 ms, never more than one period).
//       A frame then finishes just before its slot and only a short rest is waited before Present.
//       This gives the even frames of mode 1 at nearly the latency of mode 0.
//     - Only the loop's own work is sampled, never the time Present itself blocks (V-Sync, a full GPU queue),
//       and only the loop's first Present gives a sample.
//  3. Fixed 200 Hz world step with interpolated car poses
//     - World::DoTimestep runs N x 5 ms per frame. 1/200 s is 9 ticks of the game's 1/1800 s grid and 20 units of
//       WorldTimer's 1/4000 s grid, exact on both (unlike 1/240).
//     - Up to 20 steps per frame, so the world keeps its speed down to 10 fps. Below that it slows down as vanilla does.
//     - The cameras get the same frame time for their speed (motion blur), not the game's rounded RealTimeElapsed.
//  4. Per-frame constants on real time: screen fades (push 1/30), road wetness, nitro blur ramp, light-streak decay.
//     The particle step push 1/60 at 0x5D2C0D is left alone: its system (FrameEffects 0x835860) never gets an emitter,
//     every emitter goes to WorldEffects.
//  5. NIS cutscenes
//     - The animated cars run in the fixed step.
//     - Their chase controller sets the velocity instead of applying an impulse under the centre of mass,
//       which removes the pitch / roll jitter.
//     - The ICE camera is interpolated between the steps while the cars are bound. No 30/60 fps cutscene cap is needed.
//  6. Audio clock above 66 fps
//     - EAXSound::Update (0x483B40, called at 0x5814A8) runs only after more than 15 ms since its last run,
//       and then hands its managers only this frame's dt. The audio clock ran slow (stretched gear-shift sounds).
//     - Fix: the frames' dt add up until a run really happened (stamp EAXSound+0xA4 changed).
//  7. Rain above ~111 fps
//     - Rain::UpdateAndRender (0x61F120) skips everything, drawing included, while |WorldTimeElapsed| <= 0.009 s
//       (0x7A8734, read only there). At high frame rates the rain vanishes.
//     - The threshold is set to 0, so only a paused game skips.
//     - The particle simulation 0x61E700 (called at 0x61F3D8) moves a fixed distance per call with no dt.
//       It now runs at 60 calls per second, matching vanilla's 60 fps, at any frame rate.
//  8. Another EXE: every site is looked up first. If one is missing, Timebase stays off and logs it once.
//  9. Light trails and bloom at high fps
//     - The trail buffer (8 bit, never cleared) is faded each frame (BLENDFACTOR, on real time per part 4) and then gets
//       every flare again at full strength. At high frame rates the flares pile up and blow out while the trails stay weak.
//     - While the trail pass draws its flares (0x5CBC66..0x5CBC90), eRenderLightFlare's vertex colour (0x491649) is scaled
//       per channel by (1 - fade per frame) / (1 - fade at 60 fps). This gives the same light at any frame rate.
//     - Car neon (RenderCarNeon 0x61B1F0 -> CarRenderInfo::RenderNeon 0x60D7F0, ARGB colour = 6th argument) gets the same factors.
//     - LightTrailBlend = 1 composites the buffer with "screen" (SrcBlend INVDESTCOLOR at 0x5CBD95) instead of adding it.
//       It never gets brighter than white: bright areas gain little, dark road gets the full trail.
//     - Overbright: the game's overbright pass (0x5CCA00) adds its blurred bloom into the same trail buffer
//       (BLENDFACTOR set at 0x5CCB7E, ~170 in a race, then 0x5C6BE0 into FullSurfC with BLENDFACTOR / ONE),
//       every frame at full strength. That BLENDFACTOR gets the same per-channel factors (mid hook 0x5CCB7D, esi = factor).
// 10. More per-frame rules, HighFPSFixes = 1
//     - FEng clock: cFEng::Service turns RealTimeElapsed into whole 1/1200 s ticks and drops the remainder every frame
//       (0x5662E9..0x5662FF). Menus, transitions, HUD animations and pad repeat run 10-20 % slow at 240-480 fps.
//       The remainder is now carried over to the next frame.
//     - RealTimeFrames (AdvanceRealTime 0x57A050) counts at least 1 per frame (0x57A084). Above 60 fps it counts every frame,
//       so animated real-time textures, the garage auto-camera timer, an audio time callback and the dyno camera run fps/60 fast.
//       The clamp is removed, so it counts 60 per second. The dyno camera (0x44F379) gets RealTimeElapsed x 60 instead.
//     - Garage wheel spin: +0.5 deg per draw of the front-end cars (0x6311B3) -> 0.5 x 60 x RealTimeElapsed.
//     - Tyre smoke, dust, nitro flames, damage smoke: Car::TriggerCarTerrainEffects (0x5F5730) runs per world step with
//       strengths meant for 60 steps per second, so the 200 Hz step makes ~3.3x the particles.
//       Scaling the strength does not help, because a burst spawns its first particle per call.
//       So Car::TriggerEffect (0x61FB00), called from there, lets each emitter (car, effect, wheel) through 60 times per
//       second of world time. Exceptions: the bottom-out sparks (effect 5, call 0x5F5DA6), a one-shot from the step's
//       impulse sum against a threshold, and the nitrous flames (effects 10 / 13): with the fixed step they burst once per
//       frame at the drawn pose, and all particles move once per frame (ParticlesPerFrame), as without the fixed step.
//     - Lap flags: RacingCar::UpdateLapCounts (0x5F7C30) clears RacingCar+0x0D (lap done) and +0x0E (split passed) every
//       step and sets them when the car crosses the line. The HUD (LapCounter::Update 0x4AA1B0) reads them once per frame.
//       With several steps per frame the next step clears them before the HUD reads them: no last-lap time and no
//       "new lap record".
//       A flag set in any step of the frame is shown to the HUD only: set while LapCounter::Update runs, then put back.
//     - 200 Hz rules: things that act once per world step with constants made for 60 steps per second get
//       k = min(1, 60 x step time) (1 at 60 fps and below):
//       - Camera shake: World::DoTimestep (call 0x60A144) gives MaybeCameraShake (0x572E50) the car's acceleration of the step
//         (Car+0x80 = dv / dt, 0x604740). An impact puts its whole dv into one step, so a 5 ms step reads it 3.3x stronger.
//         It now gets acceleration x k. The shake playback itself is time-correct.
//       - Traffic / belt-mover fake rpm (Car::ComputeFakeRPM 0x5F50A0, the only reader): MaxRPMInc 50 (0x802220) and
//         MaxSpeedInc 1.0 (0x802224) per call become 50 x 60 x dt and 1.0 x 60 x dt.
//       - Not changed: the rpm blend 0x5A5A3E (0.45 old + 0.55 target per step). CarState+0x400 is read back by the
//         engine, and 0.45^(60 dt) makes the revs fall far too slowly in neutral.
//     - Orbit camera (OrbitCarCameraMover::Update 0x44B230): zoom factor and angle rates were applied per frame.
//       They become factor^(60 x dt) and rate x 60 x dt, with the fraction carried over.
// 11. Replays with the fixed step
//     - The game switches recording off after every step (0x578E10). Only ReplayManager::BeginFrame (0x581050, once per
//       frame in the main loop) switches it on again, and only after exactly one step. Recording would stop at the first
//       frame with 2+ steps (the race start).
//     - Fix: every further step of a frame first runs BeginFrame (re-arms recording, the playback window, slow motion / pause).
//     - While recording, each step without input gets an empty input packet (AddData 0x579130: 0 events, 8 bits, channel 0,
//       as GenerateJoyEvents writes it). Every recorded step is therefore (time, input), as vanilla writes it.
//     - Playback also runs through the step loop: as many recorded steps as real time has passed, each with its own
//       recorded length, so replays made without the fixed step play correctly too.
//       GetTimestep's playback wait (0x5EA3AC) is off; the loop paces. A seek (WorldLoopCounter jumps) drops the car blend.
//     - World::VerifyDebugChecksums (0x5FA770, first call of every DoTimestep) compares an 8-bit checksum of the cars'
//       centres of mass and WorldTimer with the recorded one, and ends the replay on any difference
//       (0x5FA80D -> ReplayMenu::StartExiting). The snapshot must therefore come from the true pose, not the blended one.
//       HandleSnapshotHook takes care of that and also reads the rounded true state back. The check stays on.
// 12. Loading
//     - The game loads at most one resource file per frame, so the frame limit also limits loading.
//     - UncappedLoading = 1 skips limiter and pacing while GameFlow is neither front end nor world (3 / 6),
//       or while the in-world loading screen is up (RaceCoordinator state 1). In-game V-Sync still applies.
// 13. FrameStats ([DIAGNOSTICS] FrameStats = 1, a support tool, default off)
//     - Every second in the world NFSU2UltimateFix.frames.log gets one line (average fps and 1 % / 0.1 % lows) and then
//       one line per frame (interval, work, waits, Present, world steps, car blend; long frames marked "<")
//       (as NVIDIA FrameView: fps at the 99th / 99.9th percentile frame time, Present to Present).
//     - Also: how many frames took longer than 1.5 refresh intervals (and how many of those about two), and where the time
//       went for them and for all frames: loop work (loop front -> Present), wait at the loop front, wait before Present,
//       the Present call.
// 14. VRR check ([DISPLAY] VRRCheck = 1)
//     - FPSLimit -3 (refresh - 3 %) is only right while G-Sync / FreeSync really runs, so the display starts a refresh
//       when a frame arrives.
//     - Without VRR (no VRR monitor, or G-Sync only for exclusive fullscreen while the game runs borderless) the display
//       refreshes at a fixed rate and about every 33rd refresh shows a frame twice.
//     - Right after each Present the current scan line (IDirect3DDevice9::GetRasterStatus) is read for 300 frames.
//       With VRR it is nearly the same every frame. At a fixed rate it walks through the whole screen (the 3 % beat).
//     - A spread-out result makes -3 run at the full refresh rate (-1) from then on. Result and number go into the log.
//     - Checked again after a device reset and when FPSLimit is set to -3 in the menu.
// 15. Replays, moving world, online
//     - Jump-cam slow motion (World+0x108 = 0.4 for 8 s, option "Jump Cams"): a replayed step lasts the recorded time
//       without that factor. Cameras, HUD and rain get the same slowed frame time, so they stay in step with the cars.
//     - Replay menu slow motion (RM+0x18): BeginFrame holds 3 of 4 frames, which with the fixed step would give fps/800
//       instead of 1/4. So the hold stays off (BeginFrame wrapped) and a quarter of the real time plays.
//     - Drag replays: the input mode check (0x5EB390) runs before every step, as vanilla runs it before every frame.
//       The switch to the drag controller then does not depend on how steps fall into frames (else the checksum ends the replay).
//     - A replay that leaves its recording (checksum / stream error) writes a log line.
//     - Moving world (jets, elevated trains, cranes, searchlights, doors): their pose comes only from the 200 Hz step and
//       would stand still or jump at frame rates that do not divide 200. It is blended between the steps like the cars
//       (SpaceNode+0x50, set at 0x435A3F). Nodes the game deletes (0x638070) are dropped first.
//     - Online (ApplySpeed syncs the clock with the other players per frame) the world steps per frame as vanilla does.
//
// Addresses in comments: SPEED2.EXE v1.2 (USA). Every site is found by pattern.

namespace TB
{
    // ---------------------------------------------------------------- settings (INI [HIGHFPS])
    int  nFPSLimit = -1;          // 0 off, -1 refresh, -3 refresh - 3 % (VRR), > 0 fps
    bool bSmoothPacing = false;   // FramePacing = 1
    bool bFixedStep = true;       // FixedStep = 1
    bool bSmoothNisCamera = true; // SmoothCutsceneCamera = 1
    bool bHighFPSAudio = true;    // HighFPSAudioFix = 1
    bool bHighFPSRain = true;     // HighFPSRainFix = 1
    bool bLightTrailFix = true;   // LightTrailFix = 1
    bool bHighFPSFixes = true;    // HighFPSFixes = 1 (part 10)
    bool bActive = false;         // the limiter is installed
    bool bUncappedLoading = true; // UncappedLoading = 1: no limiter while loading
    int* pGameFlowState = nullptr;    // 0x8654A4: 3 front end, 6 world, else loading / unloading
    int** pRc = nullptr;              // 0x8900D8 RaceCoordinator (rc[0] == 1: the in-world loading screen)
    int  nLightTrailBlend = 0;    // [GRAPHICS] LightTrailBlend: 0 additive (vanilla), 1 screen

    // ---------------------------------------------------------------- game addresses (filled from patterns)
    uintptr_t pWorld, pReplayManager, pWorldTimeElapsed, pNeedPrepare, pNetwork, pTicks, pGameSpeed, pRealLoopCounter;
    uintptr_t pLimitMinimumVideoTimeElapsed, pLimitReset, pPlayer1;
    uintptr_t fnGetTimestep, fnApplySpeed, fnDoTimestep, fnReplayAfter, fnGenerateJoyEvents, fnNetAfterJoy;
    uintptr_t fnAdvanceWorldTime, fnDelta, fnChase, fnCameraMovers, fnEAXSoundUpdate, fnRainSim, StepResume;
    uintptr_t fnBeginFrame = 0, fnAddData = 0, pWorldLoop = 0;   // part 11: ReplayManager::BeginFrame, ::AddData, WorldLoopCounter
    uintptr_t fnInputModes = 0, fnSetLocal = 0, pDeadNodes = 0;  // part 15: 0x5EB390, SpaceNode::SetLocal 0x40EFE0, delete list 0x8A2B50
    float* pScreenFxStep = nullptr;     // push 1/30 at 0x5DBEA9
    uint32_t* pStreakDecay = nullptr;   // push 0xFF785AAA at 0x5CBB57
    float* pWetRise = nullptr;          // [0x7A67C0] 0.05 per frame
    float* pWetDry = nullptr;           // [0x7A67C4] 0.0015 per frame
    float* pNitroUp = nullptr;          // [0x7FF7C0] 0.2 per frame
    float* pNitroDown = nullptr;        // [0x7FF7C4] 0.1 per frame
    float* pBlurRamp = nullptr;         // [0x870900] the motion blur ramp those two move
    float blurRampPrev = 0.0f;

    template <class T> T& At(uintptr_t a) { return *reinterpret_cast<T*>(a); }

    // ---------------------------------------------------------------- frame limiter + pacing
    LARGE_INTEGER freq = {};
    HANDLE hTimer = nullptr;
    LONGLONG nextSlot = 0, lastDelta = 0;
    float refreshRate = 0.0f;

    // part 14: the VRR check
    bool bVRRCheck = true;
    bool vrrFixedRate = false;            // measured: the display refreshes at a fixed rate -> -3 runs at the refresh rate
    int vrrState = 0;                     // 0 not measured, 1 measuring, 2 done
    int vrrSkip = 0, vrrN = 0, vrrMaxLine = 1;
    std::vector<uint32_t> vrrLines;
    void VrrReset() { vrrState = 0; vrrSkip = 0; vrrN = 0; vrrMaxLine = 1; vrrLines.clear(); }
    void VrrSample()
    {
        if (!bVRRCheck || vrrState == 2 || nFPSLimit != -3) return;
        IDirect3DDevice9* d = Direct3DDevice;
        if (!d) return;
        if (vrrState == 0)
        {
            D3DCAPS9 caps = {};
            if (FAILED(d->GetDeviceCaps(&caps)) || !(caps.Caps & D3DCAPS_READ_SCANLINE)) { vrrState = 2; DiagNote("Timebase: VRR check - the driver reports no scan line, not checked"); return; }
            vrrState = 1; vrrSkip = 240; vrrLines.clear(); vrrLines.reserve(300);
        }
        if (vrrSkip > 0) { --vrrSkip; return; }   // let the pace settle first
        D3DRASTER_STATUS rs = {};
        if (FAILED(d->GetRasterStatus(0, &rs))) return;
        const uint32_t line = rs.InVBlank ? 0u : rs.ScanLine;
        vrrMaxLine = std::max<int>(vrrMaxLine, static_cast<int>(line));
        vrrLines.push_back(line);
        if (vrrLines.size() < 300) return;
        // circular concentration of the scan line phase: 1 = always the same line, ~0 = spread over the whole screen
        const double total = vrrMaxLine * 1.04 + 1.0;   // + the vertical blank
        double c = 0.0, sn = 0.0;
        for (uint32_t l : vrrLines) { const double a = 6.283185307 * l / total; c += cos(a); sn += sin(a); }
        const double r = sqrt(c * c + sn * sn) / vrrLines.size();
        vrrFixedRate = r < 0.5;
        vrrState = 2;
        DiagNote("Timebase: VRR check - scan line concentration %.2f -> %s", r, vrrFixedRate ? "fixed refresh rate (no G-Sync / FreeSync here): FPSLimit -3 runs at the refresh rate" : "variable refresh rate active: FPSLimit -3 stays 3 % below the refresh rate");
    }

    // the monitor the game window is on (EnumDisplaySettings(nullptr) is always the primary one); read again after a reset
    // or when the window is on another monitor
    HMONITOR refreshMonitor = nullptr;
    float WindowRefreshRate()
    {
        MONITORINFOEXA mi = {}; mi.cbSize = sizeof(mi);
        DEVMODEA dm = {}; dm.dmSize = sizeof(dm);
        refreshMonitor = MonitorFromWindow(hWnd, MONITOR_DEFAULTTOPRIMARY);
        const char* device = GetMonitorInfoA(refreshMonitor, &mi) ? mi.szDevice : nullptr;
        return (EnumDisplaySettingsA(device, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) ? float(dm.dmDisplayFrequency) : 60.0f;
    }
    float CurrentRefreshRate()
    {
        if (refreshRate <= 0.0f || MonitorFromWindow(hWnd, MONITOR_DEFAULTTOPRIMARY) != refreshMonitor) refreshRate = WindowRefreshRate();
        return refreshRate;
    }

    double LimitPeriod()
    {
        float fps = static_cast<float>(nFPSLimit);
        if (nFPSLimit < 0)
        {
            CurrentRefreshRate();
            fps = (nFPSLimit == -3 && !vrrFixedRate) ? refreshRate * 0.97f : refreshRate;   // -1 (and an old -2)
        }
        double period = fps > 0.0f ? 1.0 / fps : 0.0;
        // SetFPSLimiter (NIS cars bound) - only without the fixed step; with it the scenes run uncapped
        const float nis = At<float>(pLimitMinimumVideoTimeElapsed);
        if (nis > 0.0f && !bFixedStep) period = (std::max)(period, double(nis));
        return period;
    }

    void WaitUntil(LONGLONG target)
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const LONGLONG spin = freq.QuadPart * 3 / 10000;   // 0.3 ms
        if (hTimer && target - now.QuadPart > spin)
        {
            LARGE_INTEGER due; due.QuadPart = -((target - now.QuadPart - spin) * 10000000LL / freq.QuadPart);
            if (due.QuadPart < 0 && SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(hTimer, 100);
        }
        do { YieldProcessor(); QueryPerformanceCounter(&now); } while (now.QuadPart < target);
    }

    void Pace()
    {
        const double period = LimitPeriod();
        if (period <= 0.0) { nextSlot = 0; return; }
        LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
        const LONGLONG p = static_cast<LONGLONG>(period * freq.QuadPart);
        if (nextSlot == 0 || t0.QuadPart - nextSlot > p * 4 || nextSlot - t0.QuadPart > p * 4) nextSlot = t0.QuadPart;   // start / hitch / new rate
        if (t0.QuadPart < nextSlot) WaitUntil(nextSlot);
        nextSlot += p;
        if (nextSlot < t0.QuadPart) nextSlot = t0.QuadPart;   // late: no catch-up burst
    }

    // smooth pacing, just in time: the loop's own work (front -> its first Present), never Present's blocking
    LONGLONG jitFront = 0;              // this loop's front (after the wait); 0 = sampled / not pacing
    LONGLONG jitWork[64] = {}; unsigned jitN = 0, jitI = 0;

    LONGLONG WorkEstimate(LONGLONG period)   // 95th percentile + 0.5 ms, never more than a period; 0 = too few samples
    {
        if (jitN < 8 || period <= 0) return 0;
        LONGLONG v[64]; const unsigned n = jitN;
        memcpy(v, jitWork, n * sizeof(LONGLONG));
        const unsigned k = (n * 95) / 100;
        std::nth_element(v, v + k, v + n);
        return (std::min)(v[k] + freq.QuadPart / 2000, period);
    }

    void JitFront()   // loop front: wait until the slot minus the work estimate
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const double period = LimitPeriod();
        if (period > 0.0 && nextSlot)
        {
            const LONGLONG p = static_cast<LONGLONG>(period * freq.QuadPart);
            const LONGLONG start = nextSlot - WorkEstimate(p);
            if (now.QuadPart < start && start - now.QuadPart <= p) { WaitUntil(start); QueryPerformanceCounter(&now); }
        }
        jitFront = now.QuadPart;
    }

    void JitPresent()   // right before Present: one sample per loop (its first Present), then the old wait
    {
        if (jitFront)
        {
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            jitWork[jitI] = (std::min)(now.QuadPart - jitFront, freq.QuadPart / 4);
            jitI = (jitI + 1) & 63; if (jitN < 64) ++jitN;
            jitFront = 0;
        }
        Pace();
    }

    // per-frame constants -> amount for the real frame time (reference: 60 fps; the screen fades push seconds)
    // ---------------------------------------------------------------- part 10: more per-frame laws
    float* pRealTimeElapsed = nullptr;   // [0x865198]
    float wheelStep = 0.0f;              // garage wheel spin per draw (replaces the 0.5 constant at 0x6311B3)
    float dynoFrames = 0.0f;             // dyno camera: RealTimeElapsed x 60 (replaces the integer RealTimeFramesElapsed)
    float fengAcc = 0.0f;                // FEng clock: the fraction of a 1/1200 s tick carried over
    uintptr_t fnFEngUpdate = 0, terrainFxLo = 0, terrainFxHi = 0;
    float orbitCarry[2] = {};            // orbit camera: yaw / pitch fractions carried over
    uintptr_t bottomOutRet = 0;          // return address of the bottom-out sparks' TriggerEffect call (0x5F5DAB)
    float* pMaxRPMInc = nullptr;         // [0x802220] 50: ComputeFakeRPM rpm slew per call
    float* pMaxSpeedInc = nullptr;       // [0x802224] 1.0: ComputeFakeRPM speed slew per call
    float stepK = 1.0f;                  // min(1, 60 x step time) of the step running
    uintptr_t fnCameraShake = 0;         // MaybeCameraShake 0x572E50 (or a plugin hooked earlier)
    void StepFixes(float dt)             // 200 Hz package: the step's amounts, before DoTimestep
    {
        const float f60 = std::max(0.0f, dt * 60.0f);
        stepK = std::min(1.0f, f60);
        if (pMaxRPMInc && pMaxSpeedInc) { *pMaxRPMInc = 50.0f * f60; *pMaxSpeedInc = 1.0f * f60; }
    }
    void __cdecl CameraShakeHook(int player, const float* accel)   // replaces the call at 0x60A144
    {
        const float a[3] = { accel[0] * stepK, accel[1] * stepK, accel[2] * stepK };
        reinterpret_cast<void(__cdecl*)(int, const float*)>(fnCameraShake)(player, a);
    }

    // replaces the call of FEngine::Update(long ms, uint flag) at 0x5662FF (thiscall): the ms from RealTimeElapsed with
    // the fraction kept (the pushed ms was ftol(RealTimeElapsed x 1200), the rest lost every frame)
    void __fastcall FEngUpdateHook(void* feng, void*, long ms, unsigned flag)
    {
        if (pRealTimeElapsed)
        {
            fengAcc += std::max(*pRealTimeElapsed, 0.0f) * 1200.0f;
            ms = static_cast<long>(fengAcc);
            fengAcc -= static_cast<float>(ms);
            if (fengAcc > 1.0f) fengAcc = 0.0f;
        }
        reinterpret_cast<void(__thiscall*)(void*, long, unsigned)>(fnFEngUpdate)(feng, ms, flag);
    }

    // light trails (part 9): per channel scale of the flares drawn into the trail buffer, and "in the trail pass"
    float trailK[3] = { 1.0f, 1.0f, 1.0f };   // R, G, B
    bool inTrailPass = false;

    // CarRenderInfo::RenderNeon 0x60D7F0 (thiscall; view, position, matrix, count, markers, ARGB colour, float, int, float):
    // in the trail pass the colour gets the trail factors like the flares
    SafetyHookInline shRenderNeon = {};
    uint32_t TrailScale(uint32_t c)
    {
        auto sc = [](uint32_t v, float k) { const float f = v * k + 0.5f; return static_cast<uint32_t>(f > 255.0f ? 255.0f : f); };
        return (c & 0xFF000000u) | (sc((c >> 16) & 0xFF, trailK[0]) << 16) | (sc((c >> 8) & 0xFF, trailK[1]) << 8) | sc(c & 0xFF, trailK[2]);
    }
    void __fastcall RenderNeonHook(void* cri, void* edx, void* view, void* pos, void* matrix, int count, void* markers, uint32_t colour, float f1, int i1, float f2)
    {
        if (inTrailPass) colour = TrailScale(colour);
        shRenderNeon.unsafe_thiscall(cri, view, pos, matrix, count, markers, colour, f1, i1, f2);
    }

    void PerFrameApply(float dt)
    {
        const float f60 = dt * 60.0f;
        wheelStep = 0.5f * f60;
        dynoFrames = f60;
        if (pScreenFxStep) *pScreenFxStep = dt;
        if (pWetRise) *pWetRise = 1.0f - powf(1.0f - 0.05f, f60);
        if (pWetDry) *pWetDry = 1.0f - powf(1.0f - 0.0015f, f60);
        if (pNitroUp) *pNitroUp = 0.2f * f60;
        if (pNitroDown) *pNitroDown = 0.1f * f60;
        if (pStreakDecay)
        {
            auto ch = [f60](uint32_t c) { return static_cast<uint32_t>(255.0f * powf(c / 255.0f, f60) + 0.5f); };
            const uint32_t r = ch(0x78), g = ch(0x5A), b = ch(0xAA);
            *pStreakDecay = 0xFF000000u | (r << 16) | (g << 8) | b;
            // the light a flare adds per frame, so that the buffer holds what vanilla's 60 fps held: (1 - d) / (1 - d60)
            auto k = [](uint32_t now, uint32_t v60) { return (1.0f - now / 255.0f) / (1.0f - v60 / 255.0f); };
            trailK[0] = bLightTrailFix ? k(r, 0x78) : 1.0f;
            trailK[1] = bLightTrailFix ? k(g, 0x5A) : 1.0f;
            trailK[2] = bLightTrailFix ? k(b, 0xAA) : 1.0f;
        }
    }

    // loading (part 12): the game loads at most one resource file per frame (ServiceResourceLoading 0x57EF60), so a
    // frame limit slows loading down (vanilla loaded at up to 120 fps; FPSLimit -3 on a 60 Hz screen = 58 fps)
    // ---------------------------------------------------------------- part 13: frame statistics
    bool bFrameStats = false;
    int* pVSync = nullptr;                // 0x870D24 the game's V-Sync option
    struct FsFrame { float interval, work, front, pwait, call; double at; int steps; float blend; };
    std::vector<FsFrame> fsFrames;
    int fsSteps = 0;                      // world steps of the current frame (WorldStep)
    float fsBlend = 0.0f;                 // the cars' blend factor of the current frame
    LONGLONG fsStart = 0;
    LONGLONG fsLoop = 0, fsFrontWait = 0, fsPresentAt = 0, fsCallAt = 0, fsPresentWait = 0, fsLastCall = 0, fsWindow = 0;
    bool fsFresh = false;
    std::filesystem::path fsPath;
    float Ms(LONGLONG t) { return static_cast<float>(double(t) * 1000.0 / double(freq.QuadPart)); }
    bool Loading();
    void FsWrite(LONGLONG now)
    {
        if (fsFrames.size() < 10) { fsFrames.clear(); fsWindow = now; return; }
        const float hz = TimebaseRefreshRate(), refreshMs = 1000.0f / hz;
        std::vector<float> iv; iv.reserve(fsFrames.size());
        double sum = 0.0;
        for (const auto& f : fsFrames) { iv.push_back(f.interval); sum += f.interval; }
        std::sort(iv.begin(), iv.end());
        auto pct = [&](double q) { return iv[std::min(iv.size() - 1, static_cast<size_t>(q * (iv.size() - 1) + 0.5))]; };
        unsigned longN = 0, twoN = 0;
        double lw = 0, lf = 0, lp = 0, lc = 0, aw = 0, af = 0, ap = 0, ac = 0;
        for (const auto& f : fsFrames)
        {
            aw += f.work; af += f.front; ap += f.pwait; ac += f.call;
            if (f.interval > refreshMs * 1.5f)
            {
                ++longN; lw += f.work; lf += f.front; lp += f.pwait; lc += f.call;
                if (f.interval > refreshMs * 1.75f && f.interval < refreshMs * 2.25f) ++twoN;
            }
        }
        const double n = double(fsFrames.size()), ln = longN ? double(longN) : 1.0;
        FILE* fp = nullptr;
        if (_wfopen_s(&fp, fsPath.c_str(), L"a") == 0 && fp)
        {
            fprintf(fp, "[%.0f Hz, FPSLimit %d, pacing %s, V-Sync %s] ", hz, nFPSLimit, bSmoothPacing ? "smooth" : "low latency", pVSync ? (*pVSync ? "on" : "off") : "?");
            fprintf(fp, "%u frames, avg %.1f fps, 1%% low %.1f fps, 0.1%% low %.1f fps | > 1.5 refresh (%.2f ms): %u (%.2f %%), of them ~2 refresh: %u"
                        " | those: work %.2f, front wait %.2f, present wait %.2f, Present %.2f ms | all: work %.2f, front %.2f, present wait %.2f, Present %.2f ms\n",
                    static_cast<unsigned>(fsFrames.size()), 1000.0 * n / sum, 1000.0 / pct(0.99), 1000.0 / pct(0.999), refreshMs * 1.5f, longN, 100.0 * longN / n, twoN,
                    lw / ln, lf / ln, lp / ln, lc / ln, aw / n, af / n, ap / n, ac / n);
            // every frame: time, interval, work, waits and Present (ms), world steps, the cars' blend
            for (const auto& f : fsFrames)
                fprintf(fp, "  %10.4f s  %7.2f  work %6.2f  front %6.2f  pwait %6.2f  present %6.2f  steps %d  blend %.2f%s\n",
                        f.at, f.interval, f.work, f.front, f.pwait, f.call, f.steps, f.blend, f.interval > refreshMs * 1.5f ? "  <" : "");
            fclose(fp);
        }
        fsFrames.clear(); fsWindow = now;
    }
    void FsBeforePresent()   // at the Present call, before the pacing wait
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        fsPresentAt = now.QuadPart;
    }
    void FsAtPresent()       // after the pacing wait, right before the device's Present
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        fsPresentWait = now.QuadPart - fsPresentAt;
        fsCallAt = now.QuadPart;
    }
    void FsAfterPresent()
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const bool sample = fsFresh && fsLoop && fsLastCall && !Loading() && pGameFlowState && *pGameFlowState == 6;
        if (sample)
        {
            if (!fsStart) fsStart = fsCallAt;
            fsFrames.push_back({ Ms(fsCallAt - fsLastCall), Ms(fsPresentAt - fsLoop), Ms(fsFrontWait), Ms(fsPresentWait), Ms(now.QuadPart - fsCallAt),
                                 double(fsCallAt - fsStart) / double(freq.QuadPart), fsSteps, fsBlend });
        }
        if (fsFresh) fsLastCall = fsCallAt;
        fsFresh = false;
        if (!fsWindow) fsWindow = now.QuadPart;
        if (now.QuadPart - fsWindow > freq.QuadPart) FsWrite(now.QuadPart);
    }

    bool Loading()
    {
        if (!bUncappedLoading || !pGameFlowState) return false;
        const int s = *pGameFlowState;
        if (s != 3 && s != 6) return true;
        const int* rc = pRc ? *pRc : nullptr;
        return s == 6 && rc && rc[0] == 1;
    }

    // replaces the call of Delta 0x57EAD0 (cdecl float dtRaw) at 0x5812ED
    void __cdecl DeltaHook(float dtRaw)
    {
        LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
        if (Loading()) nextSlot = 0;                              // no wait; the schedule starts again afterwards
        else if (!bSmoothPacing) Pace();
        else JitFront();
        LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
        if (bFrameStats) { fsLoop = t1.QuadPart; fsFrontWait = t1.QuadPart - t0.QuadPart; fsFresh = true; }
        const float waited = static_cast<float>(double(t1.QuadPart - t0.QuadPart) / double(freq.QuadPart));
        float frame = lastDelta ? static_cast<float>(double(t1.QuadPart - lastDelta) / double(freq.QuadPart)) : 1.0f / 60.0f;
        lastDelta = t1.QuadPart;
        frame = std::clamp(frame, 0.0005f, 0.1f);
        actualDeltaTime = frame;                                  // NOS trail fix, camera
        PerFrameApply(frame);
        // the game's default (CRT init: 1/120) is no cap; only SetFPSLimiter's NIS caps (1/30, 1/60) are kept
        float& limit = At<float>(pLimitMinimumVideoTimeElapsed);
        if (limit > 0.0f && limit < 0.01f) limit = 0.0f;
        At<float>(pLimitReset) = 0.0f;
        const float nis = limit;
        limit = 0.0f;                                             // the vanilla busy-wait stays off
        reinterpret_cast<void(__cdecl*)(float)>(fnDelta)(dtRaw + waited);
        limit = nis;
    }

    // ---------------------------------------------------------------- fixed step + car interpolation
    constexpr float kStep = 1.0f / 200.0f;
    constexpr int kMaxSteps = 20;   // the world keeps its speed down to 10 fps

    struct Pose { float pos[3], com[3], rot[16], render[16], wheels[8][16]; };
    struct CarSlot { uint8_t* car; Pose prev, cur, shown; bool havePrev, haveCur, written; };
    CarSlot cars[22] = {};

    LARGE_INTEGER lastStep = {};
    int lastLoop = -100;
    double acc = 0.0;
    bool stepped = false, wasFixed = false;
    float camFrame = 0.0f;   // the real time the interpolated world moved on in this frame
    unsigned totalSteps = 0;
    unsigned stepSerial = 0;   // counts every fixed step as it starts

    // Car: +0x50 render position, +0x60 centre of mass, +0x90 orientation, +0xD0 render matrix,
    //      +0x130 4 wheel matrices, +0x230 4 brake matrices, +0x28 movement mode (5 = NISMover)
    void ReadPose(const uint8_t* c, Pose& p)
    {
        memcpy(p.pos, c + 0x50, 12); memcpy(p.com, c + 0x60, 12);
        memcpy(p.rot, c + 0x90, 64); memcpy(p.render, c + 0xD0, 64);
        memcpy(p.wheels, c + 0x130, sizeof(p.wheels));
    }
    void WritePose(uint8_t* c, const Pose& p)
    {
        memcpy(c + 0x50, p.pos, 12); memcpy(c + 0x60, p.com, 12);
        memcpy(c + 0x90, p.rot, 64); memcpy(c + 0xD0, p.render, 64);
        memcpy(c + 0x130, p.wheels, sizeof(p.wheels));
    }
    // Every written field must still hold the written value, +0x60 / +0x90 included.
    // A replay's RestoreSnapshot sets centre of mass and orientation, but not necessarily the render position / matrix.
    bool SamePose(const uint8_t* c, const Pose& p)
    {
        return !memcmp(c + 0x50, p.pos, 12) && !memcmp(c + 0x60, p.com, 12) && !memcmp(c + 0x90, p.rot, 64) && !memcmp(c + 0xD0, p.render, 64);
    }

    // rows 0..2 lerp'ed and re-orthonormalised (row scale kept), row 3 lerp'ed
    void LerpMatrix(float* o, const float* a, const float* b, float t)
    {
        for (int i = 0; i < 16; ++i) o[i] = a[i] + (b[i] - a[i]) * t;
        auto dot = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
        auto norm = [&](float* v) { const float l = sqrtf(dot(v, v)); if (l > 1e-6f) { v[0] /= l; v[1] /= l; v[2] /= l; } };
        const float s0 = sqrtf(dot(a, a)), s1 = sqrtf(dot(a + 4, a + 4)), s2 = sqrtf(dot(a + 8, a + 8));
        float* r0 = o; float* r1 = o + 4; float* r2 = o + 8;
        norm(r0);
        float d = dot(r1, r0); for (int k = 0; k < 3; ++k) r1[k] -= d * r0[k]; norm(r1);
        d = dot(r2, r0); for (int k = 0; k < 3; ++k) r2[k] -= d * r0[k];
        d = dot(r2, r1); for (int k = 0; k < 3; ++k) r2[k] -= d * r1[k]; norm(r2);
        for (int k = 0; k < 3; ++k) { r0[k] *= s0; r1[k] *= s1; r2[k] *= s2; }
    }
    void LerpPose(Pose& o, const Pose& a, const Pose& b, float t)
    {
        for (int k = 0; k < 3; ++k) { o.pos[k] = a.pos[k] + (b.pos[k] - a.pos[k]) * t; o.com[k] = a.com[k] + (b.com[k] - a.com[k]) * t; }
        LerpMatrix(o.rot, a.rot, b.rot, t);
        LerpMatrix(o.render, a.render, b.render, t);
        for (int w = 0; w < 8; ++w) LerpMatrix(o.wheels[w], a.wheels[w], b.wheels[w], t);
    }

    // World: +0x10 car count, +0x1C Car*[22]
    int WorldCars(uint8_t** out)
    {
        const uint8_t* world = At<uint8_t*>(pWorld);
        if (!world) return 0;
        const int n = std::clamp(*reinterpret_cast<const int*>(world + 0x10), 0, 22);
        for (int i = 0; i < n; ++i) out[i] = reinterpret_cast<uint8_t* const*>(world + 0x1C)[i];
        return n;
    }
    void ForgetCars() { for (auto& s : cars) s = {}; }
    void RestoreCars()   // before the steps: the true state back (unless someone else moved the car meanwhile)
    {
        uint8_t* list[22] = {}; const int n = WorldCars(list);
        for (int i = 0; i < 22; ++i)
        {
            CarSlot& s = cars[i];
            if (i >= n || list[i] != s.car) { s = {}; s.car = i < n ? list[i] : nullptr; continue; }
            if (s.car && s.written)
            {
                if (SamePose(s.car, s.shown)) WritePose(s.car, s.cur);
                else s.havePrev = s.haveCur = false;   // teleport / reset / another plugin: theirs stands
                s.written = false;
            }
        }
    }
    void SnapshotCars(bool prev)
    {
        for (auto& s : cars)
        {
            if (!s.car) continue;
            if (prev) { ReadPose(s.car, s.prev); s.havePrev = true; }
            else { ReadPose(s.car, s.cur); s.haveCur = true; }
        }
    }
    void InterpolateCars(float t)
    {
        for (auto& s : cars)
        {
            if (!s.car || !s.havePrev || !s.haveCur) continue;
            const float dx = s.cur.pos[0] - s.prev.pos[0], dy = s.cur.pos[1] - s.prev.pos[1], dz = s.cur.pos[2] - s.prev.pos[2];
            if (dx * dx + dy * dy + dz * dz > 4.0f) continue;   // > 2 m in 5 ms: a teleport
            LerpPose(s.shown, s.prev, s.cur, t);
            WritePose(s.car, s.shown);
            s.written = true;
        }
    }
    // ---- part 15: the moving world ----
    // WorldAnims (0x435980, per step from World::DoTimestep) write their pose with SpaceNode::SetLocal (0x40EFE0: copies
    // to +0x50, marks the node dirty; the world matrix is rebuilt when drawn). Kept per node: the last two step poses.
    struct AnimSlot { uint8_t* node; float prev[16], cur[16], shown[16]; bool havePrev, written, touched; };
    std::vector<AnimSlot> anims;
    bool inSteps = false;
    void SetLocal(uint8_t* node, const float* m) { reinterpret_cast<void(__thiscall*)(void*, const float*)>(fnSetLocal)(node, m); }
    void NoteAnimPose(uint8_t* node, const float* m)
    {
        if (!inSteps) return;
        auto it = std::find_if(anims.begin(), anims.end(), [node](const AnimSlot& a) { return a.node == node; });
        if (it == anims.end()) { it = anims.insert(anims.end(), AnimSlot{ node }); memcpy(it->cur, m, 64); }
        else { memcpy(it->prev, it->cur, 64); memcpy(it->cur, m, 64); it->havePrev = true; }
        it->touched = true;
    }
    void __fastcall AnimPoseHook(uint8_t* node, void*, const float* m)   // class 0x435980: the SetLocal call at 0x435A3F
    {
        SetLocal(node, m);
        NoteAnimPose(node, m);
    }
    void AnimCopyHook(SafetyHookContext& ctx)   // class 0x4363C0 copies to +0x50 itself (0x436416): esi node, edi pose
    {
        NoteAnimPose(reinterpret_cast<uint8_t*>(ctx.esi), reinterpret_cast<const float*>(ctx.edi));
    }
    void RestoreAnims()   // before the steps: the step pose back; a node someone else set meanwhile is theirs (slot dropped)
    {
        for (auto& a : anims)
        {
            if (a.written && memcmp(a.node + 0x50, a.shown, 64)) { a.node = nullptr; continue; }
            if (a.written) SetLocal(a.node, a.cur);
            a.written = a.touched = false;
        }
        std::erase_if(anims, [](const AnimSlot& a) { return !a.node; });
    }
    void ForgetAnims() { RestoreAnims(); anims.clear(); }
    void InterpolateAnims(float t)
    {
        for (auto& a : anims)
        {
            if (!a.havePrev) continue;
            const float dx = a.cur[12] - a.prev[12], dy = a.cur[13] - a.prev[13], dz = a.cur[14] - a.prev[14];
            if (dx * dx + dy * dy + dz * dz > 100.0f) continue;   // > 10 m in 5 ms: the animation started over
            LerpMatrix(a.shown, a.prev, a.cur, t);
            SetLocal(a.node, a.shown);
            a.written = true;
        }
    }
    // ServiceSpaceNodes 0x638070 frees the nodes on the delete list (linked through node+0, the list head is the end);
    // inside a step and from scene teardown - the fix's slots for them go first
    SafetyHookInline shServiceNodes = {};
    void __cdecl ServiceNodesHook()
    {
        if (!anims.empty())
            for (uint8_t* p = *reinterpret_cast<uint8_t**>(pDeadNodes); p && p != reinterpret_cast<uint8_t*>(pDeadNodes); p = *reinterpret_cast<uint8_t**>(p))
                std::erase_if(anims, [p](const AnimSlot& a) { return a.node == p; });
        shServiceNodes.unsafe_ccall();
    }

    // online ApplySpeed (0x601A60) syncs the world clock with the other players per frame: there the world steps as vanilla
    bool Online() { return At<uint8_t>(pNetwork + 0x21) || At<int>(0x8669F4) > 0 || At<int>(0x866A14) > 0; }

    bool NisCarsBound()
    {
        uint8_t* list[22] = {}; const int n = WorldCars(list);
        for (int i = 0; i < n; ++i) if (list[i] && *reinterpret_cast<const int*>(list[i] + 0x28) == 5) return true;
        return false;
    }
    bool ReplayPlaying()   // ReplayManager+0 != 0: playback (keeps the vanilla path)
    {
        const uint8_t* rm = At<uint8_t*>(pReplayManager);
        return !rm || *reinterpret_cast<const int*>(rm) != 0;
    }

    bool ReplayRecording();
    double stepLength = kStep;   // the last step's time without World+0x108 (jump-cam slow motion) and GameSpeed
    double frameScaled = 0.0, frameUnscaled = 0.0;   // the frame's steps with / without World+0x108
    float StepOnce(void* world, bool joy, bool emptyInput = false)
    {
        float dt = reinterpret_cast<float(__thiscall*)(void*)>(fnGetTimestep)(world);
        // GetTimestep returns ticks x World+0x108 and may set +0x108 back to 1.0 itself before it reads it - read after
        const float scale = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(world) + 0x108);
        stepLength = dt > 0.0f ? double(dt) / (scale > 0.0001f ? scale : 1.0f) : 0.0;
        frameScaled += dt; frameUnscaled += stepLength;
        dt = reinterpret_cast<float(__thiscall*)(void*, float)>(fnApplySpeed)(reinterpret_cast<void*>(pNetwork), dt);
        At<float>(pWorldTimeElapsed) = dt;
        StepFixes(dt);
        At<int>(pNeedPrepare) = 0;
        if (joy)
        {
            // Input.ixx keeps the front-end events out of the recording. The dyno (RaceMode 0x89E7B0 == 8) records too
            // (setup 0x57AAD0 only skips modes 0 and 7), but its tuning screens read their menu input inside the world
            // step and there is no replay of it to protect.
            bRecordingStepInput = ReplayRecording() && *reinterpret_cast<const int*>(0x89E7B0) != 8;
            reinterpret_cast<void(__cdecl*)()>(fnGenerateJoyEvents)();
            bRecordingStepInput = false;
        }
        else if (emptyInput && fnAddData)   // part 11: recording, a step without input: its empty packet where GenerateJoyEvents writes it
            reinterpret_cast<void(__thiscall*)(void*, int, int, int)>(fnAddData)(At<void*>(pReplayManager), 0, 8, 0);
        reinterpret_cast<void(__thiscall*)(void*)>(fnNetAfterJoy)(reinterpret_cast<void*>(pNetwork));
        reinterpret_cast<void(__thiscall*)(void*, float)>(fnDoTimestep)(world, dt);
        reinterpret_cast<void(__thiscall*)(void*)>(fnReplayAfter)(At<void*>(pReplayManager));
        return dt;
    }

    // part 11: replay bookkeeping per step
    uint8_t* Replay() { return At<uint8_t*>(pReplayManager); }
    bool ReplayRecording() { const uint8_t* rm = Replay(); return rm && *reinterpret_cast<const int*>(rm + 4) != 0; }
    bool ReplayHold() { const uint8_t* rm = Replay(); return rm && *reinterpret_cast<const int*>(rm + 0x1C) != 0; }   // paused / slow-motion skip
    double playDt = kStep;              // length of the last played-back step
    int lastWorldLoop = -1;

    // replay menu slow motion (RM+0x18, pause RM+0x14): BeginFrame sets the hold RM+0x1C for 3 of 4 frames (0x5810EF,
    // RealLoop % 4), read inside it (0x57D009) and by the main loop. With the fixed step the hold stays 0 - the flag is
    // hidden from it for the call - and WorldStep plays a quarter of the real time instead.
    void __fastcall BeginFrameHook(uint8_t* rm, void*)
    {
        int& slow = *reinterpret_cast<int*>(rm + 0x18);
        if (!bFixedStep || Online() || !slow || *reinterpret_cast<const int*>(rm + 0x14))
        {
            reinterpret_cast<void(__thiscall*)(void*)>(fnBeginFrame)(rm);
            return;
        }
        const int keep = slow;
        slow = 0; *reinterpret_cast<int*>(rm + 0x1C) = 0;
        reinterpret_cast<void(__thiscall*)(void*)>(fnBeginFrame)(rm);
        slow = keep;
    }
    bool slowHooked = false;   // BeginFrameHook sits in the main loop (else vanilla's hold stands and the quarter is not controlled by the fix)
    bool ReplaySlowMotion() { const uint8_t* rm = Replay(); return rm && *reinterpret_cast<const int*>(rm + 0x18) && !*reinterpret_cast<const int*>(rm + 0x14); }

    // a replay that leaves its recording closes without a word: checksum (RM+0xC, 0x5FA7F4) or stream read error (RM+8)
    int abortSeen = 0;
    bool wasPlaying = false;
    void NoteReplayAbort(bool playing)
    {
        const uint8_t* rm = Replay();
        const int now = rm ? (*reinterpret_cast<const int*>(rm + 0xC) ? 1 : 0) | (*reinterpret_cast<const int*>(rm + 8) ? 2 : 0) : 0;
        if (playing && !wasPlaying) abortSeen = now;   // a new playback: only what happens from here on
        if (now & ~abortSeen)
            DiagNote("Replay: left the recording at WorldLoop %d (%s) - the game closes the replay", pWorldLoop ? At<int>(pWorldLoop) : -1,
                     (now & ~abortSeen & 1) ? "checksum of the cars differs from the recording" : "stream read error");
        abortSeen = now;
        wasPlaying = playing;
    }

    // ReplayManager::HandleSnapshot 0x57BFE0 (thiscall, ReplaySnapshot*) takes and restores every replay snapshot
    // (Car::DoSnapshot -> CarState::DoSnapshot saves Car+0x50 / +0x60 / +0x90).
    //  - Snapshots are taken in BeginFrame at the frame's start, while the cars still hold the interpolated pose.
    //    A replay would then start from a pose the recording never had, and the per-step checksum (Car+0x60/+0x64)
    //    of its first step would fail and close the replay.
    //  - Taking: the true state goes into the cars for the snapshot, and the shown pose comes back after it.
    //  - Restoring (snapshot+0x41 set by RestoreSnapshot 0x57C1E2): the game sets the cars; the remembered poses are dropped.
    SafetyHookInline shHandleSnapshot = {};
    void __fastcall HandleSnapshotHook(void* rm, void*, uint8_t* snap)
    {
        if (snap && snap[0x41])
        {
            shHandleSnapshot.unsafe_thiscall(rm, snap);
            ForgetCars(); ForgetAnims();
            return;
        }
        bool swapped[22] = {};
        for (int i = 0; i < 22; ++i)
        {
            CarSlot& c = cars[i];
            if (c.car && c.written && c.haveCur && SamePose(c.car, c.shown)) { WritePose(c.car, c.cur); swapped[i] = true; }
        }
        shHandleSnapshot.unsafe_thiscall(rm, snap);
        // CarState::DoSnapshot (0x59F552) rounds Car+0x60 on the live car and rebuilds the render matrices.
        // The state after it is the true one, so it is read back before the shown pose goes in.
        // Otherwise the live race would lose the rounding the replay starts with, and playback would diverge.
        for (int i = 0; i < 22; ++i)
            if (swapped[i]) { ReadPose(cars[i].car, cars[i].cur); WritePose(cars[i].car, cars[i].shown); }
    }

    // ---- XtendedInput steering in replays ----
    // XtendedInput writes its own steering handler into RealDriver::AddJoyHandlers (push at 0x41E082, event 0x8F). It
    // ignores the event and reads pad / keyboard live, so a replay's recorded steer events steered by the live pad. Here
    // the game's handler (0x407750) goes back; XtendedInput's function only computes the value, which goes into the live
    // steer event (poll 0x57B0B0) before the replay records it. Live and replay then steer from the same byte.
    typedef void(__cdecl* SteerHandler_t)(int port, int ev, int value, void* driver);
    SteerHandler_t xiSteer = nullptr;
    uint32_t* pSteerPush = nullptr;
    uintptr_t gameSteerHandler = 0;
    SafetyHookInline shLivePoll = {};
    void TakeBackSteering()   // once, at the first live poll: every ASI is loaded and patched by then
    {
        const uintptr_t h = *pSteerPush;
        if (h == gameSteerHandler) return;
        HMODULE m = nullptr;
        char path[MAX_PATH] = "";
        const bool named = GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(h), &m) &&
                           GetModuleFileNameA(m, path, MAX_PATH);
        for (char* c = path; *c; ++c) *c = static_cast<char>(tolower(static_cast<unsigned char>(*c)));
        if (!named || !strstr(path, "xtendedinput"))
        {
            DiagNote("Timebase: steering handler replaced by an unknown plugin - left alone, replays may follow live input");
            return;
        }
        injector::WriteMemory<uint32_t>(pSteerPush, static_cast<uint32_t>(gameSteerHandler), true);
        xiSteer = reinterpret_cast<SteerHandler_t>(h);
        DiagNote("Timebase: XtendedInput steering goes into the replay (its function computes the value, the game's handler applies it)");
    }
    // the inverse of the game's steer handler: steer = (v - 128) * -1/128
    uint8_t SteerByte(float s) { return static_cast<uint8_t>(std::clamp(static_cast<int>(lroundf(128.0f - s * 128.0f)), 0, 255)); }
    // the live poll appends events to its list (0x865980): count, then 12 bytes each (event, value, port, ...)
    int __fastcall LivePollHook(void* dev, void*, int a2, int a3, int a4, int* list)
    {
        static bool once = false;
        if (!once) { once = true; TakeBackSteering(); }
        const int first = *list;
        const int n = shLivePoll.unsafe_thiscall<int>(dev, a2, a3, a4, list);
        if (xiSteer)
        {
            uint8_t* events = reinterpret_cast<uint8_t*>(list + 1);
            for (int i = first; i < *list; ++i)
            {
                uint8_t* e = events + 12 * i;
                if (e[0] != 0x8F) continue;
                alignas(4) uint8_t driver[720] = {};      // XtendedInput only writes RealDriver+712
                xiSteer(e[2], 0x8F, e[1], driver);
                e[1] = SteerByte(*reinterpret_cast<const float*>(driver + 712));
            }
        }
        return n;
    }

    // ---- replay recording buffer ----
    // The game records into a 256 KB block (bMalloc call 0x57AB91) and stops recording when it is full. Input goes in
    // once per frame, so the block lasts about 2.7 minutes at 60 fps but under a minute at 175 fps. Here it is 8 MB
    // (about 19 minutes at 200 fps) from a separate allocation; its only free (0x57AA76) returns those blocks to it.
    constexpr int kReplayBytes = 8 << 20;
    std::vector<void*> replayBlocks;            // a demo replay hands its block on to the next one
    uintptr_t fnReplayFree = 0;                 // the call's own target (bFree 0x440540)
    void* __cdecl ReplayAlloc(int size, int)
    {
        void* p = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (p) { replayBlocks.push_back(p); return p; }
        DiagNote("Replay: no memory for the %d MB recording buffer", size >> 20);
        MessageBoxA(nullptr, "There is no memory left for the replay recording buffer.\n\nThe game will close now; please restart it.",
                    "NFSU2UltimateFix", MB_ICONERROR | MB_OK | MB_TOPMOST);
        ExitProcess(0);
    }
    void __cdecl ReplayFree(void* p)
    {
        if (auto it = std::find(replayBlocks.begin(), replayBlocks.end(), p); p && it != replayBlocks.end())
        {
            VirtualFree(p, 0, MEM_RELEASE);
            replayBlocks.erase(it);
            return;
        }
        reinterpret_cast<void(__cdecl*)(void*)>(fnReplayFree)(p);
    }


    // Nitrous flames and particles per frame, as without the fixed step
    //  - Per step, a frame would get several flame bursts at the step poses and several particle updates, while the car
    //    is drawn blended between the steps. At low frame rates the flames flicker.
    //  - The steps only note the flame requests (TriggerEffectHook) and skip the particle update (ParticleStepHook).
    //  - After the steps and the car blend, the particles move by the frame's time. Then the flames burst once at the
    //    drawn pose.
    struct FlameCall { uintptr_t car; int effect; float strength; int pos; int a4; };
    std::vector<FlameCall> flames;
    SafetyHookInline shTriggerEffect = {};
    uintptr_t fnParticleStep = 0, pWorldEffects = 0;
    void NoteFlame(uintptr_t car, int effect, float strength, int pos, int a4)
    {
        for (FlameCall& f : flames)
            if (f.car == car && f.effect == effect && f.pos == pos) { f.strength = strength; f.a4 = a4; return; }
        flames.push_back({ car, effect, strength, pos, a4 });
    }
    // replaces the call of AcidEffectSystem::DoTimeStep 0x492E10 at 0x60A181 (thiscall, dt): skipped inside the fixed steps
    void __fastcall ParticleStepHook(void* fx, void*, float dt)
    {
        if (inSteps) return;
        reinterpret_cast<void(__thiscall*)(void*, float)>(fnParticleStep)(fx, dt);
    }
    // lap flags of the frame's steps, for the HUD only
    SafetyHookInline shUpdateLaps = {}, shLapCounter = {};
    uintptr_t pCurrentRace = 0, fnGetRacingCar = 0;       // 0x890118, Race::GetRacingCar 0x5EEF60 (read at 0x4AA1BF / 0x4AA1C6)
    std::vector<std::pair<uint8_t*, uint8_t>> lapFlags;   // RacingCar, +0x0D | +0x0E << 1
    void __fastcall UpdateLapsHook(uint8_t* rc, void*) noexcept
    {
        shUpdateLaps.unsafe_thiscall<void>(rc);
        if (!inSteps) return;
        const uint8_t f = uint8_t((rc[0x0D] ? 1 : 0) | (rc[0x0E] ? 2 : 0));
        if (!f) return;
        for (auto& [car, flags] : lapFlags) if (car == rc) { flags |= f; return; }
        lapFlags.emplace_back(rc, f);
    }
    int __fastcall LapCounterHook(void* hud, void*, void* player) noexcept
    {
        // the player's racing car, found as LapCounter::Update finds it (Player+4): a car of an ended race is never written
        void* race = At<void*>(pCurrentRace);
        uint8_t* rc = race ? reinterpret_cast<uint8_t*(__thiscall*)(void*, void*)>(fnGetRacingCar)(race, *reinterpret_cast<void**>(static_cast<uint8_t*>(player) + 4)) : nullptr;
        auto it = std::find_if(lapFlags.begin(), lapFlags.end(), [rc](const auto& e) { return e.first == rc; });
        if (!rc || it == lapFlags.end()) return shLapCounter.unsafe_thiscall<int>(hud, player);
        const uint8_t old0 = rc[0x0D], old1 = rc[0x0E];
        if (it->second & 1) rc[0x0D] = 1;
        if (it->second & 2) rc[0x0E] = 1;
        const int r = shLapCounter.unsafe_thiscall<int>(hud, player);
        rc[0x0D] = old0; rc[0x0E] = old1;
        return r;
    }

    void ParticlesPerFrame(float dt)   // existing particles move first, so the new burst starts at the drawn exhaust
    {
        if (dt > 0.0f) reinterpret_cast<void(__thiscall*)(void*, float)>(fnParticleStep)(reinterpret_cast<void*>(pWorldEffects), dt);
        for (const FlameCall& f : flames) shTriggerEffect.unsafe_thiscall<uintptr_t>(f.car, f.effect, f.strength, f.pos, f.a4);
        flames.clear();
    }

    // replaces MainLoop 0x5813C4..0x58141B (GetTimestep -> GameSpeed -> GenerateJoyEvents -> DoTimestep -> ReplayManager)
    void __cdecl WorldStep()
    {
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        const int loop = At<int>(pRealLoopCounter);
        double frame = lastStep.QuadPart ? double(now.QuadPart - lastStep.QuadPart) / double(freq.QuadPart) : kStep;
        if (loop != lastLoop + 1) frame = kStep;   // first frame after pause / menu / load
        lastStep = now; lastLoop = loop;
        frame = (std::min)(frame, double(kMaxSteps * kStep));

        void* world = At<void*>(pWorld);
        if (!bFixedStep || !Replay() || Online())
        {
            if (wasFixed) { RestoreCars(); ForgetCars(); ForgetAnims(); wasFixed = false; }
            stepped = false; acc = 0.0;
            StepOnce(world, true);   // vanilla
            return;
        }
        const bool playing = ReplayPlaying();
        camFrame = static_cast<float>(frame);
        if (!wasFixed) { ForgetCars(); ForgetAnims(); acc = kStep; wasFixed = true; }

        // Put the true state back, unless someone else set the car meanwhile (SamePose checks every written field).
        // A replay's RestoreSnapshot sets Car+0x60. Writing the last live state over it would break the replay's per-step
        // checksum (World::CalculateDebugChecksum 0x5F0F70 = Car+0x60/+0x64 + WorldTimer) and close the replay.
        RestoreCars();
        RestoreAnims();
        // a replay start / seek moved WorldLoopCounter: no blend across it
        if (pWorldLoop && lastWorldLoop >= 0 && At<int>(pWorldLoop) != lastWorldLoop) { ForgetCars(); ForgetAnims(); acc = playing ? 0.0 : kStep; }
        const double rate = playing && slowHooked && ReplaySlowMotion() ? 0.25 : 1.0;   // the replay menu's slow motion: a quarter
        acc += frame * rate;
        int n = 0;
        double h = playing ? playDt : kStep;
        inSteps = true;
        frameScaled = frameUnscaled = 0.0;
        while (n < kMaxSteps && acc >= h)
        {
            if (n == 0) lapFlags.clear();                    // a frame without a step keeps the last frame's flags, as vanilla
            if (n > 0)
            {
                // a further step in this frame: what the main loop does once per frame, per step - the input mode
                // (0x5812C1: drag controller on / off), then BeginFrame (0x581388: re-arms recording, the playback
                // window, pause)
                if (fnInputModes) reinterpret_cast<void(__cdecl*)()>(fnInputModes)();
                BeginFrameHook(Replay(), nullptr);
                if (ReplayHold()) break;
            }
            if (playing && !ReplayPlaying()) break;          // the recording ended in this frame
            SnapshotCars(true);                              // the pose before this step (the last one is kept)
            if (!playing) At<int>(pTicks) = 9;               // 9 / 1800 s: what GetTimestep returns and records
            // input: live once per frame (before its first step); recording: the other steps get an empty packet, so
            // every recorded step is (time, input); playback reads the packet of every step
            const bool joy = n == 0 || playing;
            const bool recording = !playing && ReplayRecording();
            ++stepSerial;
            const float dt = StepOnce(world, joy, recording);
            reinterpret_cast<void(__cdecl*)()>(fnAdvanceWorldTime)();   // clocks per step; zeroes WorldTimeElapsed
            if (playing) { playDt = dt > 0.0001f && stepLength > 0.0001 ? stepLength : kStep; acc -= playDt; h = playDt; }
            else acc -= kStep;
            ++n;
        }
        inSteps = false;
        if (n == kMaxSteps && acc > h) acc = h * 0.999;
        if (acc < 0.0) acc = 0.0;
        if (n)
        {
            SnapshotCars(false);
            std::erase_if(anims, [](const AnimSlot& a) { return !a.touched; });   // stopped / gone: no blend
        }
        const float t = static_cast<float>(std::clamp(acc / h, 0.0, 1.0));
        InterpolateCars(t);
        InterpolateAnims(t);
        if (pWorldLoop) lastWorldLoop = At<int>(pWorldLoop);
        NoteReplayAbort(playing);
        // cameras, FEng, sound, rain, sky: the frame's time with the slow motions its steps ran with (a frame without a
        // step: the current one)
        const float scale = frameUnscaled > 0.0 ? static_cast<float>(frameScaled / frameUnscaled) : *reinterpret_cast<const float*>(static_cast<const uint8_t*>(world) + 0x108);
        At<float>(pWorldTimeElapsed) = static_cast<float>(frame * rate) * At<float>(pGameSpeed) * scale;
        if (fnParticleStep) ParticlesPerFrame(At<float>(pWorldTimeElapsed));   // the cars hold the drawn pose here
        At<int>(pNeedPrepare) = 0;
        stepped = true;
        totalSteps += n;
        fsSteps = n;
        fsBlend = t;
    }

    // the main loop's own AdvanceWorldTime call (0x5814EA): after the fix's steps it only zeroes the elapsed time
    void __cdecl AdvanceWorldTail()
    {
        if (stepped) { At<float>(pWorldTimeElapsed) = 0.0f; At<int>(pNeedPrepare) = 1; stepped = false; return; }
        reinterpret_cast<void(__cdecl*)()>(fnAdvanceWorldTime)();
    }

    __declspec(naked) void StepStub()
    {
        __asm
        {
            call WorldStep
            mov byte ptr [esp + 0xC], 0     // the loop's "stepped" flag (0x581412 did this)
            jmp dword ptr [StepResume]
        }
    }

    // Drift race: the current drift's points in the middle of the screen (SP_Drift_Point) show while a flag is set.
    // The style points (World::DoTimestep -> StylePointsAccumulator::Update -> 0x4C8996) set it every step, the HUD
    // (Player::UpdateHud -> 0x4C86A8) clears it every frame after drawing. With more frames than steps the frames in
    // between found it cleared and hid the points, so they flickered. The HUD now keeps it while the last step set it.
    unsigned driftSetStep = 0;
    bool __cdecl DriftFlagKeep() { return wasFixed && driftSetStep == stepSerial; }
    __declspec(naked) void DriftFlagClearStub()
    {
        __asm
        {
            pushad
            call DriftFlagKeep
            test al, al
            popad
            jnz keep
            mov byte ptr [ebp + 0x20], 0     // what the 11 replaced bytes did (ebp = flag block)
            mov dword ptr [ebp + 0x18], 0
        keep:
            ret
        }
    }

    // ---------------------------------------------------------------- NIS chase + camera
    // NISMover chase 0x5A44A0 (thiscall body; dt, &target, angleDeg, bool impulse; ret 0x10), called at 0x5AB4CA.
    // impulse = false: RigidBody::SetState with the dead-beat x/y velocity (z, pitch, roll stay the physics');
    // impulse = true (vanilla after the 3rd frame): ApplyImpulse 0.2 m under the centre of mass -> pitch/roll rocking.
    void __fastcall ChaseHook(void* body, void*, float dt, const float* target, float angle, int impulse)
    {
        if (wasFixed) impulse &= ~0xFF;   // the bool is the low byte of the pushed dword
        reinterpret_cast<void(__thiscall*)(void*, float, const float*, float, int)>(fnChase)(body, dt, target, angle, impulse);
    }

    struct CamPose { float rot[16], pos[3]; unsigned step; };
    CamPose camPrev = {}, camCur = {};
    bool camHave = false;

    // Player+0x234 = bound NIS scene, Player+0x238 = camera mover, mover+0x1C = Camera (+0x00 view matrix, +0x40 position)
    void NisCamera()
    {
        const uint8_t* player = At<uint8_t*>(pPlayer1);
        uint8_t* mover = player ? *reinterpret_cast<uint8_t* const*>(player + 0x238) : nullptr;
        uint8_t* cam = mover ? *reinterpret_cast<uint8_t* const*>(mover + 0x1C) : nullptr;
        // only while the animation drives the cars: then the ICE camera moves per world step. Once the cars are free
        // (countdown, GO) it follows the interpolated cars every frame - blending it then makes the cars twitch.
        if (!bSmoothNisCamera || !wasFixed || !cam || !*reinterpret_cast<const uint32_t*>(player + 0x234) || !NisCarsBound()) { camHave = false; return; }
        CamPose now; memcpy(now.rot, cam, 64); memcpy(now.pos, cam + 0x40, 12); now.step = totalSteps;
        if (!camHave) { camPrev = camCur = now; camHave = true; }
        else if (now.step != camCur.step) { camPrev = camCur; camCur = now; }
        else camCur = now;
        const double shown = double(totalSteps) - 1.0 + acc / kStep;   // the cars show step S - 1 + alpha
        double t = 1.0;
        if (camCur.step != camPrev.step) t = (shown - camPrev.step) / double(camCur.step - camPrev.step);
        t = std::clamp(t, 0.0, 1.0);
        const float dx = camCur.pos[0] - camPrev.pos[0], dy = camCur.pos[1] - camPrev.pos[1], dz = camCur.pos[2] - camPrev.pos[2];
        if (dx * dx + dy * dy + dz * dz > 25.0f || t >= 1.0) return;   // a cut, or nothing to blend
        float m[16], p[3];
        LerpMatrix(m, camPrev.rot, camCur.rot, static_cast<float>(t));
        for (int k = 0; k < 3; ++k) p[k] = camPrev.pos[k] + (camCur.pos[k] - camPrev.pos[k]) * static_cast<float>(t);
        for (int j = 0; j < 3; ++j) m[12 + j] = -(p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j]);   // view row 3 = -p R
        m[15] = 1.0f;
        memcpy(cam, m, 64); memcpy(cam + 0x40, p, 12);
    }

    // Camera::SetCameraMatrix 0x447280 (thiscall: matrix, dt) works out the camera's speed as its move / dt (cam +0x1E0,
    // read by the motion blur 0x5CC460). The movers pass RealTimeElapsed, which the game rounds to 1/1800 s and carries
    // the rest (0x57EC23). The interpolated cars move by the exact frame time, so at high fps the speed, and with it the
    // blur strength, jumped by about 10 % from frame to frame. While the fixed step runs, dt is the frame time the world
    // moved on. Callers that pass anything else keep it.
    SafetyHookInline shSetCamera = {};
    void __fastcall SetCameraHook(void* cam, void*, const void* matrix, float dt)
    {
        if (stepped && camFrame > 0.0f && dt == *reinterpret_cast<const float*>(0x865198)) dt = camFrame;   // RealTimeElapsed
        shSetCamera.unsafe_thiscall(cam, matrix, dt);
    }

    // replaces the call of UpdateCameraMovers 0x44EFE0 at 0x581493 (whatever was there is called first)
    void __cdecl CameraMoversHook()
    {
        reinterpret_cast<void(__cdecl*)()>(fnCameraMovers)();
        NisCamera();
    }

    float* WritableFloat(uintptr_t a) { injector::UnprotectMemory(a, 4); return reinterpret_cast<float*>(a); }

    // replaces the call of the rain particle simulation 0x61E700 (thiscall, no dt: a fixed fall per call) at 0x61F3D8:
    // 60 calls per second of world time, as at vanilla's 60 fps (at most 3 per frame)
    float rainAcc = 0.0f;
    // each call sees its own 1/60 s of world time, so the gusts (driven by WorldTimeElapsed) keep their speed too
    void __fastcall RainSimHook(void* rain, void*)
    {
        const float frameElapsed = At<float>(pWorldTimeElapsed);
        rainAcc = std::min(rainAcc + std::max(frameElapsed, 0.0f), 3.0f / 60.0f);
        while (rainAcc >= 1.0f / 60.0f)
        {
            At<float>(pWorldTimeElapsed) = 1.0f / 60.0f;
            reinterpret_cast<void(__thiscall*)(void*)>(fnRainSim)(rain);
            rainAcc -= 1.0f / 60.0f;
        }
        At<float>(pWorldTimeElapsed) = frameElapsed;
    }

    // Car effects from the terrain (Car::TriggerCarTerrainEffects 0x5F5730) run per world step but are made for 60 calls
    // per second. Scaling the strength does not help, because a burst emitter spawns its first particle on every call
    // (3.3x the tyre smoke at 200 Hz). So each emitter (car, effect, wheel) lets only 60 calls per second of world time
    // through, at full strength, as at 60 fps. One-shot callers and the bottom-out sparks (one event per impact) are not thinned.
    struct EffectSlot { uintptr_t car; int effect; int pos; float acc; };
    EffectSlot effectSlots[64] = {};
    unsigned effectNext = 0;
    uintptr_t __fastcall TriggerEffectHook(uintptr_t car, void* edx, int effect, float strength, int pos, int a4)
    {
        const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
        const bool terrain = ret >= terrainFxLo && ret < terrainFxHi;
        // the nitrous flames (effects 10 and 13, 0x5F5F4A / 0x5F5FF4 / 0x5F602D / 0x5F60B0): once per frame (ParticlesPerFrame)
        if (terrain && inSteps && fnParticleStep && (effect == 10 || effect == 13)) { NoteFlame(car, effect, strength, pos, a4); return 0; }
        if (terrain && ret != bottomOutRet && effect != 10 && effect != 13)
        {
            EffectSlot* s = nullptr;
            for (EffectSlot& e : effectSlots)
                if (e.car == car && e.effect == effect && e.pos == pos) { s = &e; break; }
            if (!s)                                                    // new emitter: its first call goes through
            {
                s = &effectSlots[effectNext++ % 64];
                *s = { car, effect, pos, 1.0f };
            }
            s->acc = std::min(1.0f, s->acc + std::max(0.0f, At<float>(pWorldTimeElapsed) * 60.0f));
            if (s->acc < 1.0f - 1e-4f) return 0;                      // thinned out
            s->acc -= 1.0f;
        }
        return shTriggerEffect.unsafe_thiscall<uintptr_t>(car, effect, strength, pos, a4);
    }

    // replaces the call of EAXSound::Update 0x483B40 at 0x5814A8 (thiscall, ecx = EAXSound [0x82B884], dt = RealTimeElapsed
    // [0x865198], ret 4). It skips until > 15 ms have passed (0x787AF4, stamp at +0xA4) and then uses only this frame's dt.
    float audioAcc = 0.0f;
    void __fastcall EAXSoundUpdateHook(uint8_t* sound, void*, float dt)
    {
        audioAcc = std::min(audioAcc + dt, 0.25f);                          // paused / loading: no huge catch-up step
        // the 15 ms gate compares the 32-bit 10 MHz ticker (0x43BDF0) with the stamp as a signed difference: after more
        // than 214.7 s without a run (minimised / covered) it looks negative and the sound stays frozen for another 214.7 s;
        // the stamp is moved to half that distance (the game reads the clock again a few ticks later)
        uint32_t& gate = *reinterpret_cast<uint32_t*>(sound + 0xA4);
        const uint32_t now = reinterpret_cast<uint32_t(__cdecl*)()>(0x43BDF0)();
        if (static_cast<int32_t>(now - gate) < 0) gate = now - 0x40000000;
        const uint32_t stamp = *reinterpret_cast<const uint32_t*>(sound + 0xA4);
        reinterpret_cast<void(__fastcall*)(uint8_t*, void*, float)>(fnEAXSoundUpdate)(sound, nullptr, audioAcc);
        if (*reinterpret_cast<const uint32_t*>(sound + 0xA4) != stamp) audioAcc = 0.0f;   // it really ran: start again
    }
}

class Timebase
{
public:
    Timebase()
    {
        // Patched synchronously in the init event, not on a worker thread.
        WFP::onInitEvent() += []()
        {
            using namespace TB;
            CIniReader iniReader(WSF_INI);
            nFPSLimit = iniReader.ReadInteger("DISPLAY", "FPSLimit", -1);
            bSmoothPacing = iniReader.ReadInteger("DISPLAY", "FramePacing", 0) != 0;
            bFixedStep = iniReader.ReadInteger("HIGHFPS", "FixedStep", 1) != 0;
            bSmoothNisCamera = iniReader.ReadInteger("HIGHFPS", "SmoothCutsceneCamera", 1) != 0;
            bHighFPSAudio = iniReader.ReadInteger("HIGHFPS", "HighFPSAudioFix", 1) != 0;
            bHighFPSRain = iniReader.ReadInteger("HIGHFPS", "HighFPSRainFix", 1) != 0;
            bLightTrailFix = iniReader.ReadInteger("HIGHFPS", "LightTrailFix", 1) != 0;
            bHighFPSFixes = iniReader.ReadInteger("HIGHFPS", "HighFPSFixes", 1) != 0;
            nLightTrailBlend = iniReader.ReadInteger("GRAPHICS", "LightTrailBlend", 0);
            bUncappedLoading = iniReader.ReadInteger("DISPLAY", "UncappedLoading", 1) != 0;
            bFrameStats = iniReader.ReadInteger("DIAGNOSTICS", "FrameStats", 0) != 0;
            {
                auto st = hook::pattern("DB 44 24 1C D8 0D ? ? ? ? D8 1D ? ? ? ? DF E0 F6 C4 41 75 0D 83 3D ? ? ? ? 03");   // 0x50B4A8
                if (st.size() == 1) pGameFlowState = *st.get_first<int*>(0x19);                                             // 0x8654A4
                pRc = GameFlowManager::pRaceCoordinator;
                if (!pGameFlowState) bUncappedLoading = false;
            }
            QueryPerformanceFrequency(&freq);

            // every site first: another EXE leaves Timebase off and says so once, instead of crashing
            {
                static const struct { const char* what; const char* pat; } kSites[] = {
                    { "frame limit", "D9 05 ? ? ? ? B9 64 00 00 00 D8 64" },
                    { "frame limit reset", "D9 05 ? ? ? ? D8 74 ? ? D9 1D ? ? ? ? C3" },
                    { "Delta call", "E8 ? ? ? ? 83 C4 ? E8 ? ? ? ? B9 ? ? ? ? 8B F8" },
                    { "Present call", "FF 51 44 3D 68 08 76 88" },
                    { "screen fades", "68 89 88 08 3D" },
                    { "streak decay", "68 AA 5A 78 FF" },
                    { "road wetness", "D8 0D ? ? ? ? EB 06 D8 0D ? ? ? ? D8 ? ? ? ? 00" },
                    { "nitro blur", "D9 05 ? ? ? ? D8 05 ? ? ? ? EB 0C D9 05 ? ? ? ? D8 25 ? ? ? ? D9 1D" },
                    { "main loop", "8B 0D ? ? ? ? E8 ? ? ? ? 51 B9 ? ? ? ? D9 1C 24 E8 ? ? ? ? D9 54 24 14 D9 1D ? ? ? ? 89 1D ? ? ? ? E8 ? ? ? ? B9 ? ? ? ? E8 ? ? ? ? 8B 44 24 14 8B 0D ? ? ? ? 50 E8 ? ? ? ? 8B 0D ? ? ? ? 88 5C 24 0C E8 ? ? ? ? EB" },
                    { "player", "8B 0D ? ? ? ? 0F B6 71 21" },
                    { "AdvanceWorldTime call", "E8 ? ? ? ? 38 5C 24 0C 75 0A" },
                    { "NIS chase call", "E8 ? ? ? ? D9 44 24 14 88 9E 94 00 00 00" },
                    { "camera movers call", "E8 ? ? ? ? 8B 0D ? ? ? ? 3B CB 74 0B" },
                    { "EAXSound::Update call", "8B 0D ? ? ? ? 3B CB 74 0B A1 ? ? ? ? 50 E8" },
                    { "rain gate", "D9 44 24 04 D9 E1 D8 1D ? ? ? ? DF E0 F6 C4 41 ? ? ? ? ? ? 8B 8E EC 01 00 00 51 8B CE E8" },
                    { "rain simulation call", "8B CE C7 86 D4 50 00 00 00 00 80 3F E8" },
                    { "trail pass flares", "53 56 E8 ? ? ? ? 53 56 E8 ? ? ? ? 53 56 E8 ? ? ? ? 56 E8 ? ? ? ? 53 56 E8 ? ? ? ? 53 53 56 E8 ? ? ? ? 8B 0D" },
                    { "flare vertex colour", "D9 E0 89 B4 24 E0 01 00 00 D9 94 24 10 02 00 00 89 B4 24 E4 01 00 00" },
                    { "trail composite", "6A FF 6A 02 6A 02 6A 01 8D 44 24 10 50 68 ? ? ? ? 6A 01 51 E8" },
                    { "car neon", "8B 86 14 2C 00 00 51 8D 96 18 2C 00 00 52 50 57 53 55 8B CE E8" },
                    { "overbright bloom factor", "DB 05 ? ? ? ? 39 35 ? ? ? ? 74 08 DD D8 D9 05 ? ? ? ? E8 ? ? ? ? 8B 0D ? ? ? ? 8B 11 8B F0 C1 E6 08 0B F0 C1 E6 08 0B F0 C1 E6 08 0B F0 56 68 C1 00 00 00" },
                    { "replay begin frame", "8B 0D ? ? ? ? E8 ? ? ? ? 8B 15 ? ? ? ? 39 5A 1C 74 2C" },
                    { "replay add data", "56 8B F1 8B 46 04 85 C0 74 4A 8B 44 24 10 8B 4C 24 0C 8B 54 24 08" },
                    { "world loop counter", "A1 ? ? ? ? 40 89 46 7C D9 05" },
                    { "replay snapshot", "56 8B 74 24 08 57 8D 46 08 8B F9 68 ? ? ? ? 50 89 B7 A0 00 00 00 E8" },
                    { "replay playback wait", "8B 08 83 C4 04 85 C9 0F 84 ? ? ? ? 8B 48 18 85 C9 0F 85" },
                    { "FEng clock", "D9 05 ? ? ? ? 50 D8 0D ? ? ? ? E8 ? ? ? ? 8B 4F 08 50 E8" },
                    { "real-time frame counter", "DD D8 75 05 B8 01 00 00 00 D9 05" },
                    { "dyno camera", "8B 4E 34 89 4E 2C DB 05 ? ? ? ? D8 0D ? ? ? ? D9 C0" },
                    { "garage wheel spin", "85 C0 75 31 D9 05 ? ? ? ? D8 05 ? ? ? ? D9 15" },
                    { "car effects", "51 8B 81 54 05 00 00 85 C0 89 44 24 00 0F 84" },
                    { "car terrain effects", "55 8B EC 83 E4 F0 83 EC 74 D9 05 ? ? ? ? 53 56 8B F1 D8 9E AC 09 00 00" },
                    { "orbit camera zoom", "81 7E 58 00 00 80 3F 74 09 D9 46 58 D8 4E 48 D9 5E 48 D9 46 48" },
                    { "orbit camera yaw", "66 8B 4E 3C 66 01 4E 32 8B 46 68" },
                    { "orbit camera pitch", "66 8B 46 38 66 01 46 30 8B 0D" },
                };
                std::string missing;
                for (const auto& site : kSites)
                    if (hook::pattern(site.pat).empty()) missing += std::string("\n- ") + site.what;
                if (!missing.empty())
                {
                    DiagNote("Timebase: OFF - this SPEED2.EXE is not v1.2 US, not found:%s", missing.c_str());
                    MessageBoxA(nullptr, ("This SPEED2.EXE is not the one the time base was made for (v1.2 US). Not found:" + missing +
                        "\n\nThe time base (frame limiter, pacing, fixed step, high-fps fixes) stays off; the game runs as without it.").c_str(),
                        "NFSU2UltimateFix - Timebase", MB_ICONWARNING | MB_OK | MB_TOPMOST);
                    return;
                }
            }

            // ---- frame limiter: the call of Delta (0x5812ED) ----
            hTimer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
            if (!hTimer) hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
            pLimitMinimumVideoTimeElapsed = *hook::pattern("D9 05 ? ? ? ? B9 64 00 00 00 D8 64").count(1).get(0).get<uint32_t>(2);   // 0x865558
            pLimitReset = *hook::pattern("D9 05 ? ? ? ? D8 74 ? ? D9 1D ? ? ? ? C3").count(1).get(0).get<uint32_t>(33);           // 0x7FB710
            injector::WriteMemory(pLimitMinimumVideoTimeElapsed, 0.0f, true);
            injector::WriteMemory(pLimitReset, 0.0f, true);
            auto pattern = hook::pattern("E8 ? ? ? ? 83 C4 ? E8 ? ? ? ? B9 ? ? ? ? 8B F8");                                          // 0x5812ED
            fnDelta = injector::GetBranchDestination(pattern.get_first()).as_int();
            pRealLoopCounter = *reinterpret_cast<uint32_t*>(fnDelta + 1);                                                       // 0x86514C
            injector::MakeCALL(pattern.get_first(), DeltaHook, true);

            // smooth pacing: wait right before Present (call [ecx+0x44] at 0x5D2BC6), just in time
            // both Present sites read once, before either is hooked (a hook changes the bytes the pattern looks for)
            uint8_t* presentCall = hook::get_pattern<uint8_t>("FF 51 44 3D 68 08 76 88 75 ? A1");                                // 0x5D2BC6
            static auto PresentHook = safetyhook::create_mid(presentCall, [](SafetyHookContext& regs)
            {
                RenderScalePresent(regs.esp);   // first: the GPU shrinks while the loop waits
                if (TB::bFrameStats) TB::FsBeforePresent();
                if (TB::bSmoothPacing && !TB::Loading()) TB::JitPresent();
                if (TB::bFrameStats) TB::FsAtPresent();
            });
            // the first instruction after the call + cmp the Present hook relocated: jne 0x5D2BCE (no overlap)
            bVRRCheck = iniReader.ReadInteger("DISPLAY", "VRRCheck", 1) != 0;
            if (bFrameStats || bVRRCheck)
            {
                static auto AfterPresentHook = safetyhook::create_mid(presentCall + 8, [](SafetyHookContext&)   // 0x5D2BCE
                {
                    if (TB::bFrameStats) TB::FsAfterPresent();
                    TB::VrrSample();
                });
                WFP::onBeforeReset() += []() { TB::VrrReset(); TB::vrrFixedRate = false; };
            }
            WFP::onBeforeReset() += []() { TB::refreshRate = 0.0f; };   // the window may be on another monitor now
            if (bFrameStats)
            {
                auto vs = hook::pattern("8B 15 ? ? ? ? 33 C0 85 D2 0F 94 C0 C6 05");                                            // 0x49B8B2 (DOVSync Act)
                if (vs.size() == 1) pVSync = *vs.get_first<int*>(2);                                                            // 0x870D24
                fsPath = CIniReader(WSF_INI).GetIniPath().parent_path() / "NFSU2UltimateFix.frames.log";
                FILE* fp = nullptr;
                if (_wfopen_s(&fp, fsPath.c_str(), L"a") == 0 && fp)
                {
                    SYSTEMTIME st; GetLocalTime(&st);
                    fprintf(fp, "\n--- %04d-%02d-%02d %02d:%02d:%02d  FPSLimit %d, FramePacing %d, WindowedMode %d (read at start; the refresh rate and V-Sync are read at the first line)\n",
                            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, nFPSLimit, bSmoothPacing ? 1 : 0, iniReader.ReadInteger("DISPLAY", "WindowedMode", 0));
                    fclose(fp);
                }
            }

            // ---- per-frame constants (written every frame by DeltaHook) ----
            auto ptr = hook::get_pattern<uint8_t>("68 89 88 08 3D");                                                                // 0x5DBEA9 screen fades
            pScreenFxStep = WritableFloat(reinterpret_cast<uintptr_t>(ptr + 1));
            ptr = hook::get_pattern<uint8_t>("68 AA 5A 78 FF");                                                                // 0x5CBB57 streak decay
            pStreakDecay = reinterpret_cast<uint32_t*>(WritableFloat(reinterpret_cast<uintptr_t>(ptr + 1)));
            ptr = hook::get_pattern<uint8_t>("D8 0D ? ? ? ? EB 06 D8 0D ? ? ? ? D8 ? ? ? ? 00");                                // 0x61F2CC wetness
            pWetRise = WritableFloat(*reinterpret_cast<uint32_t*>(ptr + 2));
            pWetDry = WritableFloat(*reinterpret_cast<uint32_t*>(ptr + 10));
            ptr = hook::get_pattern<uint8_t>("D9 05 ? ? ? ? D8 05 ? ? ? ? EB 0C D9 05 ? ? ? ? D8 25 ? ? ? ? D9 1D");           // 0x5CC4C5 nitro blur
            pNitroUp = WritableFloat(*reinterpret_cast<uint32_t*>(ptr + 2));
            pNitroDown = WritableFloat(*reinterpret_cast<uint32_t*>(ptr + 22));
            // The ramp moves [0x870900] toward its target (0 or 1) by the step until it is within 1/255. The game's
            // 0.2 / 0.1 land on the target exactly; per-frame steps do not, so the value jumped over it and back every
            // frame, and the motion blur went on and off while standing still. A step that crosses the target ends on it.
            pBlurRamp = *reinterpret_cast<float**>(ptr + 8);                                                                    // 0x870900
            if (*reinterpret_cast<const uint16_t*>(ptr - 0x30) == 0x05D9 && *reinterpret_cast<const uint16_t*>(ptr + 0x20) == 0x81D9)   // 0x5CC495 fld [0x870900], 0x5CC4E5 fld [ecx+0x1E8]
            {
                static auto RampBefore = safetyhook::create_mid(ptr - 0x30, [](SafetyHookContext&) { TB::blurRampPrev = *TB::pBlurRamp; });
                static auto RampAfter = safetyhook::create_mid(ptr + 0x20, [](SafetyHookContext& regs)
                {
                    const float target = *reinterpret_cast<const float*>(regs.esp + 4);                                // 0 or 1
                    if ((TB::blurRampPrev - target) * (*TB::pBlurRamp - target) < 0.0f) *TB::pBlurRamp = target;
                });
            }

            // ---- fixed step: MainLoop 0x5813C4..0x58141B ----
            auto blk = hook::get_pattern<uint8_t>("8B 0D ? ? ? ? E8 ? ? ? ? 51 B9 ? ? ? ? D9 1C 24 E8 ? ? ? ? D9 54 24 14 D9 1D ? ? ? ? 89 1D ? ? ? ? E8 ? ? ? ? B9 ? ? ? ? E8 ? ? ? ? 8B 44 24 14 8B 0D ? ? ? ? 50 E8 ? ? ? ? 8B 0D ? ? ? ? 88 5C 24 0C E8 ? ? ? ? EB");
            pWorld              = *reinterpret_cast<uint32_t*>(blk + 0x02);                          // 0x890080
            fnGetTimestep       = injector::GetBranchDestination(blk + 0x06).as_int();              // 0x5EA360
            pNetwork            = *reinterpret_cast<uint32_t*>(blk + 0x0D);                          // 0x89CF48
            fnApplySpeed        = injector::GetBranchDestination(blk + 0x14).as_int();              // 0x601A60
            pWorldTimeElapsed   = *reinterpret_cast<uint32_t*>(blk + 0x1F);                          // 0x865154
            pNeedPrepare        = *reinterpret_cast<uint32_t*>(blk + 0x25);                          // 0x7FB728
            fnGenerateJoyEvents = injector::GetBranchDestination(blk + 0x29).as_int();              // 0x5809C0
            fnNetAfterJoy       = injector::GetBranchDestination(blk + 0x33).as_int();              // 0x5F0130
            fnDoTimestep        = injector::GetBranchDestination(blk + 0x43).as_int();              // 0x609CE0
            pReplayManager      = *reinterpret_cast<uint32_t*>(blk + 0x4A);                          // 0x8650B8
            fnReplayAfter       = injector::GetBranchDestination(blk + 0x52).as_int();              // 0x578E10
            StepResume          = reinterpret_cast<uintptr_t>(blk + 0x59) + *reinterpret_cast<int8_t*>(blk + 0x58);   // 0x581444
            pTicks              = *reinterpret_cast<uint32_t*>(fnGetTimestep + 0x26);               // 0x865140
            pGameSpeed          = *reinterpret_cast<uint32_t*>(fnApplySpeed + 5);                   // 0x7A5730
            pPlayer1            = *hook::get_pattern<uint32_t>("8B 0D ? ? ? ? 0F B6 71 21", 2);       // 0x8900B4

            pattern = hook::pattern("E8 ? ? ? ? 38 5C 24 0C 75 0A");                                // 0x5814EA AdvanceWorldTime
            fnAdvanceWorldTime = injector::GetBranchDestination(pattern.get_first()).as_int();       // 0x57A0E0
            injector::MakeCALL(pattern.get_first(), AdvanceWorldTail, true);
            injector::MakeJMP(blk, StepStub, true);

            // ---- part 11: replays with the fixed step ----
            uint8_t* beginFrameCall = hook::get_pattern<uint8_t>("8B 0D ? ? ? ? E8 ? ? ? ? 8B 15 ? ? ? ? 39 5A 1C 74 2C", 6);                              // 0x581388
            fnBeginFrame = injector::GetBranchDestination(beginFrameCall).as_int();                                                                          // 0x581050
            fnAddData = reinterpret_cast<uintptr_t>(hook::get_pattern("56 8B F1 8B 46 04 85 C0 74 4A 8B 44 24 10 8B 4C 24 0C 8B 54 24 08"));                 // 0x579130
            pWorldLoop = *hook::get_pattern<uint32_t>("A1 ? ? ? ? 40 89 46 7C D9 05", 1);                                                                     // 0x7FB724
            if (bFixedStep)
            {
                // GetTimestep's playback wait (0x5EA3AC je -> jmp): the step loop paces the playback
                auto wait = hook::get_pattern<uint8_t>("8B 08 83 C4 04 85 C9 0F 84 ? ? ? ? 8B 48 18 85 C9 0F 85", 7);
                const uintptr_t target = reinterpret_cast<uintptr_t>(wait) + 6 + *reinterpret_cast<int32_t*>(wait + 2);
                injector::MakeJMP(wait, target, true);
                injector::WriteMemory<uint8_t>(wait + 5, 0x90, true);
                // the game's own determinism check (0x5FA7EB) stays on: playback matches the recording step for step
                shHandleSnapshot = safetyhook::create_inline(hook::get_pattern("56 8B 74 24 08 57 8D 46 08 8B F9 68 ? ? ? ? 50 89 B7 A0 00 00 00 E8"), HandleSnapshotHook);   // 0x57BFE0
                DiagNote("Timebase: replays recorded and played back through the fixed step (snapshot hook %s)", shHandleSnapshot ? "on" : "FAILED");

                // nitrous flames and particles once per frame (ParticlesPerFrame)
                if (auto step = hook::pattern("8B 4D 08 51 B9 ? ? ? ? E8 ? ? ? ? 8B 46 10 85 C0"); step.size() == 1)     // 0x60A178
                {
                    pWorldEffects = *step.get_first<uint32_t>(5);                                                          // 0x8357E0
                    fnParticleStep = injector::GetBranchDestination(step.get_first(9)).as_int();                              // 0x492E10
                    injector::MakeCALL(step.get_first(9), ParticleStepHook, true);                                             // 0x60A181
                }
                DiagNote("Timebase: flames and particles per frame %s", fnParticleStep ? "on" : "NOT FOUND");

                // lap flags for the HUD (LapCounterHook)
                if (auto laps = hook::pattern("83 EC 18 53 56 8B F1 8B 06 33 DB 88 5E 0D 88 5E 0E"); laps.size() == 1)  // 0x5F7C30
                    shUpdateLaps = safetyhook::create_inline(laps.get_first(), UpdateLapsHook);
                if (auto hud = hook::pattern("8B 44 24 04 83 EC 54 55 8B 68 04 56 57 8B F1 8B 0D"); shUpdateLaps && hud.size() == 1)   // 0x4AA1B0
                {
                    pCurrentRace = *hud.get_first<uintptr_t>(17);                                                        // 0x890118
                    fnGetRacingCar = injector::GetBranchDestination(hud.get_first(22)).as_int();                         // 0x5EEF60
                    shLapCounter = safetyhook::create_inline(hud.get_first(), LapCounterHook);
                }
                DiagNote("Timebase: lap flags for the HUD %s", shLapCounter ? "on" : "NOT FOUND");

                // part 15: the input modes per step, the replay menu slow motion, the moving world blended between the steps
                auto modes = hook::pattern("E8 ? ? ? ? 8B 0D ? ? ? ? 3B CB 74 05 E8");                       // 0x5812C1
                auto pose = hook::pattern("8B 4E 0C 57 E8 ? ? ? ? 5F 5E 8B E5 5D C2 04 00");                 // 0x435A3B
                auto service = hook::pattern("53 56 8B 35 ? ? ? ? B9 ? ? ? ? E8 ? ? ? ? 8B D8 3B F3 74 2F"); // 0x638070
                auto copy = hook::pattern("8D 56 50 57 52 E8 ? ? ? ? 8B 86 E4 00 00 00 83 C4 10");          // 0x436411
                if (modes.size() == 1 && *beginFrameCall == 0xE8)
                {
                    fnInputModes = injector::GetBranchDestination(modes.get_first()).as_int();             // 0x5EB390
                    injector::MakeCALL(beginFrameCall, BeginFrameHook, true);
                    slowHooked = true;
                }
                if (pose.size() == 1 && service.size() == 1 && copy.size() == 1)
                {
                    pDeadNodes = *service.get_first<uint32_t>(4);                                            // 0x8A2B50
                    fnSetLocal = injector::GetBranchDestination(pose.get_first(4)).as_int();                // 0x40EFE0
                    shServiceNodes = safetyhook::create_inline(service.get_first(), ServiceNodesHook);
                    static SafetyHookMid animCopy;
                    if (shServiceNodes)
                    {
                        injector::MakeCALL(pose.get_first(4), AnimPoseHook, true);
                        animCopy = safetyhook::create_mid(copy.get_first(10), AnimCopyHook);   // 0x43641B
                    }
                }
                DiagNote("Timebase: replay slow motion + input modes per step %s, moving world blended %s", fnInputModes ? "on" : "NOT (other code)",
                         fnSetLocal && shServiceNodes ? "on" : "NOT (other code)");

                // drift points: cleared by the HUD only after a step that did not set them again
                auto driftSet = hook::pattern("88 46 48 C6 46 40 01 89 5E 38 83 7F 14 04");                   // 0x4C8993
                auto driftClear = hook::pattern("EB 0B C6 45 20 00 C7 45 18 00 00 00 00 83 7B 14 03");      // 0x4C86A6
                if (driftSet.size() == 1 && driftClear.size() == 1)
                {
                    static auto DriftSetHook = safetyhook::create_mid(driftSet.get_first(3), [](SafetyHookContext&) { driftSetStep = stepSerial; });   // 0x4C8996
                    injector::MakeCALL(driftClear.get_first(2), DriftFlagClearStub, true);                    // 0x4C86A8
                    injector::MakeNOP(driftClear.get_first(7), 6, true);
                }
                DiagNote("Timebase: drift points kept between steps %s", driftSet.size() == 1 && driftClear.size() == 1 ? "on" : "NOT (other code)");
            }

            // replays with XtendedInput steer by the recording; recording buffer 8 MB. Optional sites: one another plugin
            // already changed is left alone (only noted), the rest of Timebase runs anyway.
            {
                auto push = hook::pattern("56 68 ? ? ? ? 68 8F 00 00 00 50 E8");                                    // 0x41E081
                auto handler = hook::pattern("8B 4C 24 08 81 E9 8F 00 00 00 8B 44");                                // 0x407750
                auto poll = hook::pattern("83 EC 08 53 8B 5C 24 10 55 56 57 8B F9 8B 87 B8 01 00 00");             // 0x57B0B0
                if (push.size() == 1 && handler.size() == 1 && poll.size() == 1)
                {
                    pSteerPush = push.get_first<uint32_t>(2);                                                         // 0x41E083
                    gameSteerHandler = reinterpret_cast<uintptr_t>(handler.get_first());
                    shLivePoll = safetyhook::create_inline(poll.get_first(), LivePollHook);
                }
                DiagNote("Timebase: XtendedInput steering in replays %s", shLivePoll ? "handled (live poll hook on)" : "NOT handled (sites changed by another plugin)");

                auto alloc = hook::pattern("56 53 68 00 00 04 00 E8 ? ? ? ? 83 C4 08 53 8B F0 6A 05 68 00 00 04 00 8B CE E8");   // 0x57AB8A
                auto freeCall = hook::pattern("9B 8C 00 00 00 85 DB 74 09 53 E8 ? ? ? ? 83 C4 04 8B 07");                     // 0x57AA6C
                const bool buffer = alloc.size() == 1 && freeCall.size() == 1;
                if (buffer)
                {
                    uint8_t* a = alloc.get_first<uint8_t>();
                    uint8_t* f = freeCall.get_first<uint8_t>(10);                                                     // 0x57AA76
                    fnReplayFree = injector::GetBranchDestination(f).as_int();
                    injector::WriteMemory<uint32_t>(a + 3, kReplayBytes, true);        // push size (bMalloc)
                    injector::WriteMemory<uint32_t>(a + 0x15, kReplayBytes, true);     // push size (the stream's init)
                    injector::MakeCALL(a + 7, ReplayAlloc, true);
                    injector::MakeCALL(f, ReplayFree, true);
                }
                DiagNote("Timebase: replay recording buffer %s", buffer ? "8 MB (game: 256 KB)" : "left as it is (sites changed by another plugin)");
            }

            // ---- NIS ----
            pattern = hook::pattern("E8 ? ? ? ? D9 44 24 14 88 9E 94 00 00 00");                    // 0x5AB4CA chase
            fnChase = injector::GetBranchDestination(pattern.get_first()).as_int();                  // 0x5A44A0
            injector::MakeCALL(pattern.get_first(), ChaseHook, true);
            pattern = hook::pattern("E8 ? ? ? ? 8B 0D ? ? ? ? 3B CB 74 0B");                        // 0x581493 camera movers
            fnCameraMovers = injector::GetBranchDestination(pattern.get_first()).as_int();           // 0x44EFE0 (or a plugin hooked earlier)
            injector::MakeCALL(pattern.get_first(), CameraMoversHook, true);
            pattern = hook::pattern("55 8B EC 83 E4 F0 81 EC A4 00 00 00 A1 ? ? ? ? 85 C0 53 56 57 8B D9 0F 85");   // 0x447280 SetCameraMatrix
            if (pattern.size() == 1) shSetCamera = safetyhook::create_inline(pattern.get_first(), SetCameraHook);
            else DiagNote("Timebase: camera speed for the motion blur NOT FOUND");

            // ---- vanilla rain at high fps: the gate threshold (0x7A8734) and the simulation call (0x61F3D8) ----
            if (bHighFPSRain)
            {
                auto gate = hook::get_pattern<uint8_t>("D9 44 24 04 D9 E1 D8 1D ? ? ? ? DF E0 F6 C4 41 ? ? ? ? ? ? 8B 8E EC 01 00 00 51 8B CE E8");     // 0x61F1E1 (the jnp at +0x11 left open: NFSU2 ExtraOptions NOPs it)
                *WritableFloat(*reinterpret_cast<uint32_t*>(gate + 8)) = 0.0f;
                pattern = hook::pattern("8B CE C7 86 D4 50 00 00 00 00 80 3F E8");                                // 0x61F3CC, call at +0xC
                fnRainSim = injector::GetBranchDestination(pattern.get(0).get<void>(0xC)).as_int();               // 0x61E700
                injector::MakeCALL(pattern.get(0).get<void>(0xC), RainSimHook, true);
            }

            // ---- light trails (part 9) ----
            {
                auto pass = hook::get_pattern<uint8_t>("53 56 E8 ? ? ? ? 53 56 E8 ? ? ? ? 53 56 E8 ? ? ? ? 56 E8 ? ? ? ? 53 56 E8 ? ? ? ? 53 53 56 E8 ? ? ? ? 8B 0D");   // 0x5CBC66
                static auto TrailPassBegin = safetyhook::create_mid(pass, [](SafetyHookContext&) { TB::inTrailPass = true; });
                static auto TrailPassEnd = safetyhook::create_mid(pass + 0x2A, [](SafetyHookContext&) { TB::inTrailPass = false; });   // 0x5CBC90
                auto colour = hook::get_pattern<uint8_t>("D9 E0 89 B4 24 E0 01 00 00 D9 94 24 10 02 00 00 89 B4 24 E4 01 00 00");     // 0x491647
                static auto FlareColour = safetyhook::create_mid(colour + 2, [](SafetyHookContext& regs)                              // 0x491649: esi = ARGB
                {
                    if (TB::inTrailPass) regs.esi = TB::TrailScale(regs.esi);
                });
                // overbright's bloom into the trail buffer: its BLENDFACTOR x the trail factors (1 without LightTrailFix)
                auto bloom = hook::get_pattern<uint8_t>("DB 05 ? ? ? ? 39 35 ? ? ? ? 74 08 DD D8 D9 05 ? ? ? ? E8 ? ? ? ? 8B 0D ? ? ? ? 8B 11 8B F0 C1 E6 08 0B F0 C1 E6 08 0B F0 C1 E6 08 0B F0 56 68 C1 00 00 00");   // 0x5CCB49
                static auto BloomFactor = safetyhook::create_mid(bloom + 0x34, [](SafetyHookContext& regs) { regs.esi = TB::TrailScale(regs.esi); });   // 0x5CCB7D: esi = BLENDFACTOR
                if (bLightTrailFix)
                    shRenderNeon = safetyhook::create_inline(injector::GetBranchDestination(hook::get_pattern<uint8_t>("8B 86 14 2C 00 00 51 8D 96 18 2C 00 00 52 50 57 53 55 8B CE E8", 20)).as_int(), RenderNeonHook);   // 0x615AC7 -> 0x60D7F0
                if (nLightTrailBlend == 1)
                {
                    auto comp = hook::get_pattern<uint8_t>("6A FF 6A 02 6A 02 6A 01 8D 44 24 10 50 68 ? ? ? ? 6A 01 51 E8");             // 0x5CBD91
                    injector::WriteMemory<uint8_t>(comp + 5, 0x0A, true);   // SrcBlend ONE -> INVDESTCOLOR ("screen"); DestBlend stays ONE
                }
            }

            bActive = true;
            // INI edits while the game runs: FPSLimit, FramePacing and SMAA are read again when the file changes (looked at once a second)
            {
                static std::filesystem::path iniPath = CIniReader(WSF_INI).GetIniPath();
                static std::filesystem::file_time_type iniTime = {};
                std::error_code ec;
                iniTime = std::filesystem::last_write_time(iniPath, ec);
                WFP::onGameProcessEvent() += []()
                {
                    static DWORD last = 0;
                    const DWORD now = GetTickCount();
                    if (now - last < 1000) return;
                    last = now;
                    std::error_code ec;
                    const auto t = std::filesystem::last_write_time(iniPath, ec);
                    if (ec || t == iniTime) return;
                    iniTime = t;
                    CIniReader ini(WSF_INI);
                    const int limit = ini.ReadInteger("DISPLAY", "FPSLimit", nFPSLimit);
                    const bool smooth = ini.ReadInteger("DISPLAY", "FramePacing", bSmoothPacing ? 1 : 0) != 0;
                    const bool smaa = ini.ReadInteger("GRAPHICS", "SMAA", SMAAEnabled() ? 1 : 0) != 0;
                    if (limit == nFPSLimit && smooth == bSmoothPacing && smaa == SMAAEnabled()) return;
                    TimebaseSetFPSLimit(limit);
                    bSmoothPacing = smooth;
                    if (smaa != SMAAEnabled()) SMAASetEnabled(smaa);
                    DiagNote("Timebase: INI changed - FPSLimit %d, FramePacing %d, SMAA %d", limit, smooth ? 1 : 0, SMAAEnabled() ? 1 : 0);
                };
            }
            DiagNote("Timebase: on - FPSLimit %d, FramePacing %d (%s), FixedStep %d, SmoothCutsceneCamera %d, HighFPSRainFix %d, LightTrailFix %d, LightTrailBlend %d (%s)",
                     nFPSLimit, bSmoothPacing ? 1 : 0, bSmoothPacing ? "smooth, just in time" : "low latency", bFixedStep ? 1 : 0, bSmoothNisCamera ? 1 : 0,
                     bHighFPSRain ? 1 : 0, bLightTrailFix ? 1 : 0, nLightTrailBlend, nLightTrailBlend == 1 ? "screen" : "additive");

            // ---- part 10: more per-frame laws ----
            if (bHighFPSFixes)
            {
                // FEng clock
                auto feng = hook::get_pattern<uint8_t>("D9 05 ? ? ? ? 50 D8 0D ? ? ? ? E8 ? ? ? ? 8B 4F 08 50 E8");               // 0x5662E9
                pRealTimeElapsed = *reinterpret_cast<float**>(feng + 2);                                                           // 0x865198
                fnFEngUpdate = injector::GetBranchDestination(feng + 0x16).as_int();                                              // 0x558C00
                injector::MakeCALL(feng + 0x16, FEngUpdateHook, true);                                                           // 0x5662FF
                // RealTimeFrames: no "at least 1 per frame"
                injector::WriteMemory<uint8_t>(hook::get_pattern<uint8_t>("DD D8 75 05 B8 01 00 00 00 D9 05", 2), 0xEB, true);   // 0x57A084 jne -> jmp
                // dyno camera: fild [RealTimeFramesElapsed] -> fld [dynoFrames]
                auto dyno = hook::get_pattern<uint8_t>("8B 4E 34 89 4E 2C DB 05 ? ? ? ? D8 0D ? ? ? ? D9 C0", 6);                 // 0x44F379
                injector::WriteMemory<uint8_t>(dyno, 0xD9, true);
                injector::WriteMemory<uint32_t>(dyno + 2, reinterpret_cast<uint32_t>(&dynoFrames), true);
                // garage wheel spin: fld [0.5] -> fld [wheelStep]
                auto wheel = hook::get_pattern<uint8_t>("85 C0 75 31 D9 05 ? ? ? ? D8 05 ? ? ? ? D9 15", 4);                     // 0x6311B3
                injector::WriteMemory<uint32_t>(wheel + 2, reinterpret_cast<uint32_t>(&wheelStep), true);
                // car effects from the per-step terrain effects: 60 calls per second per emitter (TriggerEffectHook)
                terrainFxLo = reinterpret_cast<uintptr_t>(hook::get_pattern("55 8B EC 83 E4 F0 83 EC 74 D9 05 ? ? ? ? 53 56 8B F1 D8 9E AC 09 00 00"));   // 0x5F5730
                terrainFxHi = terrainFxLo + (0x5F618E - 0x5F5730);
                bottomOutRet = terrainFxLo + (0x5F5DAB - 0x5F5730);
                shTriggerEffect = safetyhook::create_inline(hook::get_pattern("51 8B 81 54 05 00 00 85 C0 89 44 24 00 0F 84"), TriggerEffectHook);   // 0x61FB00
                // orbit camera: zoom factor^(60 dt), angle rate x 60 dt
                auto orbitK = []() { return TB::pRealTimeElapsed ? std::clamp(*TB::pRealTimeElapsed * 60.0f, 0.0f, 6.0f) : 1.0f; };
                static auto OrbitZoom = safetyhook::create_mid(hook::get_pattern<uint8_t>("81 7E 58 00 00 80 3F 74 09 D9 46 58 D8 4E 48 D9 5E 48 D9 46 48", 0x12),   // 0x44B671
                    [](SafetyHookContext& regs)
                    {
                        const float f = *reinterpret_cast<float*>(regs.esi + 0x58);
                        if (f == 1.0f || f <= 0.0f || !TB::pRealTimeElapsed) return;
                        const float k = std::clamp(*TB::pRealTimeElapsed * 60.0f, 0.0f, 6.0f);
                        *reinterpret_cast<float*>(regs.esi + 0x48) *= powf(f, k - 1.0f);   // vanilla applied f once: f^k in all
                    });
                static auto OrbitYaw = safetyhook::create_mid(hook::get_pattern<uint8_t>("66 8B 4E 3C 66 01 4E 32 8B 46 68", 4),   // 0x44B71D add [esi+0x32], cx
                    [](SafetyHookContext& regs)
                    {
                        if (!TB::pRealTimeElapsed) return;
                        float v = static_cast<int16_t>(regs.ecx & 0xFFFF) * std::clamp(*TB::pRealTimeElapsed * 60.0f, 0.0f, 6.0f) + TB::orbitCarry[0];
                        const int16_t i = static_cast<int16_t>(lrintf(v)); TB::orbitCarry[0] = v - i;
                        regs.ecx = (regs.ecx & 0xFFFF0000u) | static_cast<uint16_t>(i);
                    });
                static auto OrbitPitch = safetyhook::create_mid(hook::get_pattern<uint8_t>("66 8B 46 38 66 01 46 30 8B 0D", 4),   // 0x44B75D add [esi+0x30], ax
                    [](SafetyHookContext& regs)
                    {
                        if (!TB::pRealTimeElapsed) return;
                        float v = static_cast<int16_t>(regs.eax & 0xFFFF) * std::clamp(*TB::pRealTimeElapsed * 60.0f, 0.0f, 6.0f) + TB::orbitCarry[1];
                        const int16_t i = static_cast<int16_t>(lrintf(v)); TB::orbitCarry[1] = v - i;
                        regs.eax = (regs.eax & 0xFFFF0000u) | static_cast<uint16_t>(i);
                    });
                (void)orbitK;
                // 200 Hz package: fake rpm slew per second instead of per call, camera shake trigger x min(1, 60 dt)
                auto speedInc = hook::get_pattern<uint8_t>("D9 81 40 05 00 00 D9 05 ? ? ? ? D8 C1 D9 5C 24 08", 8);                // 0x5F50F1
                auto rpmInc = hook::get_pattern<uint8_t>("D9 05 ? ? ? ? D8 C1 D9 5C 24 0C D9 44 24 08 D8 5C 24 0C", 2);            // 0x5F5243
                float* s = *reinterpret_cast<float**>(speedInc); float* r = *reinterpret_cast<float**>(rpmInc);
                if (*s == 1.0f && *r == 50.0f) { injector::UnprotectMemory(s, 4); injector::UnprotectMemory(r, 4); pMaxSpeedInc = s; pMaxRPMInc = r; }
                auto shake = hook::get_pattern<uint8_t>("8B 50 10 8D 8F 80 00 00 00 51 52 E8", 11);                               // 0x60A144
                fnCameraShake = injector::GetBranchDestination(shake).as_int();                                                   // 0x572E50
                injector::MakeCALL(shake, CameraShakeHook, true);
                DiagNote("Timebase: HighFPSFixes on (FEng clock, real-time frame counter, dyno camera, garage wheels, car effect strength, orbit camera)");
            }

            // ---- audio clock: the call of EAXSound::Update (0x5814A8) ----
            if (bHighFPSAudio)
            {
                pattern = hook::pattern("8B 0D ? ? ? ? 3B CB 74 0B A1 ? ? ? ? 50 E8");               // 0x581498, call at +0x10
                fnEAXSoundUpdate = injector::GetBranchDestination(pattern.get(0).get<void>(0x10)).as_int();   // 0x483B40
                injector::MakeCALL(pattern.get(0).get<void>(0x10), EAXSoundUpdateHook, true);
                DiagNote("Timebase: HighFPSAudioFix on (EAXSound::Update call, previous target 0x%08X%s)", static_cast<unsigned>(fnEAXSoundUpdate),
                         fnEAXSoundUpdate == 0x483B40 ? "" : " - another plugin had this call, it is still called");
            }
        };
    }
} Timebase;

bool TimebaseActive() { return TB::bActive; }
int  TimebaseFPSLimit() { return TB::nFPSLimit; }
void TimebaseSetFPSLimit(int fps) { if (fps != TB::nFPSLimit && fps == -3) { TB::VrrReset(); TB::vrrFixedRate = false; } TB::nFPSLimit = fps; }
bool TimebaseSmoothPacing() { return TB::bSmoothPacing; }
void TimebaseSetSmoothPacing(bool smooth) { TB::bSmoothPacing = smooth; }
float TimebaseRefreshRate()
{
    return TB::CurrentRefreshRate();
}
