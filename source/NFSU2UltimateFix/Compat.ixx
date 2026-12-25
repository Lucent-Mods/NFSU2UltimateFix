module;

#include <stdafx.h>

export module Compat;

import ComVars;
import Comfort;
import Diagnostics;
import Input;

export namespace XtendedInput
{
    HMODULE mhXtendedInput = NULL;
    float(__cdecl* SetFEScale)(float val) = nullptr;
    bool(__cdecl* GetUseWin32Cursor)() = nullptr;
    bool bLookedForXInput = false;
    bool bFoundXInput = false;
}

namespace XtendedInputCompat
{
    struct XI_GAMEPAD
    {
        WORD  wButtons;
        BYTE  bLeftTrigger;
        BYTE  bRightTrigger;
        SHORT sThumbLX;
        SHORT sThumbLY;
        SHORT sThumbRX;
        SHORT sThumbRY;
    };
    struct XI_STATE
    {
        DWORD      dwPacketNumber;
        XI_GAMEPAD Gamepad;
    };

    typedef DWORD(WINAPI* PFN_XInputGetState)(DWORD dwUserIndex, XI_STATE* pState);

    HMODULE            hXInputLib = nullptr;
    PFN_XInputGetState pfnXInputGetState = nullptr;
    bool               bActive = false;
    bool               bPadConnected = false;
    DWORD              nextPollMs = GetTickCount();   // a missing pad is asked again only every second (XInput is slow then)

    // Mouse delta tracking
    POINT ptLastCursor = {};
    bool  bFirstFrame = true;
    int   nWheelAccum = 0;

    void Init()
    {
        const char* xinputDlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
        for (auto dll : xinputDlls)
        {
            hXInputLib = LoadLibraryA(dll);
            if (hXInputLib) break;
        }

        if (hXInputLib)
            pfnXInputGetState = reinterpret_cast<PFN_XInputGetState>(
                GetProcAddress(hXInputLib, "XInputGetState"));

        bActive = (pfnXInputGetState != nullptr);
    }

    void Update()
    {
        if (hWnd != GetForegroundWindow())
            return;

        // --- Right stick via XInput (port 0) ---
        XI_STATE state = {};
        const DWORD now = GetTickCount();
        const bool ask = bActive && (bPadConnected || int32_t(now - nextPollMs) >= 0);
        bPadConnected = ask && pfnXInputGetState(0, &state) == 0 /*ERROR_SUCCESS*/;
        if (ask && !bPadConnected) nextPollMs = now + 1000;
        if (bPadConnected)
        {
            // Convert XInput signed (-32768..32767) to DInput unsigned (0..65535)
            // DInput Y axis is inverted (down = higher value), XInput Y up = positive
            g_RightStick.RawX = (int)state.Gamepad.sThumbRX + 32768;
            g_RightStick.RawY = -(int)state.Gamepad.sThumbRY + 32768;

            // Normalise to -1..1 matching the DInput hook convention
            double rx = (double)state.Gamepad.sThumbRX / 32767.5;
            double ry = -(double)state.Gamepad.sThumbRY / 32767.5;

            const double dz = fStickDeadzone[1] / 200.0;   // read every frame: the Advanced page can change it
            if (std::abs(rx) <= dz) rx = 0.0;
            if (std::abs(ry) <= dz) ry = 0.0;

            g_RightStick.X = (float)rx;
            g_RightStick.Y = (float)ry;
        }

        POINT ptCurrent;
        GetCursorPos(&ptCurrent);

        if (!bFirstFrame)
        {
            g_Mouse.DeltaX = ptCurrent.x - ptLastCursor.x;
            g_Mouse.DeltaY = ptCurrent.y - ptLastCursor.y;
        }
        else
        {
            g_Mouse.DeltaX = 0;
            g_Mouse.DeltaY = 0;
            bFirstFrame = false;
        }

        if (bHideCursorForMouseLook)
        {
            RECT rect; GetWindowRect(hWnd, &rect);
            int cx = (rect.left + rect.right) / 2;
            int cy = (rect.top + rect.bottom) / 2;
            SetCursorPos(cx, cy);
            ptLastCursor = { cx, cy };
        }
        else
        {
            ptLastCursor = ptCurrent;
        }

        g_Mouse.Wheel = nWheelAccum;
        nWheelAccum = 0;
    }

    HCURSOR WINAPI SetCursor_Hook(HCURSOR hCursor)
    {
        if (bHideCursorForMouseLook)
            return SetCursor(nullptr);
        return SetCursor(hCursor);
    }
}

void Init()
{
    if (!bNativeInput)
    {
        XtendedInput::mhXtendedInput = GetModuleHandleA("NFSU_XtendedInput.asi");
        XtendedInput::SetFEScale = reinterpret_cast<decltype(XtendedInput::SetFEScale)>(GetProcAddress(XtendedInput::mhXtendedInput, "SetFEScale"));
        XtendedInput::GetUseWin32Cursor = reinterpret_cast<decltype(XtendedInput::GetUseWin32Cursor)>(GetProcAddress(XtendedInput::mhXtendedInput, "GetUseWin32Cursor"));
        XtendedInput::bFoundXInput = (XtendedInput::SetFEScale != nullptr) && (XtendedInput::GetUseWin32Cursor != nullptr);

        XtendedInputCompat::Init();
    }

    // Mouse deltas every frame, plus the right stick when XtendedInput is used.
    // The built-in input (Input.ixx) sets the right stick itself.
    WFP::onGameProcessEvent() += []()
    {
        XtendedInputCompat::Update();
    };

    if (!bNativeInput)
        IATHook::Replace(XtendedInput::mhXtendedInput, "USER32.DLL",
            std::forward_as_tuple("SetCursor", XtendedInputCompat::SetCursor_Hook)
        );

    auto pattern = hook::pattern("85 C0 74 ? 8D 44 24 ? 50 FF 15");
    PatternCheck chk("Compat cursor counter");
    chk.Need(pattern, "ShowCursor call");
    if (!chk.Report()) return;
    static auto ShowCursorHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        // The ShowCursor counter is pinned to exactly -1 or 0.
        // Without this it climbs by one per message and the cursor stays visible over races in exclusive fullscreen.
        // The cursor is also hidden while racing (Comfort.ixx HideCursorInRace).
        if ((bHideCursorForMouseLook && !GameFlowManager::IsPaused()) || ComfortInRace())
        {
            int c = WindowedModeWrapper::ShowCursor_Hook(FALSE);
            if (WindowedModeWrapper::s_cursorOnNcArea) return;                      // over a window border: the arrow stays
            while (c > -1) c = ShowCursor(FALSE);
            while (c < -1) c = ShowCursor(TRUE);
        }
        else
        {
            int c = ShowCursor(TRUE);
            while (c > 0) c = ShowCursor(FALSE);
            while (c < 0) c = ShowCursor(TRUE);
        }
    });
}

class Compat
{
public:
    Compat()
    {
        WFP::onInitEvent() += []()
        {
            // The built-in controller support (Input.ixx) disables the game's DirectInput mouse read, as XtendedInput does.
            // Both paths therefore share the same cursor and mouse handling.
            InputInstall();                    // runs once, whichever module asks first
            if (bNativeInput) Init();
            else CallbackHandler::RegisterCallback(L"NFSU_XtendedInput.asi", Init);
        };
    }
} Compat;