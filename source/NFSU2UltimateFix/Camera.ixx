module;

#include <stdafx.h>
#include <cmath>

export module Camera;

import ComVars;
import Diagnostics;

export bool DynFovAvailable();               // the projection call is hooked (the menu shows the rows only then)
export bool DynFovEnabled();
export void DynFovSetEnabled(bool on);
export bool CamShakeEnabled();
export void CamShakeSetEnabled(bool on);
// The values of the FOV and Camera Shake pages, by name as in [DYNAMICCAMERA]. Cameras 0..4: Far, Near, Bumper, Hood, Drift.
export constexpr int kCamCount = 5;
export const char* CamName(int cam);
export float CamGameFov(int cam);            // the game's own base FOV in degrees
export float CamGet(const char* key, int cam);
export void  CamSet(const char* key, int cam, float v);

// Offset from the game's original camera (zero = original camera)
static float YawOffset = 0.0f;
static float PitchOffset = 0.0f;

bool InvertLook = false;
bool OnlyAllowHorizontalStickMovement = false;
float StickLookSensitivity = 1.0f;
float MouseLookSensitivity = 1.0f;

// Auto-return state
float IdleTimer = 0.0f;
float IdleTimeoutSeconds = 3.0f;
float ReturnSpeed = 2.0f;

// Car movement tracking
bVector3 PrevCarPos = { 0.0f, 0.0f, 0.0f };
bool  PrevCarPosValid = false;
float CarSpeed2D = 0.0f;
float CarMoveThreshold = 0.5f;

constexpr float DEG2RAD = 0.0174533f;
constexpr float RAD2DEG = 57.2957795f;

float LerpAngleDeg(float from, float to, float t)
{
    float diff = to - from;
    while (diff > 180.0f) diff -= 360.0f;
    while (diff < -180.0f) diff += 360.0f;
    return from + diff * t;
}

using SteadyClock = std::chrono::steady_clock;
using TimePoint = SteadyClock::time_point;
static constexpr auto HideCursorDuration = std::chrono::milliseconds(100);
TimePoint LastCameraInputTime = {};
uint8_t bLookBehind = 0;
uint32_t nCameraMode = 0;
// Fixed hood camera (FixedHoodCam = 1, based on tnecul's NFSU2FixedHoodCam, CC0)
//  - EA's hood camera follows the car with lag in position and rotation, so the hood wobbles in the picture.
//    FixedHoodCam = 0 keeps it that way.
//  - On the camera mover's look-at call (0x453B44, hooked below) the hood mount is taken once from EA's own
//    camera position, in car space (car +0x50 position, +0x90 forward / right / up rows).
//  - From then on the camera is rebuilt from the car alone, so it sits rigid on the body.
//  - The mount keeps no side offset or side angle, so switching to the hood view in a turn does not lock it into the turn.
//  - While looking behind (mover +0x51) EA's own view is used.
//  - HoodHorizonLock = 1 keeps the horizon level (world up) instead of rolling with the car.
//  - HoodCenterEngine centres the player's engine pan in the hood view (pan update 0x45DE60 -> [0x82BB80],
//    player object +0xD0 == 0). Without it the engine sound sits behind the camera. Works with either hood camera.
namespace HOOD
{
    bool bAvailable = false, bHorizonLock = false, bCenterEngine = true;
    const uint8_t* mountMover = nullptr;
    const uint8_t* curMover = nullptr;        // the mover running its update (0x453594, esi); the look-at call belongs to it
    float off[3] = {}, dir[3] = { 1.0f, 0.0f, 0.0f }, dist = 10.0f;

    const uint8_t* PlayerMover()
    {
        const uint8_t* player = *reinterpret_cast<uint8_t* const*>(0x8900AC);
        return player ? *reinterpret_cast<uint8_t* const*>(player + 0x238) : nullptr;
    }
    bool InHood() { const uint8_t* m = PlayerMover(); return m && *reinterpret_cast<const int*>(m + 0x4C) == 4; }

    float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
    void Norm(float* v) { const float l = sqrtf(Dot(v, v)); if (l > 1e-6f) { v[0] /= l; v[1] /= l; v[2] /= l; } }

