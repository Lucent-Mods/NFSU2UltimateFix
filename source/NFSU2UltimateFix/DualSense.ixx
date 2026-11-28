module;

#include <stdafx.h>
#include <Xinput.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

export module DualSense;

import ComVars;
import Diagnostics;

// Sony DualSense / DualSense Edge, native over HID, USB and Bluetooth ([CONTROLLER] DualSense = 1)
//  1. Input
//     - Read on a separate thread and handed to Input.ixx as an Xbox pad state, so bindings, menus and dead zones stay as they are.
//     - Cross = A, Circle = B, Square = X, Triangle = Y, Create / touchpad click = Back, Options = Start.
//     - While a DualSense is connected the XInput pad is not read, since Steam Input would report it a second time.
//  2. Output
//     - The two motors (compatible vibration), the light bar ([CONTROLLER] LightbarColor) and the middle player light.
//     - Triggers: a light resistance while driving ([CONTROLLER] TriggerResistance, effect "feedback").
//     - What an Xbox pad's impulse triggers would get vibrates the triggers instead (effect "vibration", Nielk1's layouts).
//  3. The menus show PlayStation button names (ButtonIcons Auto) while this is the pad in use.
//  4. Gyro steering ([CONTROLLER] GyroSteering, off by default)
//     - Turning the controller like a steering wheel steers. The left / right tilt comes from the accelerometer's
//       gravity vector (independent of pitch) and is smoothed.
//     - Full lock at GyroRange degrees (negative = reversed). The stick wins where it is pushed further.
//     - Only while driving, not in menus or the pause. The stick's dead zone (Input.ixx) applies on top.
//  5. Report layouts follow the Linux driver hid-playstation.c.
//     - USB: input 0x01, output 0x02. Bluetooth: input 0x31, output 0x31 with a CRC-32 over 0xA2 + the report.
//     - Bluetooth sends the short report 0x01 until feature report 0x05 has been read.

export bool DualSenseConnected();
export bool DualSenseResistance();                                     // connected and TriggerResistance > 0
export int DualSenseResistanceLevel();                                 // 0..8 (Options > Controller)
export void DualSenseSetResistanceLevel(int level);
export bool DualSenseGyro();
export void DualSenseSetGyro(bool on);
export bool DualSenseRead(XINPUT_GAMEPAD& out);                          // this frame's state while connected
export void DualSenseOutput(float left, float right, float lt, float rt, bool driving); // motors and trigger vibration 0..1; resistance while driving

namespace DS
{
    bool bEnabled = true;
    uint8_t light[3] = { 0, 200, 170 };        // the game's turquoise
    int nResistance = 2;                       // 0 off, 1..8
    bool bGyro = false;                        // [CONTROLLER] GyroSteering
    float gyroRange = 40.0f, gyroDead = 2.0f;  // degrees: full lock, dead zone
    float roll = 0.0f;                         // the smoothed tilt, degrees

    CRITICAL_SECTION lock;                     // state and out: held only for copies (the game's frame waits on it)
    CRITICAL_SECTION wlock;                    // the write handle and the report: a Bluetooth write may take milliseconds
    XINPUT_GAMEPAD state = {};
    std::atomic<bool> connected{ false };
    HANDLE hWrite = INVALID_HANDLE_VALUE;      // under wlock
    bool bluetooth = false;
    DWORD usbLen = 48;                         // the USB output report's length (HID caps)
    uint8_t seq = 0;
    float out[4] = {};                         // the last motor / trigger values (sent again with the light bar)
    bool driving = false;
    bool lightSent = false;

    // ---------------------------------------------------------------- output
    // A trigger effect over the zones from..9 with strength 1..8 per zone, linear from `start` at zone `from` to `end` at zone 9.
    // Mode 0x21 is "feedback" (a resistance), mode 0x26 is "vibration" (with a frequency in Hz).
    // Both share the zone / strength layout.
    void Zones(uint8_t* e, uint8_t mode, int from, uint32_t start, uint32_t end)
    {
        uint16_t zones = 0; uint32_t force = 0;
        for (int i = from; i < 10; ++i)
        {
            const float k = from < 9 ? float(i - from) / float(9 - from) : 1.0f;
            const uint32_t s = std::clamp(uint32_t(start + (float(end) - float(start)) * k + 0.5f), 1u, 8u);
            zones |= uint16_t(1u << i); force |= (s - 1) << (3 * i);
        }
        e[0] = mode;
        e[1] = uint8_t(zones); e[2] = uint8_t(zones >> 8);
        e[3] = uint8_t(force); e[4] = uint8_t(force >> 8); e[5] = uint8_t(force >> 16); e[6] = uint8_t(force >> 24);
    }
    // A trigger has one effect slot. Vibration takes it while it runs (it feels stiff by itself); otherwise resistance while driving.
    void TriggerEffect(uint8_t* e, float v, bool resist)
    {
        memset(e, 0, 11);
        if (v >= 0.02f) { const uint32_t a = std::clamp(uint32_t(v * 8.0f + 0.5f), 1u, 8u); Zones(e, 0x26, 0, a, a); e[9] = 40; }   // 40 Hz: a grinding wheel, not a buzz
        // Pedal feel: the first tenth is free, then the force rises from half the level to the full level at the end of travel.
        else if (const int n = nResistance; resist && n > 0) Zones(e, 0x21, 1, uint32_t(std::max(1, (n + 1) / 2)), uint32_t(n));
        else e[0] = 0x05;                                                                                 // off
    }

