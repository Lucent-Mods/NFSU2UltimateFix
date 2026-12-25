module;

#include <stdafx.h>
#include "usercall.hpp"
#define DIRECTINPUT_VERSION 0x0700
#include <dinput.h>
#include <unordered_map>

export module Controller;

import ComVars;
import Diagnostics;
import Input;

// RenderCursor 0x50B460: the game's cursor sprite is not drawn while the mouse steers the camera.
SafetyHookInline shRenderCursor = {};
void __cdecl sub_50B460(int x, int y)
{
    if (!bHideCursorForMouseLook)
        return shRenderCursor.unsafe_ccall(x, y);
}


class Controller
{
public:
    Controller()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            // [CONTROLLER] ButtonIcons picks the button names the menus show (it replaces ImproveGamepadSupport).
            //   0 = follow the device used last (pad: Xbox or PlayStation names, keyboard / mouse: keys)
            //   1 = Xbox, 2 = PlayStation, 3 = keyboard
            //   4 = off: the menu help texts stay as in the original game, the controls page names follow the device
            // The pad itself is read by Input.ixx (or XtendedInput).
            // nButtonIcons and fStickDeadzone live in ComVars; the Advanced page changes them at run time.
            static auto IconMode = []() { return (nButtonIcons && nButtonIcons != 4) ? nButtonIcons : (bLastInputWasPad ? (bPadIsPlayStation ? 2 : 1) : 3); };