    void Adjust(float* from, float* to, float* up)
    {
        if (!bAvailable) return;
        // Only the player's own hood view. A mirror or another mover passing the same call keeps EA's camera.
        const uint8_t* mover = curMover;
        if (!mover || mover != PlayerMover() || *reinterpret_cast<const int*>(mover + 0x4C) != 4) { if (mover == PlayerMover()) mountMover = nullptr; return; }
        // Look behind: EA turns the hood view around (eye and target mirrored). That view stays EA's.
        if (*(mover + 0x51)) return;
        const uint8_t* car = *reinterpret_cast<uint8_t* const*>(mover + 0x2C);
        if (!car) return;
        const float* pos = reinterpret_cast<const float*>(car + 0x50);
        float f[3], r[3], u[3];
        memcpy(f, car + 0x90, 12); memcpy(r, car + 0xA0, 12); memcpy(u, car + 0xB0, 12);
        Norm(f); Norm(r); Norm(u);
        if (mountMover != mover)                       // take the mount in car space, once per hood view
        {
            // EA's eye and target include a sway from the car's motion (SetDesired 0x44DE90). In a turn it pushes
            // both sideways, so the side part is dropped: the hood view sits on the car's centre line, looking ahead.
            const float o[3] = { from[0] - pos[0], from[1] - pos[1], from[2] - pos[2] };
            off[0] = Dot(o, f); off[1] = 0.0f; off[2] = Dot(o, u);
            float d[3] = { to[0] - from[0], to[1] - from[1], to[2] - from[2] };
            dist = sqrtf(Dot(d, d));
            if (dist < 1e-3f) dist = 10.0f;
            dir[0] = Dot(d, f); dir[1] = 0.0f; dir[2] = Dot(d, u);
            Norm(dir);
            if (!dir[0] && !dir[1] && !dir[2]) dir[0] = 1.0f;
            mountMover = mover;
        }
        float w[3];
        for (int i = 0; i < 3; ++i)
        {
            from[i] = pos[i] + f[i] * off[0] + r[i] * off[1] + u[i] * off[2];
            w[i] = f[i] * dir[0] + r[i] * dir[1] + u[i] * dir[2];
        }
        Norm(w);
        for (int i = 0; i < 3; ++i) to[i] = from[i] + w[i] * dist;
        if (bHorizonLock) { up[0] = 0.0f; up[1] = 0.0f; up[2] = 1.0f; }
        else { up[0] = u[0]; up[1] = u[1]; up[2] = u[2]; }
    }

    SafetyHookInline shPan;
    uint32_t __fastcall PanHook(uint8_t* self, void*)
    {
        const uint32_t r = shPan.unsafe_thiscall<uint32_t>(self);
        if (bCenterEngine && *reinterpret_cast<const int*>(self + 0xD0) == 0 && InHood())
            *reinterpret_cast<int16_t*>(0x82BB80) = 0;
        return r;
    }
}

