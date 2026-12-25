module;

#include <stdafx.h>
#include <Xinput.h>
#include <string>
#include <cmath>
#include <filesystem>
#include <vector>
#include <timeapi.h>
#include <algorithm>
// VK codes of newer Windows SDK targets (winuser.h, _WIN32_WINNT >= 0x0604) that the XtendedInput tables name
#ifndef VK_GAMEPAD_A
#define VK_NAVIGATION_VIEW 0x88
#define VK_NAVIGATION_MENU 0x89
#define VK_NAVIGATION_UP 0x8A
#define VK_NAVIGATION_DOWN 0x8B
#define VK_NAVIGATION_LEFT 0x8C
#define VK_NAVIGATION_RIGHT 0x8D
#define VK_NAVIGATION_ACCEPT 0x8E
#define VK_NAVIGATION_CANCEL 0x8F
#define VK_GAMEPAD_A 0xC3
#define VK_GAMEPAD_B 0xC4
#define VK_GAMEPAD_X 0xC5
#define VK_GAMEPAD_Y 0xC6
#define VK_GAMEPAD_RIGHT_SHOULDER 0xC7
#define VK_GAMEPAD_LEFT_SHOULDER 0xC8
#define VK_GAMEPAD_LEFT_TRIGGER 0xC9
#define VK_GAMEPAD_RIGHT_TRIGGER 0xCA
#define VK_GAMEPAD_DPAD_UP 0xCB
#define VK_GAMEPAD_DPAD_DOWN 0xCC
#define VK_GAMEPAD_DPAD_LEFT 0xCD
#define VK_GAMEPAD_DPAD_RIGHT 0xCE
#define VK_GAMEPAD_MENU 0xCF
#define VK_GAMEPAD_VIEW 0xD0
#define VK_GAMEPAD_LEFT_THUMBSTICK_BUTTON 0xD1
#define VK_GAMEPAD_RIGHT_THUMBSTICK_BUTTON 0xD2
#define VK_GAMEPAD_LEFT_THUMBSTICK_UP 0xD3
#define VK_GAMEPAD_LEFT_THUMBSTICK_DOWN 0xD4
#define VK_GAMEPAD_LEFT_THUMBSTICK_RIGHT 0xD5
#define VK_GAMEPAD_LEFT_THUMBSTICK_LEFT 0xD6
#define VK_GAMEPAD_RIGHT_THUMBSTICK_UP 0xD7
#define VK_GAMEPAD_RIGHT_THUMBSTICK_DOWN 0xD8
#define VK_GAMEPAD_RIGHT_THUMBSTICK_RIGHT 0xD9
#define VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT 0xDA
#endif
#include "xinput/NFSU2_EventNames.h"
#include "xinput/NFSU_XtendedInput_XInputConfig.h"
#include "xinput/NFSU_XtendedInput_VKHash.h"
#include "xinput/DefaultControls.h"

export module Input;

import ComVars;
import Diagnostics;
import DualSense;

// Built-in controller support ([CONTROLLER] NativeInput = 1)
// A port of NFSU-XtendedInput by xan1242 (MIT, xinput/LICENSE.txt) for NFSU2 v1.2, so it can be configured in the
// game's options and drive the pad's rumble.
//  1. Same as XtendedInput
//     - The game's DirectInput pad reading and event generation are switched off (0x5C19D7, 0x5D04B3, 0x5CFD7D, 0x5D2C83).
//       The per-frame read (call 0x5D2C97) reads the Xbox pad (XInput, port 0) and the keyboard instead.
//     - Every JoyEvent gets the fix's scanner (FindScannerConfig 0x572120), using the pad and keyboard bindings of
//       NFSU2UltimateFix.Controls.ini (XtendedInput's format).
//     - The front-end cursor follows the Windows mouse (call 0x581475; XtendedInput and NFSU2ExtraOptions use 0x581470).
//  2. Different from XtendedInput
//     - Steering goes through the game's own handler (0x407750). The steer event carries the combined value
//       (stick + pad buttons + keys) as its byte, so replays record the real steering.
//     - Round stick dead zones, with the rest rescaled to the full range ([CONTROLLER] LeftStickDeadzone / RightStickDeadzone).
//     - No input while the game window is in the background. One player only (the PC version has no split screen).
//       No raw keyboard input.
//  3. Off when NFSU_XtendedInput.asi is loaded (that one runs instead) or when a site is not the game's v1.2 code.

export bool InputNativeActive();
export void InputInstall();                    // idempotent: Compat.ixx calls it before it decides its own path
export const XINPUT_GAMEPAD& InputPad();       // this frame's pad state (dead zones applied)
export bool InputPadConnected();
export uint8_t InputKeyByName(const char* name);      // a key as in the controls file (VK_F6, H, ...), 0 = none
export uint16_t InputPadButtonByName(const char* name);   // a pad button as in the controls file (XINPUT_GAMEPAD_...), 0 = none

// The controls page (ControlsMenu.ixx): the vanilla keyboard / pad page's 18 rows, column 0 = pad, column 1 = keyboard.
export int InputRowCount();                    // rows of the current page
export uint32_t InputRowName(int row);         // the game's own (localised) label, 0 = use InputRowLabel
export const char* InputRowLabel(int row);
export int InputPageCount();
export int InputPage();
export void InputSetPage(int page);
export const char* InputPageName();
export std::string InputBindingText(int row, int col);
export void InputCaptureStart(int row, int col);   // the next button / key pressed becomes the binding
export bool InputCaptureActive(int row, int col);
export void InputResetBindings();
export bool InputClearBinding(int row, int col);   // removes one binding; not on the menu page (it must stay usable)
export void InputCaptureSetDoneFlag(int* flag);    // set to 0 when a capture ends (the page waits on it)
// What a menu action is bound to, for the menus' help texts: 0 select, 1 back, 2 button 1, 3 button 2, 4 quit.
// mode 1 = Xbox / 2 = PlayStation icon token, 3 = "[Key]". Empty when unbound or when the built-in input is off.
export std::string InputMenuActionText(int action, int mode);

namespace IN
{
    struct ScannerConfig                       // the game's layout (0x20 bytes)
    {
        unsigned int JoyConfigType = 0xFF;
        unsigned int unk1;
        unsigned int JoyEvent;
        unsigned int ScannerFunctionPointer;
        uint16_t Bind;                         // XINPUT_GAMEPAD_* bit, or a *_CONFIGDEF for triggers / sticks
        uint16_t Bind2;
        uint8_t unk5[2];
        uint8_t replay;                        // +0x16: also polled while a replay plays (the game's table sets it for FENG_*, lane change, LIVE_TYPE_CHANGED)
        uint8_t unk7;
        unsigned int param;
        unsigned int keycode;                  // VK code of the keyboard binding
    };
    static_assert(sizeof(ScannerConfig) == 0x20);

    bool bActive = false;
    ScannerConfig configs[MAX_JOY_EVENT];
    uint8_t eventState[MAX_JOY_EVENT];         // last state sent per event (digital: 0 / 1, analog: the byte)
    int8_t pressPort[MAX_JOY_EVENT];           // digital: the port whose queue got the press (-1 = none)

    typedef DWORD(WINAPI* XInputGetState_t)(DWORD, XINPUT_STATE*);
    XInputGetState_t pXInputGetState = nullptr;
    XINPUT_GAMEPAD pad = {};
    bool padConnected = false;
    DWORD nextPollMs = GetTickCount();         // a missing pad is asked again only every second (XInput is slow then)