            // Menu help texts ("Continue" -> "`XB_A` Continue"; ButtonIcons.ixx draws the token as the button icon).
            auto pHelpBar = hook::pattern("E8 ? ? ? ? 8B 4E 10 85 C9 74 ? 50 51 E8");
            auto pLocalized = hook::pattern("8B 0D ? ? ? ? 85 C9 50 74 12 8B 44"); //0x51257D
            PatternCheck menuTexts("Controller menu button texts");
            menuTexts.Need(pHelpBar, "help bar text"); menuTexts.Need(pLocalized, "GetLocalizedWideString");
            if (menuTexts.Report())
            {
                const char* MenuTexts[] = { "Quit Game", "Continue", "Back", "Reset Keys To Default", "Activate GPS", "Deactivate GPS", "Install Package", "Install Part", "Install Paint", "Install Decal", "Reset To Default", "Delete Tuned Car", "Logoff", "Cancel Changes", "Customize", "Host LAN Server", "Read Message", "Delete", "Test N2O Purge", "Accept", "Reset to default", "Select", "Open/Close Doors", "Open/Close Hood" }; // "Tip",
                const char* MenuTextsPC[] = { "[Q] Quit Game", "[Enter] Continue", "[Esc] Back", "[P] Reset Keys To Default", "[C] Activate GPS", "[C] Deactivate GPS", "[Enter] Install Package", "[Enter] Install Part", "[Enter] Install Paint", "[Enter] Install Decal", "[C] Reset To Default", "[C] Delete Tuned Car", "[Esc] Logoff", "[C] Cancel Changes", "[C] Customize", "[C] Host LAN Server", "[Enter] Read Message", "[C] Delete", "[C] Test N2O Purge", "[Enter] Accept", "[C] Reset to default", "[Enter] Select", "[C] Open/Close Doors", "[C] Open/Close Hood" };
                const char* MenuTextsXBOX[] = { "`XB_VIEW` Quit Game", "`XB_A` Continue", "`XB_B` Back", "`XB_Y` Reset Keys To Default", "`XB_X` Activate GPS", "`XB_X` Deactivate GPS", "`XB_A` Install Package", "`XB_A` Install Part", "`XB_A` Install Paint", "`XB_A` Install Decal", "`XB_X` Reset To Default", "`XB_X` Delete Tuned Car", "`XB_B` Logoff", "`XB_X` Cancel Changes", "`XB_X` Customize", "`XB_X` Host LAN Server", "`XB_A` Read Message", "`XB_X` Delete", "`XB_X` Test N2O Purge", "`XB_A` Accept", "`XB_X` Reset to default", "`XB_A` Select", "`XB_X` Open/Close Doors", "`XB_X` Open/Close Hood" };
                const char* MenuTextsPS[] = { "`PS_SHARE` Quit Game", "`PS_CROSS` Continue", "`PS_CIRCLE` Back", "`PS_TRIANGLE` Reset Keys To Default", "`PS_SQUARE` Activate GPS", "`PS_SQUARE` Deactivate GPS", "`PS_CROSS` Install Package", "`PS_CROSS` Install Part", "`PS_CROSS` Install Paint", "`PS_CROSS` Install Decal", "`PS_SQUARE` Reset To Default", "`PS_SQUARE` Delete Tuned Car", "`PS_CIRCLE` Logoff", "`PS_SQUARE` Cancel Changes", "`PS_SQUARE` Customize", "`PS_SQUARE` Host LAN Server", "`PS_CROSS` Read Message", "`PS_SQUARE` Delete", "`PS_SQUARE` Test N2O Purge", "`PS_CROSS` Accept", "`PS_SQUARE` Reset to default", "`PS_CROSS` Select", "`PS_SQUARE` Open/Close Doors", "`PS_SQUARE` Open/Close Hood" };

                // The menu action behind each text (Input.ixx): 0 select, 1 back, 2 button 1, 3 button 2, 4 quit.
                // With the built-in input the button or key comes from the current bindings; the tables above are the
                // defaults, used with XtendedInput or the game's own input.
                static const int MenuAction[] = { 4, 0, 1, 2, 3, 3, 0, 0, 0, 0, 3, 3, 1, 3, 3, 3, 0, 3, 3, 0, 3, 0, 3, 3 };
                static_assert(std::size(MenuAction) == std::size(MenuTexts));
                static std::vector<std::string> vMenuStrings(MenuTexts, std::end(MenuTexts));
                static std::vector<std::string> vMenuStringsPC(MenuTextsPC, std::end(MenuTextsPC));
                static std::vector<std::string> vMenuStringsXBOX(MenuTextsXBOX, std::end(MenuTextsXBOX));
                static std::vector<std::string> vMenuStringsPS(MenuTextsPS, std::end(MenuTextsPS));

                // Only the help bar's own strings get a button. The same words are also menu entries ("Customize")
                // or dialog titles ("Quit Game" uses the help bar's own text id), which stay plain.
                // The help bar (0x54E6E0) gives each of its strings the text id of its button (0x52D330).
                // Each string is remembered with that id.
                static std::unordered_map<const void*, uint32_t> helpBarStrings;
                static auto HelpBarText = safetyhook::create_mid(pHelpBar.get_first(12), [](SafetyHookContext& regs)
                {
                    helpBarStrings[reinterpret_cast<const void*>(regs.ecx)] = regs.eax;   // FEngSetLanguageHash(string, id)
                });

                // GetLocalizedWideString 0x512570, after the text was found. Both callers (cFEngRender::RenderString and the
                // string size 0x51D170) keep the FEString in esi, and the text id is the third argument.
                auto& pattern = pLocalized;
                static auto dword_8383DC = *pattern.count(1).get(0).get<uint32_t*>(2);
                struct MenuText
                {
                    void operator()(injector::reg_pack& regs)
                    {
                        regs.ecx = *dword_8383DC;   // the replaced mov ecx, [0x8383DC]

                        const auto hb = helpBarStrings.find(reinterpret_cast<const void*>(regs.esi));
                        if (hb == helpBarStrings.end() || hb->second != *reinterpret_cast<const uint32_t*>(regs.esp + 0xC))
                            return;

                        auto pszStr = (char*)regs.eax;
                        auto it = std::find(vMenuStrings.begin(), vMenuStrings.end(), pszStr);
                        auto i = std::distance(vMenuStrings.begin(), it);

                        if (it != vMenuStrings.end() && nButtonIcons != 4)
                        {
                            const int mode = IconMode();
                            static std::string bound;   // the game copies it to its wide buffer at once
                            bound = InputMenuActionText(MenuAction[i], mode);
                            if (!bound.empty())
                                regs.eax = (uint32_t)(bound += " " + vMenuStrings[i]).c_str();
                            else
                                regs.eax = (uint32_t)(mode == 1 ? vMenuStringsXBOX[i] : mode == 2 ? vMenuStringsPS[i] : vMenuStringsPC[i]).c_str();
                        }
                    }
                }; injector::MakeInline<MenuText>(pattern.get_first(0), pattern.get_first(6));
            }