injector::hook_back<void(__cdecl*)(bMatrix4*, bVector3*, bVector3*, bVector3*)> hb_eCreateLookAtMatrix;
bool bMouseLook = false;                  // [MOUSELOOK] MouseLook. The look-at call is hooked for the hood camera either way.
void __cdecl eCreateLookAtMatrix(bMatrix4* out, bVector3* from, bVector3* to, bVector3* up)
{
    HOOD::Adjust(reinterpret_cast<float*>(from), reinterpret_cast<float*>(to), reinterpret_cast<float*>(up));
    if (!bMouseLook) return hb_eCreateLookAtMatrix.fun(out, from, to, up);

    if (!GameFlowManager::IsPaused())
    {
        bHideCursorForMouseLook = true;
        LastCameraInputTime = SteadyClock::now();
    }

    if (bLookBehind || (nCameraMode != 0 && nCameraMode != 1 && nCameraMode != 5))
    {
        YawOffset = 0.0f;
        PitchOffset = 0.0f;
        IdleTimer = 0.0f;
        PrevCarPosValid = false;
        return hb_eCreateLookAtMatrix.fun(out, from, to, up);
    }

    float dt = actualDeltaTime;

    // Derive car speed from target position delta
    if (PrevCarPosValid && dt > 0.0f)
    {
        float cdx = to->x - PrevCarPos.x;
        float cdy = to->y - PrevCarPos.y;
        CarSpeed2D = sqrtf(cdx * cdx + cdy * cdy) / dt;
    }
    PrevCarPos = *to;
    PrevCarPosValid = true;

    // Consume mouse delta from DirectInput (read and zero to avoid reuse)
    float mouseDeltaX = (float)g_Mouse.DeltaX;
    float mouseDeltaY = (float)g_Mouse.DeltaY;
    g_Mouse.DeltaX = 0;
    g_Mouse.DeltaY = 0;

    // Combine stick + mouse input. The stick is a rate, scaled by 60 x dt so it turns at the same speed at any frame rate.
    // The mouse delta is already a distance.
    float StickX = -g_RightStick.X;
    float StickY = (OnlyAllowHorizontalStickMovement ? 0.0f : g_RightStick.Y);
    const float stickScale = std::clamp(dt * 60.0f, 0.0f, 6.0f);

    bool hasInput = (fabsf(StickX + (-mouseDeltaX * MouseLookSensitivity)) > 0.01f || fabsf(StickY + (mouseDeltaY * MouseLookSensitivity)) > 0.01f);

    float deltaX = StickX * stickScale + (-mouseDeltaX * MouseLookSensitivity);
    float deltaY = StickY * stickScale + (mouseDeltaY * MouseLookSensitivity);
    bool carIsMoving = (CarSpeed2D > CarMoveThreshold);

    // Update offsets based on input state
    if (!GameFlowManager::IsPaused() && hasInput)
    {
        YawOffset += deltaX * StickLookSensitivity;
        PitchOffset += deltaY * StickLookSensitivity * (InvertLook ? -1.0f : 1.0f);
        IdleTimer = 0.0f;
    }
    else
    {
        IdleTimer += dt;

        if (IdleTimer >= IdleTimeoutSeconds && carIsMoving)
        {
            // Blend offsets back toward zero
            float blendFactor = 1.0f - expf(-ReturnSpeed * dt);
            YawOffset = LerpAngleDeg(YawOffset, 0.0f, blendFactor);
            PitchOffset = PitchOffset + (0.0f - PitchOffset) * blendFactor;

            // Snap to zero when close enough
            if (fabsf(YawOffset) < 0.3f && fabsf(PitchOffset) < 0.3f)
            {
                YawOffset = 0.0f;
                PitchOffset = 0.0f;
            }
        }
    }

    // If offsets are zero, pass through to the original camera untouched
    if (YawOffset == 0.0f && PitchOffset == 0.0f)
    {
        return hb_eCreateLookAtMatrix.fun(out, from, to, up);
    }

    // Clamp pitch offset so total pitch stays reasonable
    if (PitchOffset > 60.0f) PitchOffset = 60.0f;
    if (PitchOffset < -20.0f) PitchOffset = -20.0f;

    // Decompose the game's original camera into spherical coords
    float dx = from->x - to->x;
    float dy = from->y - to->y;
    float dz = from->z - to->z;
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    float dist2D = sqrtf(dx * dx + dy * dy);

    float origYawRad = atan2f(dy, dx);
    float origPitchRad = atan2f(dz, dist2D);

    // Apply offsets
    float finalYawRad = origYawRad + YawOffset * DEG2RAD;
    float finalPitchRad = origPitchRad + PitchOffset * DEG2RAD;

    // Clamp total pitch to avoid gimbal lock
    if (finalPitchRad > 1.39626f) finalPitchRad = 1.39626f;   // ~80 deg
    if (finalPitchRad < -1.39626f) finalPitchRad = -1.39626f;

    // Reconstruct camera position at original distance
    from->x = to->x + dist * cosf(finalPitchRad) * cosf(finalYawRad);
    from->y = to->y + dist * cosf(finalPitchRad) * sinf(finalYawRad);
    from->z = to->z + dist * sinf(finalPitchRad);

    return hb_eCreateLookAtMatrix.fun(out, from, to, up);
}