    // settings
    SHORT shiftThreshold = SHORT(0.75f * 0x7FFF), stickDigitalThreshold = SHORT(0.50f * 0x7FFF);
    BYTE triggerThreshold = BYTE(0.12f * 0xFF);
    int keyboardMode = 0;                      // 0 = GetAsyncKeyState while scanning, 1 = GetKeyboardState once per frame
    bool bConfineMouse = false;
    BYTE vkStates[256] = {};
    bool bFocus = true;                        // the game window is in front

    WORD steerLeftButton = 0, steerRightButton = 0, steerLeftAxis = XINPUT_GAMEPAD_LS_LEFT_CONFIGDEF, steerRightAxis = XINPUT_GAMEPAD_LS_RIGHT_CONFIGDEF;
    BYTE steerLeftKey = VK_LEFT, steerRightKey = VK_RIGHT;
    WORD backOld = 0;

    // game addresses (v1.2, every code site checked before use)
    uint8_t* pJoystickTypeP1 = reinterpret_cast<uint8_t*>(0x864788);
    uint8_t* pJoystickTypeP2 = reinterpret_cast<uint8_t*>(0x864789);
    int* pDeviceCount = reinterpret_cast<int*>(0x870764);
    void(__cdecl* InitJoystick)() = reinterpret_cast<void(__cdecl*)()>(0x579550);
    void(__cdecl* FESendKeystroke)(unsigned int) = reinterpret_cast<void(__cdecl*)(unsigned int)>(0x55DBD0);

    // ---------------------------------------------------------------- pad
    // round dead zone, the rest rescaled to the full range (XtendedInput: square, not rescaled)
    void ApplyDeadzone(SHORT& x, SHORT& y, float dz)
    {
        const float fx = x / 32767.0f, fy = y / 32767.0f;
        const float mag = sqrtf(fx * fx + fy * fy);
        if (mag <= dz || mag <= 0.0f) { x = y = 0; return; }
        const float k = std::min(1.0f, (mag - dz) / (1.0f - dz)) / mag;
        x = SHORT(std::clamp(fx * k, -1.0f, 1.0f) * 32767.0f);
        y = SHORT(std::clamp(fy * k, -1.0f, 1.0f) * 32767.0f);
    }

    void ReadPad()
    {
        XINPUT_STATE st = {};
        const DWORD now = GetTickCount();
        bPadIsPlayStation = DualSenseRead(st.Gamepad);   // a DualSense first: the XInput pad then is not read (Steam Input would double it)
        const bool due = int32_t(now - nextPollMs) >= 0;   // wrap-safe (GetTickCount wraps after 49.7 days)
        if (bPadIsPlayStation || (pXInputGetState && (padConnected || due) && pXInputGetState(0, &st) == ERROR_SUCCESS))
        {
            padConnected = true;
            pad = st.Gamepad;
            ApplyDeadzone(pad.sThumbLX, pad.sThumbLY, fStickDeadzone[0] / 100.0f);
            ApplyDeadzone(pad.sThumbRX, pad.sThumbRY, fStickDeadzone[1] / 100.0f);
        }
        else
        {
            if (padConnected || due) nextPollMs = now + 1000;
            padConnected = false;
            pad = {};
        }
        if (!bFocus) pad = {};                 // in the background: everything released
        if (pad.wButtons || pad.sThumbLX || pad.sThumbLY || pad.sThumbRX || pad.sThumbRY || pad.bLeftTrigger > triggerThreshold || pad.bRightTrigger > triggerThreshold)
            bLastInputWasPad = true;

        // the right stick for the free camera (Camera.ixx), -1..1, Y down positive as the DirectInput path
        g_RightStick.RawX = int(pad.sThumbRX) + 32768;
        g_RightStick.RawY = -int(pad.sThumbRY) + 32768;
        g_RightStick.X = pad.sThumbRX / 32767.0f;
        g_RightStick.Y = -pad.sThumbRY / 32767.0f;
    }

    // 0..1 for a trigger or one stick direction, -1..1 for a whole axis
    float AnalogValue(WORD bind)
    {
        switch (bind)
        {
        case XINPUT_GAMEPAD_LT_CONFIGDEF: return pad.bLeftTrigger / 255.0f;
        case XINPUT_GAMEPAD_RT_CONFIGDEF: return pad.bRightTrigger / 255.0f;
        case XINPUT_GAMEPAD_LS_X_CONFIGDEF: return pad.sThumbLX / 32767.0f;
        case XINPUT_GAMEPAD_LS_Y_CONFIGDEF: return pad.sThumbLY / 32767.0f;
        case XINPUT_GAMEPAD_RS_X_CONFIGDEF: return pad.sThumbRX / 32767.0f;
        case XINPUT_GAMEPAD_RS_Y_CONFIGDEF: return pad.sThumbRY / 32767.0f;
        case XINPUT_GAMEPAD_LS_UP_CONFIGDEF: return std::max(0.0f, pad.sThumbLY / 32767.0f);
        case XINPUT_GAMEPAD_LS_DOWN_CONFIGDEF: return std::max(0.0f, -pad.sThumbLY / 32767.0f);
        case XINPUT_GAMEPAD_LS_LEFT_CONFIGDEF: return std::max(0.0f, -pad.sThumbLX / 32767.0f);
        case XINPUT_GAMEPAD_LS_RIGHT_CONFIGDEF: return std::max(0.0f, pad.sThumbLX / 32767.0f);
        case XINPUT_GAMEPAD_RS_UP_CONFIGDEF: return std::max(0.0f, pad.sThumbRY / 32767.0f);
        case XINPUT_GAMEPAD_RS_DOWN_CONFIGDEF: return std::max(0.0f, -pad.sThumbRY / 32767.0f);
        case XINPUT_GAMEPAD_RS_LEFT_CONFIGDEF: return std::max(0.0f, -pad.sThumbRX / 32767.0f);
        case XINPUT_GAMEPAD_RS_RIGHT_CONFIGDEF: return std::max(0.0f, pad.sThumbRX / 32767.0f);
        default: return 0.0f;
        }
    }

    bool IsShift(unsigned ev) { return ev == JOY_EVENT_SHIFTUP || ev == JOY_EVENT_SHIFTDOWN || ev == JOY_EVENT_SHIFTUP_ALTERNATE || ev == JOY_EVENT_SHIFTDOWN_ALTERNATE; }
    bool IsTimeCritical(unsigned ev)          // throttle / brake: sent every poll, as XtendedInput does
    {
        return ev == JOY_EVENT_THROTTLE || ev == JOY_EVENT_BRAKE || ev == JOY_EVENT_THROTTLE_ANALOG || ev == JOY_EVENT_THROTTLE_ANALOG_ALTERNATE ||
               ev == JOY_EVENT_BRAKE_ANALOG || ev == JOY_EVENT_BRAKE_ANALOG_ALTERNATE;
    }