            const wchar_t* ControlsTexts[] = { L" 2", L" 3", L" 4", L" 5", L" 6", L" 7", L" 8", L" 9", L" 10", L" 1", L" Up", L" Down", L" Left", L" Right", L"X Rotation", L"Y Rotation", L"X Axis", L"Y Axis", L"Z Axis", L"Hat Switch" };
            const wchar_t* ControlsTextsXBOX[] = { L"`XB_B`", L"`XB_X`", L"`XB_Y`", L"`XB_LB`", L"`XB_RB`", L"`XB_VIEW`", L"`XB_MENU`", L"`XB_L3`", L"`XB_R3`", L"`XB_A`", L"`XB_DUP`", L"`XB_DDOWN`", L"`XB_DLEFT`", L"`XB_DRIGHT`", L"`XB_RS` Left/Right", L"`XB_RS` Up/Down", L"`XB_LS` Left/Right", L"`XB_LS` Up/Down", L"`XB_LT` / `XB_RT`", L"`XB_DPAD`" };
            const wchar_t* ControlsTextsPS[] = { L"`PS_CIRCLE`", L"`PS_SQUARE`", L"`PS_TRIANGLE`", L"`PS_L1`", L"`PS_R1`", L"`PS_SHARE`", L"`PS_OPTIONS`", L"`PS_L3`", L"`PS_R3`", L"`PS_CROSS`", L"`PS_DUP`", L"`PS_DDOWN`", L"`PS_DLEFT`", L"`PS_DRIGHT`", L"`PS_RS` Left/Right", L"`PS_RS` Up/Down", L"`PS_LS` Left/Right", L"`PS_LS` Up/Down", L"`PS_L2` / `PS_R2`", L"`PS_DPAD`" };

            static std::vector<std::wstring> Texts(ControlsTexts, std::end(ControlsTexts));
            static std::vector<std::wstring> TextsXBOX(ControlsTextsXBOX, std::end(ControlsTextsXBOX));
            static std::vector<std::wstring> TextsPS(ControlsTextsPS, std::end(ControlsTextsPS));

            auto pattern = hook::pattern("66 83 7C 24 08 00 5F 74 13 8D 4C 24 04 51"); //0x4ACF01
            PatternCheck controlsPage("Controller controls page names");
            controlsPage.Need(pattern, "controls page button text");
            if (controlsPage.Report())
            {
                injector::WriteMemory<uint8_t>(pattern.count(1).get(0).get<uint32_t>(0), 0x5F, true); //pop     edi
                static auto dword_4ACF1D = pattern.count(1).get(0).get<uint32_t>(28);
                struct Buttons
                {
                    void operator()(injector::reg_pack& regs)
                    {
                        auto pszStr = (wchar_t*)(regs.esp + 0x4);
                        if (wcslen(pszStr))
                        {
                            if (IconMode() != 3)   // the game's controls page: DirectInput button names as Xbox / PlayStation names
                            {
                                auto it = std::find_if(Texts.begin(), Texts.end(), [&](const std::wstring& str) { return wcsstr(pszStr, str.c_str()) != nullptr; });
                                auto i = std::distance(Texts.begin(), it);

                                if (it != Texts.end())
                                {
                                    const std::wstring& text = (IconMode() != 2) ? TextsXBOX[i] : TextsPS[i];
                                    // the game's stack buffer: MultiByteToWideChar(..., cchWideChar 0x17) in 0x4ACF40
                                    constexpr size_t kGameBufferChars = 23;
                                    wcscpy_s(pszStr, kGameBufferChars, text.c_str());
                                }
                            }
                        }
                        else
                            *(uintptr_t*)(regs.esp - 4) = (uintptr_t)dword_4ACF1D;
                    }
                }; injector::MakeInline<Buttons>(pattern.get_first(1), pattern.get_first(9));
            }