// Dynamic camera ([DYNAMICCAMERA], Display > Advanced)
// Each driving camera has its own settings. Mode = CubicCameraMover +0x48:
// 0 far, 1 near, 2 bumper, 3 in-car, 4 hood, 5 the high chase camera of drift races.
//  1. Base FOV
//     - The movers read it from the POV table 0x7EB5B4 (u16[6] BAM; 71.5 / 90 degrees) and glide to a new value themselves.
//     - Set per camera in degrees; 0 = the game's value.
//  2. Dynamic FOV
//     - Every view's projection is built by 0x5C7EC0(view, 0, 0, 0) from View+0x40 -> Camera, +0xC4 = u16 BAM FOV.
//     - Around the call at 0x5D2972 the main view (1) and the road reflection (4, same camera) get
//       FOV x (1 + widening x speed / full speed), smoothed.
//     - The value is restored after the call, so the movers never see it.
//  3. Camera shake
//     - The camera matrix (Camera+0) gets a small pitch / yaw / roll and offset from smoothed noise and a sway,
//       both growing with speed. Also applied only for the projection and restored after it.
//  4. Active only while driving (GameFlow 6, not Camera::StopUpdating 0x828640) and only if the drive camera mover
//     (mode read at 0x453594) ran in the last two frames. Replay TV cameras, cutscenes and mirrors stay unchanged.
//     Speed = |Camera+0x1E0| (m/s).
namespace FOV
{
    constexpr uintptr_t kPovTable = 0x7EB5B4, kProjCall = 0x5D2972, kProj = 0x5C7EC0, kProjResume = 0x5D2977;
    struct Cam { const char* name; int mode; float baseDeg; bool dyn; float widen; bool shake; float shakeAmt; };
    Cam cams[] = {   // defaults per camera
        { "Far", 0, 0.0f, true, 50.0f, true, 150.0f }, { "Near", 1, 0.0f, true, 50.0f, true, 150.0f },
        { "Bumper", 2, 0.0f, true, 25.0f, false, 160.0f }, { "Hood", 4, 0.0f, false, 10.0f, true, 160.0f },
        { "Drift", 5, 0.0f, true, 20.0f, true, 160.0f },
    };
    bool hooked = false, dynOn = true, shakeOn = true, dipOn = true;
    float fullSpeed = 220.0f, smoothMs = 300.0f, shakeFullSpeed = 220.0f, shakeFreq = 10.0f, shakeIdle = 0.0f;
    // Shift dip: an upshift narrows the FOV by dipPct, down in dipInMs and back up in dipMs.
    // Both halves are half-cosine eased, so there is no kink at the start, the bottom or the end.
    // A new upshift starts from the current value. Applies only with the drive camera's dynamic FOV.
    // Gear = player car's Car+0x434 (0 = reverse, 1 = neutral, 2.. = 1st..; player [0x8900B4]+4).
    float dipPct = 3.0f, dipInMs = 300.0f, dipMs = 900.0f, dip = 0.0f, dipFrom = 0.0f, dipT = -1.0f;   // dipT < 0: no dip running
    int lastGear = -1;
    uintptr_t lastCar = 0;
    uint16_t povOrig[6] = {};
    unsigned frame = 0, moverFrame = 0;               // the drive camera mover's last run, in projection frames
    LARGE_INTEGER qpf = {}, last = {};
    float factor = 1.0f;
    uint16_t saved = 0; uint8_t* savedAt = nullptr;
    float shakeTime = 0.0f, shakeAmp = 0.0f, pitch = 0.0f, yaw = 0.0f, roll = 0.0f, dx = 0.0f, dy = 0.0f;
    float jitPrev[5] = {}, jitNext[5] = {}, jitPhase = 0.0f, lastPos[3] = {};
    unsigned rng = 0x2545F491u; bool jitInit = false;
    float savedM[16]; uint8_t* savedMAt = nullptr;
    uintptr_t fnProj = kProj, resume = kProjResume;