    // a button, or a trigger / stick direction past its threshold
    bool PadDown(const ScannerConfig* c)
    {
        const WORD b = c->Bind;
        if (!b) return false;
        if (b < XINPUT_GAMEPAD_LT_CONFIGDEF || b > XINPUT_GAMEPAD_RS_RIGHT_CONFIGDEF) return (pad.wButtons & b) != 0;
        if (b == XINPUT_GAMEPAD_LT_CONFIGDEF) return pad.bLeftTrigger > triggerThreshold;
        if (b == XINPUT_GAMEPAD_RT_CONFIGDEF) return pad.bRightTrigger > triggerThreshold;
        if (b <= XINPUT_GAMEPAD_RS_Y_CONFIGDEF) return false;   // a whole axis (LS_X ...) is no button, only a direction is
        const float t = (IsShift(c->JoyEvent) ? shiftThreshold : stickDigitalThreshold) / 32767.0f;
        return AnalogValue(b) > t;
    }

    bool KeyDown(unsigned vk)
    {
        if (!vk || !bFocus) return false;
        return keyboardMode == 1 ? (vkStates[vk] & 0x80) != 0 : (GetAsyncKeyState(vk) & 0x8000) != 0;
    }

    // ---------------------------------------------------------------- scanners (called by the game's port evaluator)
    // Return 0 for no change, JoyEvent for "released", JoyEvent + (value << 8) for "pressed" / an analog value.
    int __cdecl ScanNone(void*, unsigned*, unsigned, ScannerConfig*, void*) { return 0; }

    // Both ports' action queues poll the same digital event (the last argument is the queue, +0x1B4 its port).
    // The release goes to the port that got the press; another port's poll leaves it waiting. Otherwise that port could
    // take the release, and the menu on the pressing port keeps scrolling until the next press.
    bool DigitalChanged(unsigned ev, uint8_t down, const void* queue)
    {
        if (down == eventState[ev]) return false;
        const int8_t port = int8_t(*reinterpret_cast<const int*>(static_cast<const uint8_t*>(queue) + 0x1B4));
        if (!down && pressPort[ev] >= 0 && pressPort[ev] != port) return false;
        eventState[ev] = down;
        pressPort[ev] = down ? port : -1;
        return true;
    }

    // Front-end events (FENG_START..FENG_QUIT, 0x1E..0x32) are not recorded into a replay. The game's driving action map has none,
    // so a vanilla replay never holds them. Otherwise the replay would drive its own menu (nitro = back ends it, A pauses).
    // This applies only while the input of a recorded world step is read (Timebase.ixx sets the flag around
    // GenerateJoyEvents). The pause menu reads its input outside the world step, and the replay screen does not record.
    bool RecordingFE(unsigned ev)
    {
        return bRecordingStepInput && ev >= JOY_EVENT_FENG_START && ev <= JOY_EVENT_FENG_QUIT;
    }

    int __cdecl ScanUpOrDown(void*, unsigned*, unsigned, ScannerConfig* c, void* queue)
    {
        const uint8_t down = (PadDown(c) || KeyDown(c->keycode)) ? 1 : 0;
        if (!DigitalChanged(c->JoyEvent, down, queue) && !IsTimeCritical(c->JoyEvent)) return 0;
        if (RecordingFE(c->JoyEvent)) return 0;
        return down ? int(c->JoyEvent + (c->param << 8)) : int(c->JoyEvent);
    }

    int __cdecl ScanDown(void*, unsigned*, unsigned, ScannerConfig* c, void* queue)   // only the press
    {
        const uint8_t down = (PadDown(c) || KeyDown(c->keycode)) ? 1 : 0;
        if (!DigitalChanged(c->JoyEvent, down, queue)) return 0;
        if (RecordingFE(c->JoyEvent)) return 0;
        return down ? int(c->JoyEvent) : 0;
    }

    int __cdecl ScanAnalog(void*, unsigned*, unsigned, ScannerConfig* c, void*)
    {
        const unsigned ev = c->JoyEvent;
        uint8_t axis = 0;
        if (c->Bind == XINPUT_GAMEPAD_LT_CONFIGDEF) axis = pad.bLeftTrigger;
        else if (c->Bind == XINPUT_GAMEPAD_RT_CONFIGDEF) axis = pad.bRightTrigger;
        else if (c->Bind >= XINPUT_GAMEPAD_LS_X_CONFIGDEF && c->Bind <= XINPUT_GAMEPAD_RS_Y_CONFIGDEF)
            axis = uint8_t(int8_t(AnalogValue(c->Bind) * 127.0f) + 0x80);   // a whole axis: centre 0x80
        else axis = uint8_t(lroundf(AnalogValue(c->Bind) * 255.0f));       // one stick direction: 0 at rest, like a trigger
        if (ev == JOY_EVENT_DEBUG_CAMERA_INOUT || ev == JOY_EVENT_CARSEL_ORBIT_UPDOWN || ev == JOY_EVENT_HYDRAULIC_PRESSURIZE_ANALOG_UD || ev == JOY_EVENT_HYDRAULIC_BOUNCE_ANALOG_UD)
            axis = uint8_t(-axis);                // axes the game reads the other way round
        if (axis == eventState[ev] && !IsTimeCritical(ev)) return 0;
        eventState[ev] = axis;
        return int(ev + (axis << 8));
    }

    // drag race lane change on a stick axis: one direction per event (XtendedInput's, its INI keeps them off)
    int __cdecl ScanDragSteer(void*, unsigned*, unsigned, ScannerConfig* c, void*)
    {
        const int8_t v = int8_t(AnalogValue(c->Bind) * 127.0f);
        if (uint8_t(v) == eventState[c->JoyEvent]) return 0;
        eventState[c->JoyEvent] = uint8_t(v);
        if ((c->JoyEvent == JOY_EVENT_DRAG_RACE_CHANGE_LANE_LEFT_ANALOG && v < 0) || (c->JoyEvent == JOY_EVENT_DRAG_RACE_CHANGE_LANE_RIGHT_ANALOG && v > 0))
            return int(c->JoyEvent + (uint8_t(v) << 8));
        return 0;
    }

    // Steering: stick + pad buttons + keys, -1 (right) .. 1 (left), sent every poll as the steer event's byte. The game's
    // handler 0x407750 turns the byte back: 0xFF = -1, else (byte - 128) * -1/128.
    int __cdecl ScanSteer(void*, unsigned*, unsigned, ScannerConfig* c, void*)
    {
        float s = AnalogValue(steerLeftAxis) - AnalogValue(steerRightAxis);
        if (pad.wButtons & steerLeftButton) s += 1.0f;
        if (pad.wButtons & steerRightButton) s -= 1.0f;
        if (KeyDown(steerLeftKey)) s += 1.0f;
        if (KeyDown(steerRightKey)) s -= 1.0f;
        s = std::clamp(s, -1.0f, 1.0f);
        const int b = std::clamp(int(lroundf(128.0f - s * 128.0f)), 0, 255);
        return int(c->JoyEvent + (b << 8));
    }

    ScannerConfig* __cdecl FindScannerConfig(unsigned int joyEvent, int, int)
    {
        return joyEvent < MAX_JOY_EVENT ? &configs[joyEvent] : nullptr;
    }

    void CaptureTick();
    bool CaptureRunning();