            {
                auto pJoyStates = hook::pattern("8D 95 ? ? ? ? 8D 3C 28 8B");
                auto pattern = hook::pattern("8B F0 85 F6 7D ? 53 68 ? ? ? ? E8 ? ? ? ? 83 C4 ? 81 FE");
                PatternCheck padState("Controller pad input");
                padState.Need(pJoyStates, "joystick states"); padState.Need(pattern, "joystick read");
                if (padState.Report())
                {
                    static auto dword_86FFC0 = *pJoyStates.get_first<int32_t*>(2);

                    static auto JoyStateHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
                    {
                        DIJOYSTATE* state = (DIJOYSTATE*)(reinterpret_cast<uint8_t*>(dword_86FFC0) + regs.ebp);   // ebp = slot * 0x110 bytes

                        // [ -10000 | 10000 ]

                        // The stick dead zones are meant for gamepads. A wheel keeps its small turns around the centre.
                        // A wheel is a device of DirectInput 8 type DRIVING (device of slot ebx at 0x86FFB4).
                        // The type is read once per device.
                        static void* devices[8] = {};
                        static bool wheels[8] = {};
                        bool wheel = false;
                        if (regs.ebx < 8)
                        {
                            void* dev = *reinterpret_cast<void**>(0x86FFB4 + regs.ebx * 4);
                            if (dev && dev != devices[regs.ebx])
                            {
                                DIDEVCAPS caps = { sizeof(DIDEVCAPS) };
                                auto getCaps = reinterpret_cast<HRESULT(__stdcall*)(void*, DIDEVCAPS*)>((*reinterpret_cast<void***>(dev))[3]);
                                constexpr DWORD kDI8DevTypeDriving = 0x16;   // DI8DEVTYPE_DRIVING (dinput.h is included as version 7)
                                wheels[regs.ebx] = SUCCEEDED(getCaps(dev, &caps)) && (caps.dwDevType & 0xFF) == kDI8DevTypeDriving;
                                devices[regs.ebx] = dev;
                            }
                            wheel = dev && wheels[regs.ebx];
                        }

                        // The dead zones still decide whether the device was used, so a resting wheel's jitter is not input.
                        int32_t nLeftStickDeadzone = static_cast<int32_t>(fStickDeadzone[0] * 100.0f);
                        int32_t nRightStickDeadzone = static_cast<int32_t>(fStickDeadzone[1] * 100.0f);

                        if (!wheel)
                        {
                            state->lX = (std::abs(state->lX) <= nLeftStickDeadzone) ? 0 : state->lX;
                            state->lY = (std::abs(state->lY) <= nLeftStickDeadzone) ? 0 : state->lY;

                            state->lRx = (std::abs(state->lRx) <= nRightStickDeadzone) ? 0 : state->lRx;
                            state->lRy = (std::abs(state->lRy) <= nRightStickDeadzone) ? 0 : state->lRy;
                        }

                        g_RightStick.RawX = state->lRx;
                        g_RightStick.RawY = state->lRy;

                        double rx = (double)state->lRx / 10000.0;
                        g_RightStick.X = (float)rx;

                        double ry = (double)state->lRy / 10000.0;
                        g_RightStick.Y = (float)ry;

                        bool hasInput = false;

                        // Any button pressed?
                        for (int i = 0; i < 32; ++i)
                        {
                            if (state->rgbButtons[i] & 0x80)   // button down
                            {
                                hasInput = true;
                                break;
                            }
                        }

                        // Any axis moved outside deadzone?
                        if (!hasInput)
                        {
                            if (std::abs(state->lX) > nLeftStickDeadzone ||
                                std::abs(state->lY) > nLeftStickDeadzone ||
                                std::abs(state->lRx) > nRightStickDeadzone ||
                                std::abs(state->lRy) > nRightStickDeadzone ||
                                state->lZ != 0 || state->lRz != 0)   // triggers / other axes
                            {
                                hasInput = true;
                            }
                        }

                        if (hasInput)
                            bLastInputWasPad = true;
                    });
                }

                pattern = hook::pattern("E8 ? ? ? ? 8B 54 24 ? 8A 4E");
                PatternCheck mouseState("Controller mouse input");
                mouseState.Need(pattern, "mouse state read");
                if (mouseState.Report())
                {
                    static auto MouseStateHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
                    {
                        if (hWnd != GetForegroundWindow())
                            return;

                        MouseData* state = (MouseData*)(regs.esp + 0x8);
                        g_Mouse.DeltaX = state->DeltaX;
                        g_Mouse.DeltaY = state->DeltaY;
                        g_Mouse.Wheel = state->Wheel;

                        if (state->DeltaX != 0 || state->DeltaY != 0 || state->Wheel != 0)
                            bLastInputWasPad = false;
                    });
                }

                pattern = hook::pattern("85 C0 7D ? 3D ? ? ? ? 74 ? 3D ? ? ? ? 0F 85 ? ? ? ? A1 ? ? ? ? ? ? 50 FF 52 ? 5F 5E 5D 5B 8B E5 5D C3 A0");
                PatternCheck keyState("Controller keyboard input");
                keyState.Need(pattern, "keyboard state read");
                if (keyState.Report())
                {
                    static auto KeyboardStateHook = safetyhook::create_mid(pattern.get_first(0), [](SafetyHookContext& regs)
                    {
                        int keyMaskLow = *(int*)(regs.esi + 8);
                        int keyMaskHigh = *(int*)(regs.esi + 12);

                        if (keyMaskLow != -1 || keyMaskHigh != -1)
                        {
                            bLastInputWasPad = false;
                        }
                    });
                }

                pattern = hook::pattern("55 8B EC 83 E4 ? 81 EC ? ? ? ? A1 ? ? ? ? 53 8B 5D ? 56 57");
                PatternCheck cursor("Controller cursor in mouse look");
                cursor.Need(pattern, "RenderCursor");
                if (cursor.Report())
                    shRenderCursor = safetyhook::create_inline(pattern.get_first(), sub_50B460);
            }
        };
    }
} Controller;