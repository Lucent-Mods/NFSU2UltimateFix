module;

#include <stdafx.h>
#include <string>

export module ControlsMenu;

import ComVars;
import Diagnostics;
import Input;

// Controls page for the built-in controller support (Input.ixx)
// Options > Controller, UI_Options_PC_Controller.fng, OptionsControllerScreen.
// A binding is set by pressing a button or key and saved at once in NFSU2UltimateFix.Controls.ini.
// The vanilla page binds DirectInput actions. With the built-in support those devices do not exist,
// so the vanilla page would wait forever for a key.
//
//  1. Rows
//     - The screen's ctor calls its keyboard row builder (call 0x4ECFFB -> 0x4DBA50).
//     - The fix builds the same 18 rows with the game's labels, using its own widgets: column 0 = pad, column 1 = keyboard.
//  2. Capture
//     - A row's Act starts Input.ixx's capture and sets the flag the page waits on (device 0 +0x33C, 0x874F7C).
//     - The game's own wait (pulse, input lock, redraw once the flag is 0 again) does the rest. Esc / Back cancel.
//  3. NotificationMessage (vtable copy of 0x797DE4, slot 2)
//     - "Reset Keys To Default" (0xEFEDCBA0) writes the default bindings.
//     - PAD_BUTTON1 (X, keyboard C by default; the package forwards it, the game ignores it) clears the binding in focus.
//       Not on the menu page, so the menus can always be reached.
//     - The device-change rebuild (0xAF0BBD92) is dropped, since there are no DirectInput devices.
//     - Left / right on the head line (no row in focus, the former device selector) turns the page: driving, more, menus.
//       The rows are rebuilt the way a device change did it (0x4CB7C0 tear down, rows, 0x4DEE90).
//  4. Arrows
//     - The selector's arrows ([+0xDC] left, [+0xE0] right) are shown on every page.
//       The game shows them only with more than one DirectInput device.
//     - A mouse click on an arrow (0x4ED234 / 0x4ED266, normally the device change 0x4ACAA0) turns the page instead.
//  5. Back returns to the Controller options page (OptionsMenu.ixx), which opens this page.
//  6. All of this only applies while the built-in support runs. Without it the page stays the game's.

namespace CM
{
    // v1.2, every site checked before use
    constexpr uintptr_t kCreateRec = 0x7F7E58, kCreate = 0x4F92E0, kRowsCall = 0x4ECFFB, kRowsFn = 0x4DBA50, kNotify = 0x4F9340;
    constexpr uintptr_t kMalloc = 0x575620, kButtonCtor = 0x51DFC0, kNameCtor = 0x51E090, kAddRow = 0x4CB4B0;
    constexpr uintptr_t kSetLanguageHash = 0x50C900, kPrintf = 0x537BE0, kFindString = 0x537A10;
    constexpr uintptr_t kDataVtbl = 0x7926E8, kNameVtbl = 0x7930E8, kScreenVtbl = 0x797DE4;
    constexpr uintptr_t kTearDown = 0x4CB7C0, kAfterRows = 0x4DEE90, kRedraw = 0x4CB910;
    constexpr uintptr_t kRowString = 0x4ACCA0;   // thiscall(screen, name): the package's string "<name><+0x134>"
    constexpr uintptr_t kHashUpper = 0x505450, kFindObject = 0x5379C0, kSetInvisible = 0x50CA00, kSetVisible = 0x50CA50;
    constexpr uintptr_t kDeviceChange = 0x4ACAA0, kArrowClickL = 0x4ED234, kArrowClickR = 0x4ED266, kRunScript = 0x51CF70;
    constexpr uintptr_t kArrowScript = 0x78F568;                 // the script the game plays on an arrow when it turns
    int* const pWaitFlag = reinterpret_cast<int*>(0x874F7C);   // device 0 +0x33C: the page waits while it is not 0

    constexpr uint32_t MSG_RESET_YES = 0xEFEDCBA0, MSG_DEVICE_CHANGED = 0xAF0BBD92, MSG_REDRAW = 0x92B703B5;
    constexpr uint32_t PAD_LEFT = 0x9120409E, PAD_RIGHT = 0xB5971BF1, PAD_BUTTON1 = 0xC519BFC0;
    constexpr uint32_t STR_HEADER0 = 0x666593C4, STR_HEADER1 = 0x59ABA1E8;