    float Rnd() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) * (2.0f / 16777216.0f) - 1.0f; }
    const Cam* Current() { if (moverFrame + 2 < frame) return nullptr; for (const Cam& c : cams) if (c.mode == int(nCameraMode)) return &c; return nullptr; }

    void ApplyBase()
    {
        uint16_t* table = reinterpret_cast<uint16_t*>(kPovTable);
        for (const Cam& c : cams)
        {
            const uint16_t want = c.baseDeg >= 10.0f ? static_cast<uint16_t>(std::min(c.baseDeg, 150.0f) / 360.0f * 65536.0f) : povOrig[c.mode];
            if (table[c.mode] != want) table[c.mode] = want;
        }
    }

    void __cdecl Before(uint8_t* view)
    {
        savedAt = nullptr; savedMAt = nullptr;
        if ((!dynOn && !shakeOn) || !view) return;
        const int idx = *reinterpret_cast<const int*>(view + 4);
        if (idx != 1 && idx != 4) return;
        if (*reinterpret_cast<const int*>(0x828640) != 0 || *Game::pGameFlowState != 6)
        {
            factor = 1.0f; shakeAmp = 0.0f; dip = 0.0f; dipT = -1.0f; lastCar = 0; last.QuadPart = 0;   // the next race starts from the game's camera
            return;
        }
        uint8_t* cam = *reinterpret_cast<uint8_t**>(view + 0x40);
        if (!cam) return;
        if (idx == 1)
        {
            ++frame;
            const Cam* c = Current();
            const float* v = reinterpret_cast<const float*>(cam + 0x1E0);
            float kmh = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) * 3.6f;
            if (!(kmh < 1000.0f)) kmh = 0.0f;                                // NaN / teleport
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            // paused: everything holds (dip, shake, widening), so the picture stands still behind the pause menu
            const float dt = last.QuadPart && !GameFlowManager::IsPaused() ? std::min(float(now.QuadPart - last.QuadPart) / float(qpf.QuadPart), 0.1f) : 0.0f;
            last = now;
            // dynamic FOV
            const float target = 1.0f + (dynOn && c && c->dyn ? c->widen / 100.0f * std::min(kmh / fullSpeed, 1.0f) : 0.0f);
            const float tau = smoothMs / 1000.0f;
            factor += (target - factor) * (tau > 0.0f ? 1.0f - expf(-dt / tau) : 1.0f);
            // Shift dip: an upshift (higher forward gear in the same car) while the widening runs.
            const uintptr_t player = Game::pPlayers[0];
            const uintptr_t car = player ? *reinterpret_cast<const uintptr_t*>(player + 4) : 0;
            const int gear = car ? *reinterpret_cast<const int*>(car + 0x434) : -1;
            if (car != lastCar) lastGear = gear;
            if (dipOn && dynOn && c && c->dyn && gear > lastGear && lastGear >= 2 && kmh > 10.0f) { dipFrom = dip; dipT = 0.0f; }
            lastGear = gear; lastCar = car;
            if (dipT >= 0.0f)
            {
                dipT += dt;
                const float in = dipInMs / 1000.0f, out = dipMs / 1000.0f, depth = dipPct / 100.0f;
                if (dipT < in) dip = dipFrom + (depth - dipFrom) * (0.5f - 0.5f * cosf(3.14159265f * dipT / in));          // easing down
                else if (dipT < in + out) dip = depth * (0.5f + 0.5f * cosf(3.14159265f * (dipT - in) / out));               // easing back
                else { dip = 0.0f; dipT = -1.0f; }
            }
            // Shake: smoothed noise (pitch, yaw, roll, x, y) plus a sway, stronger with speed. Off while the camera stands still.
            const float* pos = reinterpret_cast<const float*>(cam + 0x40);
            const bool frozen = kmh > 2.0f && pos[0] == lastPos[0] && pos[1] == lastPos[1] && pos[2] == lastPos[2];
            lastPos[0] = pos[0]; lastPos[1] = pos[1]; lastPos[2] = pos[2];
            if (dt == 0.0f && shakeAmp > 0.0f && shakeOn) {}               // paused: keep the last offset instead of snapping back
            else if (!shakeOn || !c || !c->shake || frozen) shakeAmp = 0.0f;
            else
            {
                // Wrapped at 20 pi s: every sway frequency below (6.9, 4.3, 5.1, 8.3, 3.7, 6.1 rad/s) turns a whole number
                // of times in it, so the sway stays continuous and the float keeps its precision in long sessions.
                constexpr float kShakePeriod = 62.8318531f;
                shakeTime = fmodf(shakeTime + dt, kShakePeriod);
                const float v0 = shakeFullSpeed * 0.3f;
                float ts = kmh <= v0 ? 0.0f : std::min((kmh - v0) / (shakeFullSpeed - v0), 1.0f);
                ts = ts * ts * (3.0f - 2.0f * ts);
                const float idle = shakeIdle / 100.0f;
                const float amp = c->shakeAmt / 100.0f * (idle + (1.0f - idle) * ts);
                shakeAmp = amp;
                if (!jitInit) { for (int i = 0; i < 5; ++i) { jitPrev[i] = Rnd(); jitNext[i] = Rnd(); } jitInit = true; }
                jitPhase += dt * shakeFreq;
                while (jitPhase >= 1.0f) { jitPhase -= 1.0f; for (int i = 0; i < 5; ++i) { jitPrev[i] = jitNext[i]; jitNext[i] = Rnd(); } }
                const float u = 0.5f - 0.5f * cosf(jitPhase * 3.14159265f);
                float j[5]; for (int i = 0; i < 5; ++i) j[i] = jitPrev[i] + (jitNext[i] - jitPrev[i]) * u;
                const float t = shakeTime;
                const float swayP = 0.6f * sinf(t * 6.9f) + 0.4f * sinf(t * 4.3f + 1.3f);
                const float swayR = 0.6f * sinf(t * 5.1f + 0.7f) + 0.4f * sinf(t * 8.3f + 2.1f);
                const float swayY = 0.5f * sinf(t * 3.7f + 2.6f) + 0.5f * sinf(t * 6.1f + 0.4f);
                const float deg = 0.0174533f;
                pitch = (j[0] * 0.18f + swayP * 0.35f) * deg * amp;
                yaw   = (j[1] * 0.12f + swayY * 0.20f) * deg * amp;
                roll  = (j[2] * 0.25f + swayR * 0.60f) * deg * amp;
                dx    = (j[3] * 0.012f) * amp;
                dy    = (j[4] * 0.020f + swayP * 0.015f) * amp;
            }
        }
        const float f = factor * (1.0f - dip);
        if (f > 1.0001f || f < 0.9999f)
        {
            uint16_t* fov = reinterpret_cast<uint16_t*>(cam + 0xC4);
            saved = *fov; savedAt = cam;
            *fov = static_cast<uint16_t>(std::min(saved * f, float(0x7000)));
        }
        if (shakeAmp > 0.0f)
        {
            float* m = reinterpret_cast<float*>(cam);
            memcpy(savedM, m, sizeof(savedM)); savedMAt = cam;
            const float cp = cosf(pitch), sp = sinf(pitch), cy = cosf(yaw), sy = sinf(yaw), cr = cosf(roll), sr = sinf(roll);
            const float rx[9] = { 1, 0, 0,  0, cp, sp,  0, -sp, cp };
            const float ry[9] = { cy, 0, -sy,  0, 1, 0,  sy, 0, cy };
            const float rz[9] = { cr, sr, 0,  -sr, cr, 0,  0, 0, 1 };
            float t1[9], d[9];
            for (int i = 0; i < 3; ++i) for (int k2 = 0; k2 < 3; ++k2) { t1[i * 3 + k2] = 0; for (int k = 0; k < 3; ++k) t1[i * 3 + k2] += rx[i * 3 + k] * ry[k * 3 + k2]; }
            for (int i = 0; i < 3; ++i) for (int k2 = 0; k2 < 3; ++k2) { d[i * 3 + k2] = 0; for (int k = 0; k < 3; ++k) d[i * 3 + k2] += t1[i * 3 + k] * rz[k * 3 + k2]; }
            for (int r = 0; r < 4; ++r)
            {
                const float a0 = m[r * 4 + 0], a1 = m[r * 4 + 1], a2 = m[r * 4 + 2];
                m[r * 4 + 0] = a0 * d[0] + a1 * d[3] + a2 * d[6];
                m[r * 4 + 1] = a0 * d[1] + a1 * d[4] + a2 * d[7];
                m[r * 4 + 2] = a0 * d[2] + a1 * d[5] + a2 * d[8];
            }
            m[12] += dx; m[13] += dy;
        }
    }
    void __cdecl After()
    {
        if (savedAt) { *reinterpret_cast<uint16_t*>(savedAt + 0xC4) = saved; savedAt = nullptr; }
        if (savedMAt) { memcpy(savedMAt, savedM, sizeof(savedM)); savedMAt = nullptr; }
    }
    // Replaces the call at 0x5D2972 (via jmp). [esp] = the view (first of four arguments), ecx = this.
    __declspec(naked) void ProjHook()
    {
        __asm
        {
            mov  eax, [esp]
            pushad
            push eax
            call Before
            add  esp, 4
            popad
            call dword ptr [fnProj]
            pushad
            call After
            popad
            jmp  dword ptr [resume]
        }
    }
}