    // ---------------------------------------------------------------- per frame (replaces the call 0x5D2C97)
    void __stdcall ReadControllerData()
    {
        const HWND game = hWnd;                // the game window 0x870990 (ComVars)
        bFocus = game && GetForegroundWindow() == game;
        ReadPad();
        if (*pDeviceCount != (padConnected ? 2 : 1)) memset(pressPort, -1, sizeof(pressPort));   // a port stops being polled
        *pDeviceCount = padConnected ? 2 : 1;
        *pJoystickTypeP1 = 1;                  // the keyboard is always there
        *pJoystickTypeP2 = 0xFF;               // no second player
        if (keyboardMode == 1) { if (!bFocus || !GetKeyboardState(vkStates)) memset(vkStates, 0, sizeof(vkStates)); }

        // Back: the front end's quit key (as XtendedInput), once per press - not while a binding is captured
        if ((pad.wButtons & XINPUT_GAMEPAD_BACK) != backOld)
        {
            if ((pad.wButtons & XINPUT_GAMEPAD_BACK) && !CaptureRunning()) FESendKeystroke('Q');
            backOld = pad.wButtons & XINPUT_GAMEPAD_BACK;
        }
        CaptureTick();
    }

    // replaces the call of InitJoystick at 0x57ED80
    void __cdecl InitJoystickHook()
    {
        InitJoystick();
        *pDeviceCount = 2;                     // without it the game reads nothing
    }

    // ---------------------------------------------------------------- Windows mouse for the front end
    bool mouseDown[3] = {}, mouseOld[3] = {};  // left, middle, right
    DWORD lastMouseMove = 0;
    constexpr DWORD kMouseHideMs = 5000;
    HCURSOR Cursor(bool show) { return SetCursor(show && !bHideCursorForMouseLook ? LoadCursor(nullptr, IDC_ARROW) : nullptr); }

    // the game's FE mouse block (0x8763D4..): position in 640x480 space, orbit delta, three buttons x three flags
    void __cdecl UpdateFECursorPos()
    {
        HWND w = hWnd;
        if (!w) return;
        POINT p; GetCursorPos(&p);
        ScreenToClient(w, &p);                 // the client area (XtendedInput took the window rect: off by the border in a window)
        RECT r; GetClientRect(w, &r);
        const float ratio = 480.0f / std::max(1L, r.bottom - r.top);   // the front end works in 480 lines
        const int x = int(p.x * ratio), y = int(p.y * ratio);
        int* curX = reinterpret_cast<int*>(0x8763D4);
        int* curY = reinterpret_cast<int*>(0x8763D8);
        // Movement since the last loop: hover selects a row, a drag with a held button (left or wheel) turns the car.
        // Not while a pad is connected; the right stick turns the car then.
        const bool noOrbit = padConnected && (mouseDown[0] || mouseDown[1] || mouseDown[2]);
        *reinterpret_cast<int*>(0x8763E4) = noOrbit ? 0 : x - *curX;
        *reinterpret_cast<int*>(0x8763E8) = noOrbit ? 0 : y - *curY;
        if (x != *curX || y != *curY) { lastMouseMove = timeGetTime(); Cursor(true); }
        else if (timeGetTime() - lastMouseMove > kMouseHideMs) Cursor(false);   // elapsed time: wrap-safe
        *curX = x; *curY = y;

        // a click lasts exactly one loop (the game reads it eagerly); the first flag stays while held (car orbit)
        static const uintptr_t kFlags[3] = { 0x8763F1, 0x8763F7, 0x8763F4 };   // left, middle, right
        for (int i = 0; i < 3; ++i)
        {
            bool* f = reinterpret_cast<bool*>(kFlags[i]);
            if (mouseDown[i] != mouseOld[i])
            {
                f[0] = mouseDown[i]; f[1] = mouseDown[i]; f[2] = !mouseDown[i];
                mouseOld[i] = mouseDown[i];
            }
            else { f[1] = false; f[2] = false; }
        }
    }