    void Send()   // under wlock
    {
        if (hWrite == INVALID_HANDLE_VALUE) return;
        float o[4];
        EnterCriticalSection(&lock);
        memcpy(o, out, sizeof(o));
        const bool drv = driving;
        LeaveCriticalSection(&lock);
        uint8_t r[78] = {};
        uint8_t* c = bluetooth ? r + 3 : r + 1;                           // the common part (47 bytes)
        c[0] = 0x01 | 0x02 | 0x04 | 0x08;                                 // compatible vibration, haptics select, both trigger effects
        c[1] = 0x04 | 0x10;                                               // light bar, player lights
        c[2] = uint8_t(std::clamp(o[1], 0.0f, 1.0f) * 255.0f);            // right = the small motor
        c[3] = uint8_t(std::clamp(o[0], 0.0f, 1.0f) * 255.0f);            // left = the big motor
        TriggerEffect(c + 10, o[3], drv);                                 // R2
        TriggerEffect(c + 21, o[2], drv);                                 // L2
        if (!lightSent) { c[38] = 0x02; c[41] = 0x02; }                   // valid_flag2 + lightbar_setup: end its start-up fade (once)
        c[42] = 0x00;                                                     // player lights bright
        c[43] = 0x04;                                                     // the middle one: player 1
        c[44] = light[0]; c[45] = light[1]; c[46] = light[2];
        DWORD size = 0, written = 0;
        if (bluetooth)
        {
            r[0] = 0x31; r[1] = uint8_t(seq << 4); r[2] = 0x10;
            seq = (seq + 1) & 0x0F;
            const uint8_t head = 0xA2;
            const uint32_t crc = crc32(crc32(0, &head, 1), r, 74);
            memcpy(r + 74, &crc, 4);
            size = 78;
        }
        else { r[0] = 0x02; size = usbLen; }
        if (WriteFile(hWrite, r, size, &written, nullptr)) lightSent = true;
    }

    // ---------------------------------------------------------------- input
    SHORT Axis(uint8_t v, bool invert) { const int a = (int(v) - 128) * 258; return SHORT(std::clamp(invert ? -a - 1 : a, -32768, 32767)); }