bool DynFovAvailable() { return FOV::hooked; }
bool DynFovEnabled() { return FOV::dynOn; }
void DynFovSetEnabled(bool on) { FOV::dynOn = on; }
bool CamShakeEnabled() { return FOV::shakeOn; }
void CamShakeSetEnabled(bool on) { FOV::shakeOn = on; }
const char* CamName(int cam) { return FOV::cams[cam].name; }
float CamGameFov(int cam) { return FOV::povOrig[FOV::cams[cam].mode] * 360.0f / 65536.0f; }
// The value behind an INI key. Per camera keys are given without the camera's name:
// "FOV", "DynamicFOV", "DynamicFOVWidening", "Shake", "ShakeStrength". Toggles come back as 0 / 1.
float* CamValue(const char* key, int cam)
{
    using namespace FOV;
    static float b;
    auto flag = [](bool& v) { b = v ? 1.0f : 0.0f; return &b; };
    Cam& c = cams[std::clamp(cam, 0, kCamCount - 1)];
    if (!strcmp(key, "FOV")) return &c.baseDeg;
    if (!strcmp(key, "DynamicFOV")) return flag(c.dyn);
    if (!strcmp(key, "DynamicFOVWidening")) return &c.widen;
    if (!strcmp(key, "Shake")) return flag(c.shake);
    if (!strcmp(key, "ShakeStrength")) return &c.shakeAmt;
    if (!strcmp(key, "DynamicFOVFullSpeed")) return &fullSpeed;
    if (!strcmp(key, "DynamicFOVSmoothing")) return &smoothMs;
    if (!strcmp(key, "ShiftDip")) return flag(dipOn);
    if (!strcmp(key, "ShiftDipStrength")) return &dipPct;
    if (!strcmp(key, "CameraShakeFullSpeed")) return &shakeFullSpeed;
    if (!strcmp(key, "CameraShakeFrequency")) return &shakeFreq;
    if (!strcmp(key, "CameraShakeIdle")) return &shakeIdle;
    return nullptr;
}
float CamGet(const char* key, int cam) { const float* v = CamValue(key, cam); return v ? *v : 0.0f; }
void CamSet(const char* key, int cam, float v)
{
    using namespace FOV;
    Cam& c = cams[std::clamp(cam, 0, kCamCount - 1)];
    if (!strcmp(key, "DynamicFOV")) c.dyn = v != 0.0f;
    else if (!strcmp(key, "Shake")) c.shake = v != 0.0f;
    else if (!strcmp(key, "ShiftDip")) dipOn = v != 0.0f;
    else if (float* p = CamValue(key, cam)) *p = v;
    if (!strcmp(key, "FOV") && hooked) ApplyBase();   // the movers glide to the new base FOV themselves
}