    void* dataVtbl[16];
    void* nameVtbl[16];
    void* screenVtbl[4];
    uintptr_t origCreate = 0;

    void* GameMalloc(size_t n) { return reinterpret_cast<void*(__cdecl*)(size_t)>(kMalloc)(n); }
    void* Field(void* w, int off) { return *reinterpret_cast<void**>(static_cast<uint8_t*>(w) + off); }
    int& At(void* w, int off) { return *reinterpret_cast<int*>(static_cast<uint8_t*>(w) + off); }
    template <class... A> void Printf(void* str, const char* fmt, A... a) { reinterpret_cast<void(__cdecl*)(void*, const char*, ...)>(kPrintf)(str, fmt, a...); }
    void VCall(void* w, int slot) { reinterpret_cast<void(__thiscall*)(void*)>((*reinterpret_cast<void***>(w))[slot])(w); }

    // Custom widgets: the game's 0x38 bytes plus row (+0x38) and column (+0x3C).
    void __fastcall DataDraw(void* w, void*)
    {
        const int row = At(w, 0x38), col = At(w, 0x3C);
        if (InputCaptureActive(row, col)) { Printf(Field(w, 0x2C), "%s", "..."); return; }
        const std::string s = InputBindingText(row, col);
        Printf(Field(w, 0x2C), "%s", s.empty() ? "---" : s.c_str());
    }
    void __fastcall DataAct(void* w, void*, const char*, uint32_t)    // PAD_ACCEPT or a mouse click: capture
    {
        InputCaptureStart(At(w, 0x38), At(w, 0x3C));
        if (InputCaptureActive(At(w, 0x38), At(w, 0x3C))) *pWaitFlag = 1;   // not for a row without this column (axis rows have no key)
        VCall(w, 3);
    }
    void __fastcall NameDraw(void* w, void*)
    {
        const int row = At(w, 0x38);
        if (const uint32_t h = InputRowName(row)) reinterpret_cast<void(__cdecl*)(void*, uint32_t)>(kSetLanguageHash)(Field(w, 0x2C), h);
        else Printf(Field(w, 0x2C), "%s", InputRowLabel(row));      // rows the vanilla page does not have: English
    }