    // b = LX LY RX RY L2 R2 ... buttons0 buttons1 buttons2 at the offsets given (full and short report differ)
    void Parse(const uint8_t* s, int b0, int l2, int r2, bool sensors)
    {
        static const WORD hat[8] = { XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT,
                                     XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT,
                                     XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_UP };
        XINPUT_GAMEPAD g = {};
        g.sThumbLX = Axis(s[0], false); g.sThumbLY = Axis(s[1], true);
        g.sThumbRX = Axis(s[2], false); g.sThumbRY = Axis(s[3], true);
        g.bLeftTrigger = s[l2]; g.bRightTrigger = s[r2];
        const uint8_t x0 = s[b0], x1 = s[b0 + 1], x2 = s[b0 + 2];
        if ((x0 & 0x0F) < 8) g.wButtons |= hat[x0 & 0x0F];
        if (x0 & 0x10) g.wButtons |= XINPUT_GAMEPAD_X;                    // square
        if (x0 & 0x20) g.wButtons |= XINPUT_GAMEPAD_A;                    // cross
        if (x0 & 0x40) g.wButtons |= XINPUT_GAMEPAD_B;                    // circle
        if (x0 & 0x80) g.wButtons |= XINPUT_GAMEPAD_Y;                    // triangle
        if (x1 & 0x01) g.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
        if (x1 & 0x02) g.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        if (x1 & 0x10) g.wButtons |= XINPUT_GAMEPAD_BACK;                 // create
        if (x1 & 0x20) g.wButtons |= XINPUT_GAMEPAD_START;                // options
        if (x1 & 0x40) g.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
        if (x1 & 0x80) g.wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;
        if (x2 & 0x02) g.wButtons |= XINPUT_GAMEPAD_BACK;                 // touchpad click
        if (sensors)                                                      // full report: accelerometer at +21 (x, y, z)
        {
            const float ax = float(int16_t(s[21] | (s[22] << 8))), ay = float(int16_t(s[23] | (s[24] << 8))), az = float(int16_t(s[25] | (s[26] << 8)));
            const float r = atan2f(-ax, sqrtf(ay * ay + az * az)) * 57.29578f;   // turned left = negative
            roll += (r - roll) * 0.15f;                                   // about 25 ms at 250 reports a second
            // Only while driving (world, race coordinator "driving"). In menus and the pause a tilted controller would scroll.
            // The dyno (RaceMode 0x89E7B0 == 8) counts as driving too, but its tuning screens are menus.
            const int* rc = GameFlowManager::pRaceCoordinator ? *GameFlowManager::pRaceCoordinator : nullptr;
            const bool driving = *reinterpret_cast<const int*>(0x8654A4) == 6 && rc && rc[0] == 4 && *reinterpret_cast<const int*>(0x89E7B0) != 8;
            if (bGyro && driving && fabsf(gyroRange) > gyroDead)
            {
                const float a = fabsf(roll) <= gyroDead ? 0.0f : (fabsf(roll) - gyroDead) / (fabsf(gyroRange) - gyroDead);
                const float v = std::clamp(a, 0.0f, 1.0f) * (roll < 0.0f ? -1.0f : 1.0f) * (gyroRange < 0.0f ? -1.0f : 1.0f);
                if (fabsf(v * 32767.0f) > fabsf(float(g.sThumbLX))) g.sThumbLX = SHORT(v * 32767.0f);
            }
        }
        EnterCriticalSection(&lock);
        state = g;
        LeaveCriticalSection(&lock);
    }

    // Opens the first DualSense on the system: a read handle (overlapped) and a write handle.
    bool Open(HANDLE& hRead)
    {
        GUID guid; HidD_GetHidGuid(&guid);
        HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (set == INVALID_HANDLE_VALUE) return false;
        bool found = false;
        SP_DEVICE_INTERFACE_DATA ifd = { sizeof(ifd) };
        for (DWORD i = 0; !found && SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &ifd); ++i)
        {
            DWORD need = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
            std::vector<uint8_t> buf(need);
            auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, nullptr, nullptr)) continue;
            HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            HIDD_ATTRIBUTES at = { sizeof(at) };
            if (HidD_GetAttributes(h, &at) && at.VendorID == 0x054C && (at.ProductID == 0x0CE6 || at.ProductID == 0x0DF2))
            {
                PHIDP_PREPARSED_DATA pp = nullptr; HIDP_CAPS caps = {};
                if (HidD_GetPreparsedData(h, &pp)) { HidP_GetCaps(pp, &caps); HidD_FreePreparsedData(pp); }
                HANDLE w = CreateFileW(det->DevicePath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (w != INVALID_HANDLE_VALUE)
                {
                    const bool bt = caps.OutputReportByteLength > 64;
                    if (bt) { uint8_t f[64] = { 0x05 }; HidD_GetFeature(h, f, sizeof(f)); }   // the full report 0x31 from now on
                    EnterCriticalSection(&wlock);
                    hWrite = w; bluetooth = bt; lightSent = false; seq = 0;
                    usbLen = std::clamp<DWORD>(caps.OutputReportByteLength, 48, 64);
                    Send();
                    LeaveCriticalSection(&wlock);
                    hRead = h;
                    found = true;
                    DiagNote("DualSense: %s connected (%s)", at.ProductID == 0x0DF2 ? "DualSense Edge" : "DualSense", bt ? "Bluetooth" : "USB");
                    continue;
                }
            }
            CloseHandle(h);
        }
        SetupDiDestroyDeviceInfoList(set);
        return found;
    }

    void Close(HANDLE& hRead)
    {
        CloseHandle(hRead); hRead = INVALID_HANDLE_VALUE;
        EnterCriticalSection(&wlock);
        if (hWrite != INVALID_HANDLE_VALUE) CloseHandle(hWrite);
        hWrite = INVALID_HANDLE_VALUE;
        LeaveCriticalSection(&wlock);
        EnterCriticalSection(&lock);
        state = {};
        LeaveCriticalSection(&lock);
        connected = false;
        DiagNote("DualSense: disconnected");
    }

    DWORD WINAPI ReadThread(void*)
    {
        HANDLE hRead = INVALID_HANDLE_VALUE;
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        uint8_t r[128];
        for (;;)
        {
            if (hRead == INVALID_HANDLE_VALUE)
            {
                if (!Open(hRead)) { Sleep(2000); continue; }              // plugged in later: found within 2 s
                connected = true;
            }
            OVERLAPPED ov = {}; ov.hEvent = ev; ResetEvent(ev);
            DWORD got = 0;
            if (!ReadFile(hRead, r, sizeof(r), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) { Close(hRead); continue; }
            if (WaitForSingleObject(ev, 1000) != WAIT_OBJECT_0) { CancelIo(hRead); GetOverlappedResult(hRead, &ov, &got, TRUE); continue; }   // none for a second: ask again
            if (!GetOverlappedResult(hRead, &ov, &got, FALSE)) { Close(hRead); continue; }
            if (r[0] == 0x01 && got >= 64) Parse(r + 1, 7, 4, 5, true);    // USB
            else if (r[0] == 0x31 && got >= 64) Parse(r + 2, 7, 4, 5, true);   // Bluetooth, full
            else if (r[0] == 0x01 && got >= 10) Parse(r + 1, 4, 7, 8, false);  // Bluetooth, short (before the feature read)
        }
    }
}