class Camera
{
public:
    Camera()
    {
        // Patched synchronously in the init event, not on a worker thread.
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);

            // The drive camera mover's mode and look-behind flag, used by mouse look and the FOV.
            auto modePattern = hook::pattern("8B 5E ? 83 FB ? 74");                                     // 0x453594
            if (modePattern.size() == 1)
            {
                static auto GetCameraData = safetyhook::create_mid(modePattern.get_first(), [](SafetyHookContext& regs)
                {
                    bLookBehind = *(uint8_t*)(regs.esi + 0x51);
                    nCameraMode = *(uint32_t*)(regs.esi + 0x48);
                    HOOD::curMover = reinterpret_cast<const uint8_t*>(regs.esi);
                    FOV::moverFrame = FOV::frame;
                });
            }

            // Dynamic camera: base FOV, dynamic FOV and shake per camera (projection call and POV table are checked).
            {
                using namespace FOV;
                constexpr const char* S = "DYNAMICCAMERA";
                dynOn = iniReader.ReadInteger(S, "DynamicFOV", 1) != 0;
                fullSpeed = std::max(50.0f, iniReader.ReadFloat(S, "DynamicFOVFullSpeed", fullSpeed));
                smoothMs = std::clamp(iniReader.ReadFloat(S, "DynamicFOVSmoothing", smoothMs), 0.0f, 2000.0f);
                shakeOn = iniReader.ReadInteger(S, "CameraShake", 1) != 0;
                shakeFullSpeed = std::max(50.0f, iniReader.ReadFloat(S, "CameraShakeFullSpeed", shakeFullSpeed));
                shakeFreq = std::clamp(iniReader.ReadFloat(S, "CameraShakeFrequency", shakeFreq), 1.0f, 30.0f);
                shakeIdle = std::clamp(iniReader.ReadFloat(S, "CameraShakeIdle", shakeIdle), 0.0f, 100.0f);
                dipOn = iniReader.ReadInteger(S, "ShiftDip", 1) != 0;
                dipPct = std::clamp(iniReader.ReadFloat(S, "ShiftDipStrength", dipPct), 0.0f, 20.0f);
                dipInMs = std::clamp(iniReader.ReadFloat(S, "ShiftDipIn", dipInMs), 10.0f, 1000.0f);
                dipMs = std::clamp(iniReader.ReadFloat(S, "ShiftDipRecovery", dipMs), 10.0f, 2000.0f);
                for (Cam& c : cams)
                {
                    const std::string n = c.name;
                    c.baseDeg = std::clamp(iniReader.ReadFloat(S, n + "FOV", c.baseDeg), 0.0f, 150.0f);
                    c.dyn = iniReader.ReadInteger(S, n + "DynamicFOV", c.dyn ? 1 : 0) != 0;
                    c.widen = std::clamp(iniReader.ReadFloat(S, n + "DynamicFOVWidening", c.widen), 0.0f, 60.0f);
                    c.shake = iniReader.ReadInteger(S, n + "Shake", c.shake ? 1 : 0) != 0;
                    c.shakeAmt = std::clamp(iniReader.ReadFloat(S, n + "ShakeStrength", c.shakeAmt), 0.0f, 200.0f);
                }
                const uint8_t* call = reinterpret_cast<const uint8_t*>(kProjCall);
                const uint16_t* table = reinterpret_cast<const uint16_t*>(kPovTable);
                const bool ok = modePattern.size() == 1 && call[0] == 0xE8 && injector::GetBranchDestination(kProjCall).as_int() == kProj &&
                                call[-3] == 0x56 && call[-2] == 0x8B && call[-1] == 0xCB && table[0] == 0x32DC && table[2] == 0x4000 &&
                                Game::pGameFlowState && Game::pPlayers;   // read by Before()
                if (ok)
                {
                    memcpy(povOrig, table, sizeof(povOrig));
                    QueryPerformanceFrequency(&qpf);
                    injector::MakeJMP(kProjCall, ProjHook, true);
                    hooked = true;
                    ApplyBase();
                }
                DiagNote("Dynamic camera: %s (Dynamic FOV %s, Camera Shake %s, Shift Dip %s; per camera in [DYNAMICCAMERA])",
                         hooked ? "on" : "NOT (the projection call / POV table is not the game's v1.2 code)", dynOn ? "on" : "off", shakeOn ? "on" : "off", dipOn ? "on" : "off");
            }