    // replaces the keyboard row builder (thiscall on the screen)
    void __fastcall BuildRows(uint8_t* scr, void*)
    {
        if (void* head = *reinterpret_cast<void**>(scr + 0xE4)) Printf(head, "%s", InputPageName());   // between the arrows: the page
        for (int r = 0; r < InputRowCount(); ++r)
        {
            void* w[2] = {};
            for (int c = 0; c < 2; ++c)
            {
                if (!(w[c] = GameMalloc(0x40))) return;
                // the column's template position: +0x11C column 0, +0x124 column 1 (as the vanilla builder)
                reinterpret_cast<void(__thiscall*)(void*, void*, void*, int)>(kButtonCtor)(w[c], scr + (c ? 0x124 : 0x11C), scr + 0x114, 1);
                *reinterpret_cast<void***>(w[c]) = dataVtbl;
                At(w[c], 0x38) = r; At(w[c], 0x3C) = c;
            }
            void* name = GameMalloc(0x3C);
            if (!name) return;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*)>(kNameCtor)(name, scr + 0xFC, scr + 0x10C);
            *reinterpret_cast<void***>(name) = nameVtbl;
            At(name, 0x38) = r;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*)>(kAddRow)(scr, name, w[0], w[1]);
        }
        // The package has fixed row objects ("<name>1".."<name>18", "Options_Backing_<n>").
        // The game's tear down (0x4CB7C0) hides only the first row's name, second column and backing.
        // A shorter page would then show the previous page's rows below its own, so the leftovers are hidden here.
        // AddRow shows them again. +0x134 is the next row number AddRow takes.
        auto hide = [](void* o) { reinterpret_cast<void(__cdecl*)(void*)>(kSetInvisible)(o); };
        const char* pkg = *reinterpret_cast<const char**>(scr + 4);
        int& next = *reinterpret_cast<int*>(scr + 0x134);
        const int keep = next;
        for (; next <= 32; ++next)
        {
            void* s[3];
            for (int k = 0; k < 3; ++k)
                s[k] = reinterpret_cast<void*(__thiscall*)(void*, const char*)>(kRowString)(scr, *reinterpret_cast<const char**>(scr + 0xE8 + 4 * k));
            if (!s[0]) break;
            for (void* x : s) hide(x);
            char backing[32];
            sprintf_s(backing, "Options_Backing_%d", next);
            hide(reinterpret_cast<void*(__cdecl*)(const char*, uint32_t)>(kFindObject)(pkg, reinterpret_cast<uint32_t(__cdecl*)(const char*)>(kHashUpper)(backing)));
        }
        next = keep;
    }

    void ShowArrows(uint8_t* scr)
    {
        for (int off : { 0xDC, 0xE0 })
            if (void* arrow = *reinterpret_cast<void**>(scr + off)) reinterpret_cast<void(__cdecl*)(void*)>(kSetVisible)(arrow);
    }

    void TurnPage(uint8_t* scr, uint32_t msg)
    {
        // Release a row in focus first (mouse over it, or an arrow click while one is selected), as the game's
        // mouse handler does (0x4ED2D6). The tear down deletes the rows but leaves +0x64 set.
        // The next button (Y: 0x4F9501) would then call the deleted row: R6025 and the game closes without a message.
        if (void* focus = *reinterpret_cast<void**>(scr + 0x64))
        {
            VCall(focus, 10);
            *reinterpret_cast<void**>(scr + 0x64) = nullptr;
        }
        InputSetPage(InputPage() + (msg == PAD_RIGHT ? 1 : -1));
        scr[0x14C] = 0;
        *reinterpret_cast<int*>(scr + 0x134) = 1;
        reinterpret_cast<void(__thiscall*)(void*)>(kTearDown)(scr);
        BuildRows(scr, nullptr);
        reinterpret_cast<void(__thiscall*)(void*)>(kAfterRows)(scr);
        reinterpret_cast<void(__thiscall*)(void*)>(kRedraw)(scr);
        ShowArrows(scr);
        if (void* arrow = *reinterpret_cast<void**>(scr + (msg == PAD_RIGHT ? 0xE0 : 0xDC)))
            reinterpret_cast<void(__cdecl*)(void*, const char*, int)>(kRunScript)(arrow, reinterpret_cast<const char*>(kArrowScript), 1);
    }

    void __fastcall ArrowClick(uint8_t* scr, void*, uint32_t msg)   // in place of the device change on an arrow click
    {
        if (!*pWaitFlag) TurnPage(scr, msg);
    }

    using Notify_t = void(__thiscall*)(void*, uint32_t, void*, uint32_t, uint32_t);
    void __fastcall Notify(uint8_t* scr, void*, uint32_t msg, void* obj, uint32_t a, uint32_t b)
    {
        if (msg == MSG_DEVICE_CHANGED) return;                     // would rebuild the vanilla DirectInput rows
        if ((msg == PAD_LEFT || msg == PAD_RIGHT) && !*reinterpret_cast<void**>(scr + 0x64) && !*pWaitFlag)
        {
            TurnPage(scr, msg);
            return;
        }
        if (msg == PAD_BUTTON1 && !*pWaitFlag)                     // X / the menu's button 1 key: clear the focused binding
        {
            void* focus = *reinterpret_cast<void**>(scr + 0x64);
            if (focus && *reinterpret_cast<void***>(focus) == dataVtbl && InputClearBinding(At(focus, 0x38), At(focus, 0x3C)))
                VCall(focus, 3);
            return;
        }
        if (msg == MSG_RESET_YES)
        {
            InputResetBindings();
            reinterpret_cast<Notify_t>(kNotify)(scr, MSG_REDRAW, obj, a, b);
            return;
        }
        reinterpret_cast<Notify_t>(kNotify)(scr, msg, obj, a, b);
    }

    void* __cdecl Create(void* data)
    {
        InputSetPage(0);                                           // the page opens on "Driving" (the ctor builds its rows)
        uint8_t* s = static_cast<uint8_t*>(reinterpret_cast<void*(__cdecl*)(void*)>(origCreate)(data));
        if (!s) return s;
        *reinterpret_cast<void***>(s) = screenVtbl;
        const char* pkg = *reinterpret_cast<const char**>(s + 4);
        auto find = [&](uint32_t h) { return reinterpret_cast<void*(__cdecl*)(const char*, uint32_t)>(kFindString)(pkg, h); };
        if (void* h0 = find(STR_HEADER0)) Printf(h0, "%s", "Controller");
        if (void* h1 = find(STR_HEADER1)) Printf(h1, "%s", "Keyboard");
        ShowArrows(s);
        return s;
    }

    bool Bytes(uintptr_t at, std::initializer_list<uint8_t> b) { return std::equal(b.begin(), b.end(), reinterpret_cast<const uint8_t*>(at)); }

    void Install()
    {
        InputInstall();
        if (!InputNativeActive()) return;                          // the game's page binds the game's DirectInput
        const bool ok = *reinterpret_cast<const uintptr_t*>(kCreateRec) == kCreate &&
                        Bytes(kRowsCall, { 0xE8 }) && injector::GetBranchDestination(kRowsCall).as_int() == kRowsFn &&
                        *reinterpret_cast<const uintptr_t*>(kScreenVtbl + 8) == kNotify &&
                        Bytes(kButtonCtor, { 0x8B, 0xC1, 0x8B, 0x4C, 0x24, 0x04, 0xC7, 0x00 }) && Bytes(kNameCtor, { 0x8B, 0xC1, 0x8B, 0x4C, 0x24, 0x04, 0xC7, 0x00 }) &&
                        Bytes(kAddRow, { 0x83, 0xEC, 0x40, 0x53, 0x55, 0x56, 0x8B, 0xF1 }) &&
                        Bytes(kPrintf, { 0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x74, 0x14 }) &&
                        *reinterpret_cast<const uintptr_t*>(kDataVtbl + 4) == 0x4AD020 && *reinterpret_cast<const uintptr_t*>(kNameVtbl + 12) == 0x4ACFC0 &&
                        injector::GetBranchDestination(0x4F96D1).as_int() == kTearDown && injector::GetBranchDestination(0x4F9739).as_int() == kAfterRows &&
                        injector::GetBranchDestination(0x4ED009).as_int() == kRedraw &&
                        injector::GetBranchDestination(kArrowClickL).as_int() == kDeviceChange && injector::GetBranchDestination(kArrowClickR).as_int() == kDeviceChange &&
                        Bytes(kArrowClickL - 7, { 0x68, 0x9E, 0x40, 0x20, 0x91, 0x8B, 0xCE }) && Bytes(kArrowClickR - 7, { 0x68, 0xF1, 0x1B, 0x97, 0xB5, 0x8B, 0xCE }) &&
                        Bytes(kSetVisible, { 0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x74, 0x49 });
        if (!ok) { DiagNote("ControlsMenu: OFF - the controls page is not the game's v1.2 code (another plugin?)"); return; }

        for (int i = 0; i < 16; ++i) dataVtbl[i] = reinterpret_cast<void**>(kDataVtbl)[i];
        dataVtbl[1] = reinterpret_cast<void*>(&DataAct);
        dataVtbl[3] = reinterpret_cast<void*>(&DataDraw);
        for (int i = 0; i < 16; ++i) nameVtbl[i] = reinterpret_cast<void**>(kNameVtbl)[i];
        nameVtbl[3] = reinterpret_cast<void*>(&NameDraw);
        for (int i = 0; i < 4; ++i) screenVtbl[i] = reinterpret_cast<void**>(kScreenVtbl)[i];
        screenVtbl[2] = reinterpret_cast<void*>(&Notify);

        InputCaptureSetDoneFlag(pWaitFlag);
        injector::MakeCALL(kRowsCall, BuildRows, true);
        injector::MakeCALL(kArrowClickL, ArrowClick, true);
        injector::MakeCALL(kArrowClickR, ArrowClick, true);
        origCreate = *reinterpret_cast<const uintptr_t*>(kCreateRec);
        injector::WriteMemory<uintptr_t>(kCreateRec, reinterpret_cast<uintptr_t>(&Create), true);
        DiagNote("ControlsMenu: controls page binds the built-in controller support (press a button / key; column 1 pad, column 2 keyboard)");
    }
}

class ControlsMenu
{
public:
    ControlsMenu()
    {
        WFP::onInitEvent() += []() { CM::Install(); };
    }
} ControlsMenu;