bool DualSenseConnected() { return DS::connected; }
bool DualSenseResistance() { return DS::connected && DS::nResistance > 0; }
int DualSenseResistanceLevel() { return DS::nResistance; }
bool DualSenseGyro() { return DS::bGyro; }
void DualSenseSetGyro(bool on) { DS::bGyro = on; }
void DualSenseSetResistanceLevel(int level)
{
    DS::nResistance = std::clamp(level, 0, 8);
    if (!DS::connected) return;
    EnterCriticalSection(&DS::wlock);
    DS::Send();                                // applies at once in a race; from the pause menu once the race resumes
    LeaveCriticalSection(&DS::wlock);
}

bool DualSenseRead(XINPUT_GAMEPAD& out)
{
    if (!DS::connected) return false;
    EnterCriticalSection(&DS::lock);
    out = DS::state;
    LeaveCriticalSection(&DS::lock);
    return true;
}

void DualSenseOutput(float left, float right, float lt, float rt, bool driving)
{
    if (!DS::connected) return;
    EnterCriticalSection(&DS::lock);
    DS::out[0] = left; DS::out[1] = right; DS::out[2] = lt; DS::out[3] = rt;
    DS::driving = driving;
    LeaveCriticalSection(&DS::lock);
    EnterCriticalSection(&DS::wlock);
    DS::Send();
    LeaveCriticalSection(&DS::wlock);
}

class DualSense
{
public:
    DualSense()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            DS::bEnabled = iniReader.ReadInteger("CONTROLLER", "DualSense", 1) != 0;
            if (!DS::bEnabled) { DiagNote("DualSense: off (DualSense = 0)"); return; }
            DS::nResistance = std::clamp(iniReader.ReadInteger("CONTROLLER", "TriggerResistance", 4), 0, 8);
            DS::bGyro = iniReader.ReadInteger("CONTROLLER", "GyroSteering", 0) != 0;
            DS::gyroRange = std::clamp(iniReader.ReadFloat("CONTROLLER", "GyroRange", 40.0f), -90.0f, 90.0f);
            DS::gyroDead = std::clamp(iniReader.ReadFloat("CONTROLLER", "GyroDeadzone", 2.0f), 0.0f, 20.0f);
            int r = 0, g = 200, b = 170;
            if (sscanf_s(iniReader.ReadString("CONTROLLER", "LightbarColor", "0 200 170").c_str(), "%d %d %d", &r, &g, &b) == 3)
            {
                DS::light[0] = uint8_t(std::clamp(r, 0, 255)); DS::light[1] = uint8_t(std::clamp(g, 0, 255)); DS::light[2] = uint8_t(std::clamp(b, 0, 255));
            }
            InitializeCriticalSection(&DS::lock);
            InitializeCriticalSection(&DS::wlock);
            CreateThreadAutoClose(nullptr, 0, DS::ReadThread, nullptr, 0, nullptr);
            DiagNote("DualSense: on (USB / Bluetooth, looked for every 2 s; light bar %d %d %d, trigger resistance %d)", DS::light[0], DS::light[1], DS::light[2], DS::nResistance);
        };
    }
} DualSense;