    WNDPROC GameWndProc = nullptr;
    LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_KEYDOWN: bLastInputWasPad = false; break;
        case WM_LBUTTONDOWN: mouseDown[0] = true; bLastInputWasPad = false; return 0;
        case WM_LBUTTONUP: mouseDown[0] = false; return 0;
        case WM_MBUTTONDOWN: mouseDown[1] = true; return 0;
        case WM_MBUTTONUP: mouseDown[1] = false; return 0;
        case WM_RBUTTONDOWN: mouseDown[2] = true; return 0;
        case WM_RBUTTONUP: mouseDown[2] = false; return 0;
        case WM_SETFOCUS:
            if (bConfineMouse) { RECT r; GetWindowRect(h, &r); ClipCursor(&r); }
            break;
        default: break;
        }
        return CallWindowProcA(GameWndProc, h, msg, wp, lp);
    }

    // ---------------------------------------------------------------- bindings
    BYTE KeyFromName(const std::string& s)
    {
        if (BYTE vk = ConvertVKNameToValue(s.c_str())) return vk;
        // A single character is a letter or digit key, as KeyName writes them. Anything else ("," or a Latin-1 letter)
        // would be another key's code or past the end of the name tables (255 entries).
        const int c = s.size() == 1 ? toupper(static_cast<unsigned char>(s[0])) : 0;
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ? BYTE(c) : 0;
    }

    uint8_t replayFlag[MAX_JOY_EVENT] = {};

    // the game's scanner table (0x7FDD10, count [0x7FE770], 0x20 each): which events are also polled during a replay
    void ReadReplayFlags()
    {
        const int n = *reinterpret_cast<const int*>(0x7FE770);
        const ScannerConfig* t = reinterpret_cast<const ScannerConfig*>(0x7FDD10);
        for (int i = 0; i < n && i < 256; ++i)
            if (t[i].JoyEvent < MAX_JOY_EVENT && t[i].replay) replayFlag[t[i].JoyEvent] = 1;
    }

    void LoadBindings()
    {
        CIniReader controls("NFSU2UltimateFix.Controls.ini");
        for (unsigned i = 0; i < MAX_JOY_EVENT; ++i)
        {
            ScannerConfig& c = configs[i];
            c = {};
            c.JoyEvent = i;
            c.param = 0xFF;
            // Also polled during a replay: the game's table sets this for FENG_*, the lane change and LIVE_TYPE_CHANGED.
            // The lane change is excluded here. A vanilla replay runs the menu action map, which has no lane change,
            // and live input would steer the replayed drag race off its recording.
            c.replay = (i >= JOY_EVENT_DRAG_RACE_CHANGE_LANE_LEFT && i <= JOY_EVENT_DRAG_RACE_CHANGE_LANE_RIGHT_ANALOG) ? 0 : replayFlag[i];
            c.keycode = KeyFromName(controls.ReadString("EventsKB", JoyEventNames[i], ""));
            const std::string padName = controls.ReadString("Events", JoyEventNames[i], "");
            const WORD analog = WORD(ConvertXInputOtherConfigDef(padName.c_str()));
            uintptr_t fn = 0;
            if (!analog)
            {
                c.Bind = WORD(ConvertXInputNameToBitmask(padName.c_str()));
                fn = bIsEventDigitalDownOnly(i) ? uintptr_t(&ScanDown) : uintptr_t(&ScanUpOrDown);
            }
            else
            {
                c.Bind = analog;
                if (bIsEventAnalog(i)) fn = uintptr_t(&ScanAnalog);
                else if (analog != XINPUT_GAMEPAD_DPAD_CONFIGDEF) fn = bIsEventDigitalDownOnly(i) ? uintptr_t(&ScanDown) : uintptr_t(&ScanUpOrDown);
                else fn = uintptr_t(&ScanNone);
                if (i == JOY_EVENT_DRAG_RACE_CHANGE_LANE_LEFT_ANALOG || i == JOY_EVENT_DRAG_RACE_CHANGE_LANE_RIGHT_ANALOG) fn = uintptr_t(&ScanDragSteer);
            }
            if (i == JOY_EVENT_STEER) fn = uintptr_t(&ScanSteer);
            if (i == JOY_EVENT_STEER_ANALOG || i == JOY_EVENT_TYPE_CHANGED) fn = uintptr_t(&ScanNone);
            // LIVE_TYPE_CHANGED keeps the game's own scanner (0x571BD0, reports the port's device type).
            // The replay screen counts a port as plugged in only through it (InitLiveJoystickTypeMonitoring 0x579520).
            // Without it no PAD message reaches the replay controls (the same problem exists in XtendedInput).
            if (i == JOY_EVENT_LIVE_TYPE_CHANGED) fn = 0x571BD0;
            c.ScannerFunctionPointer = static_cast<unsigned int>(fn);
        }
        memset(eventState, 0, sizeof(eventState));
        memset(pressPort, -1, sizeof(pressPort));

        steerLeftButton = WORD(ConvertXInputNameToBitmask(controls.ReadString("Events", "SteerLeftButton", "").c_str()));
        steerRightButton = WORD(ConvertXInputNameToBitmask(controls.ReadString("Events", "SteerRightButton", "").c_str()));
        steerLeftAxis = WORD(ConvertXInputOtherConfigDef(controls.ReadString("Events", "SteerLeftAxis", "XINPUT_GAMEPAD_LS_LEFT").c_str()));
        steerRightAxis = WORD(ConvertXInputOtherConfigDef(controls.ReadString("Events", "SteerRightAxis", "XINPUT_GAMEPAD_LS_RIGHT").c_str()));
        steerLeftKey = KeyFromName(controls.ReadString("EventsKB", "KeyboardSteerLeft", "VK_LEFT"));
        steerRightKey = KeyFromName(controls.ReadString("EventsKB", "KeyboardSteerRight", "VK_RIGHT"));
    }

    // NFSU2UltimateFix.Controls.ini next to this file: written from the defaults when it is missing
    void EnsureControlsFile()
    {
        wchar_t path[MAX_PATH];
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&EnsureControlsFile), &self);
        GetModuleFileNameW(self, path, MAX_PATH);
        std::filesystem::path p = std::filesystem::path(path).parent_path() / L"NFSU2UltimateFix.Controls.ini";
        if (std::filesystem::exists(p)) return;
        FILE* f = nullptr;
        if (_wfopen_s(&f, p.c_str(), L"wb") == 0 && f) { fwrite(kDefaultControlsIni, 1, strlen(kDefaultControlsIni), f); fclose(f); }
    }

    // ---------------------------------------------------------------- the controls page: rows, capture, writing
    // The vanilla page's rows and labels (language hashes from its row builder 0x4DBA50), with the fix's events behind them.
    //  - Throttle / brake: a trigger or stick direction goes to the analog event, a button to the digital one.
    //  - Steering uses the SteerLeft/Right Axis / Button keys of XtendedInput's format.
    //  - Three pages, switched with the page's arrows (the former device selector):
    //    driving (the vanilla 18), more (horn, reverse, drag lane change, hydraulics and garage stick axes), menus.
    //  - A page has at most 18 rows, because each row uses its own objects from the .fng.
    //  - axis: an analog event that needs a whole stick axis. A captured direction becomes its axis; no keyboard.
    struct Row { uint32_t name; const char* label; unsigned ev, evAnalog; int steer; bool axis; };   // steer: 0 no, 1 left, 2 right
    const Row kDrive[] = {
        { 0x153E7337, "", 0, 0, 1 }, { 0xBD7BA1AA, "", 0, 0, 2 },
        { 0x409607E2, "", JOY_EVENT_THROTTLE, JOY_EVENT_THROTTLE_ANALOG, 0 }, { 0x82EBCC98, "", JOY_EVENT_BRAKE, JOY_EVENT_BRAKE_ANALOG, 0 },
        { 0x3EB318CE, "", JOY_EVENT_SHIFTUP, 0, 0 }, { 0xB7D33921, "", JOY_EVENT_SHIFTDOWN, 0, 0 },
        { 0xB3D1EA35, "", JOY_EVENT_EBRAKE, 0, 0 }, { 0xDF5AEF26, "", JOY_EVENT_NITRO_BOOST, 0, 0 },
        { 0x419CA63A, "", JOY_EVENT_CAMERA_POV_CHANGE, 0, 0 }, { 0x35B9F571, "", JOY_EVENT_CAMERA_LOOKBACK, 0, 0 },
        { 0x4A1341B3, "", JOY_EVENT_REQUEST_ENGAGE_INFO, 0, 0 }, { 0x1E7E3391, "", JOY_EVENT_REQUEST_WORLD_MAP, 0, 0 },
        { 0x58BAEBBA, "", JOY_EVENT_REQUEST_MESSAGE_SYSTEM, 0, 0 }, { 0x735B2E6C, "", JOY_EVENT_REQUEST_LEGEND, 0, 0 },
        { 0x6FC04E6F, "", JOY_EVENT_RESET_CAR, 0, 0 }, { 0xA081F0CC, "", JOY_EVENT_HYDRAULIC_PRESSURIZE, 0, 0 },
        { 0x64730AAC, "", JOY_EVENT_HYDRAULIC_BOUNCE, 0, 0 }, { 0x6F99F62A, "", JOY_EVENT_PAUSE, 0, 0 },
    };
    const Row kMore[] = {
        { 0, "Horn", JOY_EVENT_HONK_HORN, 0, 0 }, { 0, "Reverse", JOY_EVENT_REVERSE, JOY_EVENT_REVERSE_ANALOG, 0 },
        { 0, "Drag: lane left", JOY_EVENT_DRAG_RACE_CHANGE_LANE_LEFT, 0, 0 }, { 0, "Drag: lane right", JOY_EVENT_DRAG_RACE_CHANGE_LANE_RIGHT, 0, 0 },
        { 0, "Hydraulics: pressure up / down", 0, JOY_EVENT_HYDRAULIC_PRESSURIZE_ANALOG_UD, 0, true },
        { 0, "Hydraulics: pressure left / right", 0, JOY_EVENT_HYDRAULIC_PRESSURIZE_ANALOG_LR, 0, true },
        { 0, "Hydraulics: bounce up / down", 0, JOY_EVENT_HYDRAULIC_BOUNCE_ANALOG_UD, 0, true },
        { 0, "Hydraulics: bounce left / right", 0, JOY_EVENT_HYDRAULIC_BOUNCE_ANALOG_LR, 0, true },
        { 0, "Garage: turn car left / right", 0, JOY_EVENT_CARSEL_ORBIT_LEFTRIGHT, 0, true },
        { 0, "Garage: turn car up / down", 0, JOY_EVENT_CARSEL_ORBIT_UPDOWN, 0, true },
        { 0, "Garage: zoom", 0, JOY_EVENT_CARSEL_ORBIT_INOUT, 0, true },
    };
    const Row kMenu[] = {
        { 0, "Menu: select", JOY_EVENT_FENG_SELECT, 0, 0 }, { 0, "Menu: back", JOY_EVENT_FENG_CANCEL, 0, 0 },
        { 0, "Menu: up", JOY_EVENT_FENG_PAD_UP, 0, 0 }, { 0, "Menu: down", JOY_EVENT_FENG_PAD_DOWN, 0, 0 },
        { 0, "Menu: left", JOY_EVENT_FENG_PAD_LEFT, 0, 0 }, { 0, "Menu: right", JOY_EVENT_FENG_PAD_RIGHT, 0, 0 },
        { 0, "Menu: button 1", JOY_EVENT_FENG_BUTTON0, 0, 0 }, { 0, "Menu: button 2", JOY_EVENT_FENG_BUTTON1, 0, 0 },
        { 0, "Menu: button 3", JOY_EVENT_FENG_BUTTON2, 0, 0 }, { 0, "Menu: button 4", JOY_EVENT_FENG_BUTTON3, 0, 0 },
        { 0, "Menu: left trigger", JOY_EVENT_FENG_LTRIGGER, 0, 0 }, { 0, "Menu: right trigger", JOY_EVENT_FENG_RTRIGGER, 0, 0 },
        { 0, "Menu: start", JOY_EVENT_FENG_START, 0, 0 }, { 0, "Menu: help", JOY_EVENT_FENG_HELP, 0, 0 },
        { 0, "Menu: quit", JOY_EVENT_FENG_QUIT, 0, 0 },
    };
    struct Page { const char* name; const Row* rows; int count; };
    const Page kPages[] = { { "Driving", kDrive, int(std::size(kDrive)) }, { "Driving 2", kMore, int(std::size(kMore)) }, { "Menus", kMenu, int(std::size(kMenu)) } };
    static_assert(std::size(kDrive) <= 18 && std::size(kMore) <= 18 && std::size(kMenu) <= 18);
    int page = 0;
    const Row* Rows() { return kPages[page].rows; }
    int RowCount() { return kPages[page].count; }

    WORD PadBind(int r)                        // what the pad column shows / compares
    {
        const Row& R = Rows()[r];
        if (R.steer == 1) return steerLeftAxis ? steerLeftAxis : steerLeftButton;
        if (R.steer == 2) return steerRightAxis ? steerRightAxis : steerRightButton;
        if (R.evAnalog && configs[R.evAnalog].Bind) return configs[R.evAnalog].Bind;
        return configs[R.ev].Bind;
    }
    BYTE KeyBind(int r)
    {
        const Row& R = Rows()[r];
        if (R.axis) return 0;
        if (R.steer == 1) return steerLeftKey;
        if (R.steer == 2) return steerRightKey;
        return BYTE(configs[R.ev].keycode);
    }

    // Sets one key of the controls file: replaces the value, or adds the key after the last key of its section.
    // Works line by line. A section is a line starting with '[' (comments may name sections too).
    // Keys compare case-insensitively, as in mINI.
    bool ControlsSet(const char* section, const char* key, const std::string& value)
    {
        CIniReader probe("NFSU2UltimateFix.Controls.ini");
        const std::filesystem::path path = probe.GetIniPath();
        std::string text;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;           // never rewrite a file that could not be read
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        fclose(f);
        const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";

        std::vector<std::string> lines;
        for (size_t s = 0; s <= text.size(); )
        {
            size_t e = text.find('\n', s);
            if (e == std::string::npos) { if (s < text.size()) lines.push_back(text.substr(s)); break; }
            std::string l = text.substr(s, e - s);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(l);
            s = e + 1;
        }
        auto trim = [](const std::string& s) { size_t a = s.find_first_not_of(" \t"); return a == std::string::npos ? std::string() : s.substr(a); };
        auto iequal = [](const std::string& a, const char* b) { return _stricmp(a.c_str(), b) == 0; };
        const std::string head = std::string("[") + section + "]";
        size_t sec = lines.size();
        for (size_t i = 0; i < lines.size(); ++i) if (iequal(trim(lines[i]), head.c_str())) { sec = i; break; }
        if (sec == lines.size()) { lines.push_back(head); sec = lines.size() - 1; }
        size_t lastKey = sec;
        bool done = false;
        for (size_t i = sec + 1; i < lines.size(); ++i)
        {
            const std::string l = trim(lines[i]);
            if (!l.empty() && l[0] == '[') break;                                 // the next section
            if (l.empty() || l[0] == ';') continue;
            lastKey = i;
            const size_t eq = l.find('=');
            if (eq == std::string::npos) continue;
            std::string k = l.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (iequal(k, key)) { lines[i] = std::string(key) + " = " + value; done = true; }   // every copy (mINI takes the last)
        }
        if (!done) lines.insert(lines.begin() + lastKey + 1, std::string(key) + " = " + value);

        std::string out;
        for (const std::string& l : lines) out += l + nl;
        if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
        fwrite(out.data(), 1, out.size(), f);
        fclose(f);
        return true;
    }

    std::string PadName(WORD b) { return b ? ConvertXInputBitmaskToName(b) : ""; }
    std::string KeyName(BYTE vk)
    {
        if (!vk) return "";
        if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, char(vk));
        return VKeyStrings[vk];
    }

    void WritePad(int r, WORD b)
    {
        const Row& R = Rows()[r];
        const bool analog = b >= XINPUT_GAMEPAD_LT_CONFIGDEF && b <= XINPUT_GAMEPAD_RS_RIGHT_CONFIGDEF;
        if (R.axis)                            // a stick direction stands for its whole axis
        {
            WORD axis = b;
            if (b == XINPUT_GAMEPAD_LS_UP_CONFIGDEF || b == XINPUT_GAMEPAD_LS_DOWN_CONFIGDEF) axis = XINPUT_GAMEPAD_LS_Y_CONFIGDEF;
            if (b == XINPUT_GAMEPAD_LS_LEFT_CONFIGDEF || b == XINPUT_GAMEPAD_LS_RIGHT_CONFIGDEF) axis = XINPUT_GAMEPAD_LS_X_CONFIGDEF;
            if (b == XINPUT_GAMEPAD_RS_UP_CONFIGDEF || b == XINPUT_GAMEPAD_RS_DOWN_CONFIGDEF) axis = XINPUT_GAMEPAD_RS_Y_CONFIGDEF;
            if (b == XINPUT_GAMEPAD_RS_LEFT_CONFIGDEF || b == XINPUT_GAMEPAD_RS_RIGHT_CONFIGDEF) axis = XINPUT_GAMEPAD_RS_X_CONFIGDEF;
            ControlsSet("Events", JoyEventNames[R.evAnalog], PadName(axis));
            return;
        }
        if (R.steer)
        {
            const char* axisKey = R.steer == 1 ? "SteerLeftAxis" : "SteerRightAxis";
            const char* buttonKey = R.steer == 1 ? "SteerLeftButton" : "SteerRightButton";
            ControlsSet("Events", axisKey, analog ? PadName(b) : "0");
            ControlsSet("Events", buttonKey, analog ? "0" : PadName(b));
            return;
        }
        if (R.evAnalog)
        {
            ControlsSet("Events", JoyEventNames[R.evAnalog], analog ? PadName(b) : "");
            ControlsSet("Events", JoyEventNames[R.ev], analog ? "" : PadName(b));
            return;
        }
        ControlsSet("Events", JoyEventNames[R.ev], PadName(b));
    }
    void WriteKey(int r, BYTE vk)
    {
        const Row& R = Rows()[r];
        if (R.axis) return;
        if (R.steer) ControlsSet("EventsKB", R.steer == 1 ? "KeyboardSteerLeft" : "KeyboardSteerRight", KeyName(vk));
        else ControlsSet("EventsKB", JoyEventNames[R.ev], KeyName(vk));
    }

    // capture: wait until everything is released (the accept press itself), then take the first new input
    int capRow = -1, capCol = 0;
    bool capArmed = false;
    DWORD capStart = 0;
    constexpr DWORD kCaptureTimeoutMs = 10000;   // the page locks the menu while it waits: never forever
    int* capDone = nullptr;                    // the page's wait flag
    bool CaptureRunning() { return capRow >= 0; }

    bool AnyKeyDown()
    {
        for (int vk = 0x08; vk < 0xFF; ++vk)
            if (GetAsyncKeyState(vk) & 0x8000) return true;
        return false;
    }
    WORD PadInputDown()                        // a button, or a trigger / stick direction past half way
    {
        for (WORD bit = 1; bit; bit <<= 1)
            if ((pad.wButtons & bit) && bit != XINPUT_GAMEPAD_BACK) return bit;
        if (pad.bLeftTrigger > 128) return XINPUT_GAMEPAD_LT_CONFIGDEF;
        if (pad.bRightTrigger > 128) return XINPUT_GAMEPAD_RT_CONFIGDEF;
        static const WORD dirs[] = { XINPUT_GAMEPAD_LS_UP_CONFIGDEF, XINPUT_GAMEPAD_LS_DOWN_CONFIGDEF, XINPUT_GAMEPAD_LS_LEFT_CONFIGDEF, XINPUT_GAMEPAD_LS_RIGHT_CONFIGDEF,
                                     XINPUT_GAMEPAD_RS_UP_CONFIGDEF, XINPUT_GAMEPAD_RS_DOWN_CONFIGDEF, XINPUT_GAMEPAD_RS_LEFT_CONFIGDEF, XINPUT_GAMEPAD_RS_RIGHT_CONFIGDEF };
        for (WORD d : dirs) if (AnalogValue(d) > 0.5f) return d;
        return 0;
    }
    BYTE KeyPressed()
    {
        const bool altGr = (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0;             // AltGr also reports the left Ctrl
        for (int vk = 0x08; vk < 0xFF; ++vk)
        {
            if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) continue;   // the left / right ones are named
            if (altGr && vk == VK_LCONTROL) continue;
            if (!(GetAsyncKeyState(vk) & 0x8000)) continue;
            if (KeyFromName(KeyName(BYTE(vk))) != vk) continue;                 // a key the file could not name: not bindable
            return BYTE(vk);
        }
        return 0;
    }

    DWORD capEnded = 0;                        // when the last capture ended
    void CaptureEnd()
    {
        capEnded = GetTickCount();
        capRow = -1;
        capArmed = false;
        if (capDone) *capDone = 0;
    }

    void CaptureTick()
    {
        if (capRow < 0) return;
        if (GetTickCount() - capStart > kCaptureTimeoutMs) { CaptureEnd(); return; }
        if (capArmed && bFocus && ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || (pad.wButtons & XINPUT_GAMEPAD_BACK))) { CaptureEnd(); return; }   // cancelled
        if (!capArmed)
        {
            if (!pad.wButtons && !PadInputDown() && !AnyKeyDown()) capArmed = true;
            return;
        }
        if (!bFocus) return;
        const int r = capRow;
        if (capCol == 0)
        {
            const WORD b = PadInputDown();
            if (!b) return;
            if (Rows()[r].axis && !(b >= XINPUT_GAMEPAD_LT_CONFIGDEF && b <= XINPUT_GAMEPAD_RS_RIGHT_CONFIGDEF)) return;   // an axis row takes a stick / trigger
            if (!Rows()[r].axis && Rows() != kMenu)
                for (int o = 0; o < RowCount(); ++o) if (o != r && !Rows()[o].axis && PadBind(o) == b) WritePad(o, 0);   // one input, one row (per page)
            WritePad(r, b);
        }
        else
        {
            const BYTE vk = KeyPressed();
            if (!vk) return;
            if (Rows() != kMenu)
                for (int o = 0; o < RowCount(); ++o) if (o != r && KeyBind(o) == vk) WriteKey(o, 0);
            WriteKey(r, vk);
        }
        LoadBindings();
        CaptureEnd();
    }

    // ---------------------------------------------------------------- install
    bool CallTo(uintptr_t at, uintptr_t target) { return *reinterpret_cast<const uint8_t*>(at) == 0xE8 && injector::GetBranchDestination(at).as_int() == target; }

    void Install()
    {
        static bool done = false;
        if (done) return;
        done = true;
        CIniReader ini(WSF_INI);
        // shared with Controller.ixx (its DirectInput path) and the Advanced page: read whichever path runs
        nButtonIcons = std::clamp(ini.ReadInteger("CONTROLLER", "ButtonIcons", 0), 0, 4);
        fStickDeadzone[0] = std::clamp(ini.ReadFloat("CONTROLLER", "LeftStickDeadzone", 10.0f), 0.0f, 90.0f);
        fStickDeadzone[1] = std::clamp(ini.ReadFloat("CONTROLLER", "RightStickDeadzone", 10.0f), 0.0f, 90.0f);
        if (ini.ReadInteger("CONTROLLER", "NativeInput", 1) == 0) { DiagNote("Input: built-in controller support off (INI)"); return; }
        if (GetModuleHandleA("NFSU_XtendedInput.asi"))
        {
            DiagNote("Input: built-in controller support off - NFSU_XtendedInput.asi is loaded and handles the pad (remove it to use the built-in one)");
            return;
        }

        // every site must still be the game's code
        std::string bad;
        auto need = [&](bool ok, const char* what) { if (!ok) bad += std::string(" ") + what; };
        need(Bytes(0x572120, { 0x8B, 0x44, 0x24, 0x0C, 0x8B, 0x4C, 0x24, 0x08 }) && Bytes(0x572133, { 0x8B, 0x2D, 0x70, 0xE7, 0x7F, 0x00 }) &&
             Bytes(0x572148, { 0xB8, 0x10, 0xDD, 0x7F, 0x00 }), "FindScannerConfig");
        need(CallTo(0x5D2C97, 0x5BF860), "read call 0x5D2C97");
        need(CallTo(0x57ED80, 0x579550), "InitJoystick call");
        need(Bytes(0x5C19D7, { 0xA0, 0x68, 0x07, 0x87, 0x00 }) && Bytes(0x5C20D4, { 0x5F, 0x5E, 0x5D, 0x5B }), "event generation");
        need(Bytes(0x5D04B3, { 0x53, 0x68, 0x00, 0xFA, 0x86, 0x00 }), "DirectInput enumeration");
        need(Bytes(0x5CFD7D, { 0x8B, 0x44, 0x24, 0x0C, 0x85, 0xC0 }), "joystick buffer");
        need(CallTo(0x5D2C83, 0x5CFA10), "wheel call");
        need(Bytes(0x5D25A1, { 0xC7, 0x44, 0x24, 0x44 }), "WndProc");
        need(Bytes(0x5D268C, { 0x75, 0x0E }), "cursor hiding");
        need(Bytes(0x50B4E9, { 0x68, 0x4F, 0x29, 0x6A, 0x6B }), "PC_CURSOR texture");
        need(Bytes(0x407750, { 0x8B, 0x4C, 0x24, 0x08, 0x81, 0xE9, 0x8F, 0x00, 0x00, 0x00 }), "steer handler");
        need(Bytes(0x571BD0, { 0x8B, 0x44, 0x24, 0x14, 0x8A, 0x80, 0xB8, 0x01, 0x00, 0x00 }), "live type scanner");
        if (!bad.empty())
        {
            DiagNote("Input: built-in controller support OFF - not the game's v1.2 code (another plugin?):%s", bad.c_str());
            return;
        }
        for (const char* dll : { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" })
            if (HMODULE m = LoadLibraryA(dll))
                if ((pXInputGetState = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState")))) break;
        if (!pXInputGetState) { DiagNote("Input: built-in controller support OFF - no XInput DLL"); return; }

        shiftThreshold = SHORT(std::clamp(ini.ReadFloat("CONTROLLER", "ShiftThreshold", 75.0f), 5.0f, 100.0f) / 100.0f * 0x7FFF);
        stickDigitalThreshold = SHORT(std::clamp(ini.ReadFloat("CONTROLLER", "StickButtonThreshold", 50.0f), 5.0f, 100.0f) / 100.0f * 0x7FFF);
        triggerThreshold = BYTE(std::clamp(ini.ReadFloat("CONTROLLER", "TriggerButtonThreshold", 12.0f), 1.0f, 100.0f) / 100.0f * 0xFF);
        keyboardMode = std::clamp(ini.ReadInteger("CONTROLLER", "KeyboardMode", 0), 0, 1);
        bConfineMouse = ini.ReadInteger("CONTROLLER", "ConfineMouse", 0) != 0;
        EnsureControlsFile();
        ReadReplayFlags();
        LoadBindings();

        injector::MakeJMP(0x572120, FindScannerConfig, true);                 // replacement scanner configs
        injector::MakeCALL(0x5D2C97, ReadControllerData, true);               // XInput + keyboard instead of the DirectInput read
        injector::MakeCALL(0x57ED80, InitJoystickHook, true);
        injector::MakeJMP(0x5C19D7, 0x5C20D4, true);                          // no DirectInput event generation
        injector::MakeJMP(0x5D04B3, 0x5D04C8, true);                          // no DirectInput device enumeration (keyboard included)
        injector::MakeJMP(0x5CFD7D, 0x5CFFDE, true);                          // no DirectInput joystick buffer
        injector::MakeNOP(0x5D2C83, 5, true);                                 // no wheel
        GameWndProc = *reinterpret_cast<WNDPROC*>(0x5D25A5);
        injector::WriteMemory<uintptr_t>(0x5D25A5, reinterpret_cast<uintptr_t>(&WndProc), true);
        injector::WriteMemory<uint8_t>(0x5D268C, 0xEB, true);                 // the Windows cursor is not hidden
        injector::WriteMemory<uint32_t>(0x50B4EA, 0, true);                   // no PC_CURSOR sprite (no second cursor)
        const bool feMouse = CallTo(0x581475, 0x4022C0);                      // the main loop's second empty call
        if (feMouse) injector::MakeCALL(0x581475, UpdateFECursorPos, true);
        bActive = true;
        bNativeInput = true;
        DiagNote("Input: built-in controller support on (Xbox pad via XInput + keyboard, bindings NFSU2UltimateFix.Controls.ini, dead zones %.0f / %.0f %%)%s",
                 fStickDeadzone[0], fStickDeadzone[1], feMouse ? "" : " - front-end mouse NOT set (0x581475 taken by another plugin)");
    }
}

bool InputNativeActive() { return IN::bActive; }
uint8_t InputKeyByName(const char* name) { return name && *name ? IN::KeyFromName(name) : 0; }
uint16_t InputPadButtonByName(const char* name) { return name && *name ? uint16_t(ConvertXInputNameToBitmask(name)) : 0; }
int InputRowCount() { return IN::RowCount(); }
uint32_t InputRowName(int row) { return (row >= 0 && row < IN::RowCount()) ? IN::Rows()[row].name : 0; }
const char* InputRowLabel(int row) { return (row >= 0 && row < IN::RowCount()) ? IN::Rows()[row].label : ""; }
int InputPageCount() { return int(std::size(IN::kPages)); }
int InputPage() { return IN::page; }
void InputSetPage(int p) { IN::page = (p % InputPageCount() + InputPageCount()) % InputPageCount(); IN::capRow = -1; }
const char* InputPageName() { return IN::kPages[IN::page].name; }
std::string InputBindingText(int row, int col)
{
    if (row < 0 || row >= IN::RowCount()) return "";
    if (col == 0)
    {
        const WORD b = IN::PadBind(row);
        return b ? ConvertBitmaskToControlString(nButtonIcons == 2 || ((nButtonIcons == 0 || nButtonIcons == 4) && bPadIsPlayStation) ? 1 : 0, b) : "";
    }
    const BYTE vk = IN::KeyBind(row);
    return vk ? ControlsTextsPC[vk] : "";
}
void InputCaptureStart(int row, int col) { if (row >= 0 && row < IN::RowCount() && !(col == 1 && IN::Rows()[row].axis)) { IN::capRow = row; IN::capCol = col; IN::capArmed = false; IN::capStart = GetTickCount(); } }
bool InputCaptureActive(int row, int col) { return IN::capRow == row && IN::capCol == col; }
void InputCaptureSetDoneFlag(int* flag) { IN::capDone = flag; }
std::string InputMenuActionText(int action, int mode)
{
    static const unsigned kEvents[] = { JOY_EVENT_FENG_SELECT, JOY_EVENT_FENG_CANCEL, JOY_EVENT_FENG_BUTTON0, JOY_EVENT_FENG_BUTTON1, JOY_EVENT_FENG_QUIT };
    if (!IN::bActive || action < 0 || action >= int(std::size(kEvents))) return "";
    const IN::ScannerConfig& c = IN::configs[kEvents[action]];
    if (mode == 3) return c.keycode ? std::string("[") + ControlsTextsPC[c.keycode] + "]" : "";
    return c.Bind ? ConvertBitmaskToControlString(mode == 2 ? 1 : 0, c.Bind) : "";
}
void InputResetBindings()
{
    // the default file back, then read again
    wchar_t path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&InputResetBindings), &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    const std::filesystem::path p = std::filesystem::path(path).parent_path() / L"NFSU2UltimateFix.Controls.ini";
    std::error_code ec;
    std::filesystem::remove(p, ec);
    IN::EnsureControlsFile();
    IN::LoadBindings();
}
bool InputClearBinding(int row, int col)
{
    if (row < 0 || row >= IN::RowCount() || IN::Rows() == IN::kMenu || IN::CaptureRunning()) return false;
    if (GetTickCount() - IN::capEnded < 300) return false;   // X / C just captured as a binding: the same press must not clear it
    if (col == 0) IN::WritePad(row, 0);
    else if (!IN::Rows()[row].axis) IN::WriteKey(row, 0);
    else return false;
    IN::LoadBindings();
    return true;
}
void InputInstall() { IN::Install(); }
const XINPUT_GAMEPAD& InputPad() { return IN::pad; }
bool InputPadConnected() { return IN::padConnected; }

class Input
{
public:
    Input()
    {
        WFP::onInitEvent() += []() { IN::Install(); };
    }
} Input;