            // CubicCameraMover::Update's look-at call: fixed hood camera with FixedHoodCam, mouse look with [MOUSELOOK] MouseLook.
            auto pattern = hook::pattern("E8 ? ? ? ? 8B 4E ? 8D 84 24 ? ? ? ? 50 51");
            PatternCheck chk("Camera hood view and mouse look");
            chk.Need(pattern, "look-at call");
            if (!chk.Report()) return;
            hb_eCreateLookAtMatrix.fun = injector::MakeCALL(pattern.get_first(), eCreateLookAtMatrix, true).get();

            // Hood camera: only if the look-at call above is the camera mover's (0x453B44, v1.2).
            HOOD::bHorizonLock = iniReader.ReadInteger("CAMERA", "HoodHorizonLock", 0) != 0;
            HOOD::bCenterEngine = iniReader.ReadInteger("CAMERA", "HoodCenterEngine", 1) != 0;
            const bool fixedHood = iniReader.ReadInteger("CAMERA", "FixedHoodCam", 1) != 0;
            if (pattern.get_first<uint8_t>() != reinterpret_cast<uint8_t*>(0x453B44))
                DiagNote("Camera: fixed hood camera OFF - the camera mover's look-at call is not the game's v1.2 code");
            else
            {
                if (!fixedHood)
                    DiagNote("Camera: fixed hood camera off (FixedHoodCam = 0)");
                else if (GetModuleHandleA("NFSU2FixedHoodCam.asi"))
                    DiagNote("Camera: fixed hood camera OFF - NFSU2FixedHoodCam.asi is loaded (it does the same)");
                else
                {
                    HOOD::bAvailable = true;
                    DiagNote("Camera: fixed hood camera on (horizon %s)", HOOD::bHorizonLock ? "level" : "rolls with the car");
                }
                auto pan = hook::pattern("83 EC 14 A1 ? ? ? ? D9 40 04 D9 41 78 D8 20");                               // 0x45DE60
                static const uint8_t kPanStore[] = { 0x66, 0x89, 0x0D, 0x80, 0xBB, 0x82, 0x00 };   // +0x63 mov [0x82BB80], cx (written by PanHook)
                if (pan.size() == 1 && memcmp(pan.get_first(0x63), kPanStore, sizeof(kPanStore)) == 0)
                    HOOD::shPan = safetyhook::create_inline(pan.get_first(), HOOD::PanHook);
                DiagNote("Camera: engine centred in the hood view %s", HOOD::shPan ? (HOOD::bCenterEngine ? "on" : "off") : "NOT FOUND");
            }

            bMouseLook = iniReader.ReadInteger("MOUSELOOK", "MouseLook", 0) != 0;
            if (!bMouseLook)
                return;
            IdleTimeoutSeconds = iniReader.ReadFloat("MOUSELOOK", "CameraReturnTimeout", 3.0f);
            ReturnSpeed = iniReader.ReadFloat("MOUSELOOK", "CameraReturnSpeed", 2.0f);
            StickLookSensitivity = iniReader.ReadFloat("MOUSELOOK", "StickLookSensitivity", 1.0f);
            MouseLookSensitivity = iniReader.ReadFloat("MOUSELOOK", "MouseLookSensitivity", 1.0f) * 0.15f;
            InvertLook = iniReader.ReadInteger("MOUSELOOK", "InvertLook", 0) != 0;
            OnlyAllowHorizontalStickMovement = iniReader.ReadInteger("MOUSELOOK", "OnlyAllowHorizontalStickMovement", 0) != 0;


            WFP::onGameProcessEvent() += []()
            {
                bHideCursorForMouseLook = (SteadyClock::now() - LastCameraInputTime) < HideCursorDuration;
            };
        };
    }
} Camera;