module;

#include <stdafx.h>
#include <string>
#include <filesystem>
#include <algorithm>

export module Comfort;

import ComVars;
import Diagnostics;
import Input;

// Comfort fixes.
//
//  1. SafeSave
//     - The game overwrites a profile in place: _open(O_BINARY | O_CREAT | O_WRONLY) at 0x6FD10F, no O_TRUNC, no temp file.
//       A crash or power loss during the write leaves a broken save.
//     - The fix writes <save>.tmp (truncated) instead. After a clean _close (0x6FD1DE, +0x2DC not 1) the file is flushed
//       and moved over the save in one step. On an error the .tmp is deleted and the old save stays.
//     - This is the only save write in the game (0x6FD401 only reads).
//     - Before the move, the old save is copied to "NFSU2 Save Backups\<name>\<name>.1" next to the save folder.
//       Older copies shift to .2, .3 ... ([SAVES] SaveBackups generations, 0 = none).
//     - To restore, copy a backup over the profile's file with the game closed.
//     - The backups cannot live in the profile's folder: the game's delete removes files, then the folder, and a
//       subfolder makes that fail. They cannot live in the save folder either, because every folder there is a profile.
//  2. HideCursorInRace
//     - The game's cursor sprite (RenderCursor 0x50B460, called only at 0x537913) shows for 2 s after every mouse move.
//       It is not drawn while racing.
//     - Replays keep the cursor: their menu (play, pause, cameras) takes the mouse. ReplayManager+0 != 0 means playback.
//     - The Windows cursor (XtendedInput) is handled in Compat.ixx through ComfortInRace().
//  3. PauseRoadNoiseFix (vanilla bug)
//     - The road-noise sound object plays two FX_ROADNOISE loops per side.
//     - In a pause the game silences only the left ones (0x47CF7B: focus pause, or paused for more than 1 s).
//       The right ones (0x47D1EA) lack that test and keep rolling in the pause menu.
//     - The same rule is applied to the right side (mid hook 0x47D1F0: eax = volume before the shift, ebp = pitch).
//  4. HideHUDKey / HideHUDButton
//     - Player::UpdateHud 0x600590 asks Player::DetermineHudFeatures 0x600090 which HUD parts to show (a 64-bit mask)
//       and hands every change to FEngHud::SetHudFeatures, which hides and shows the widgets the game's own way.
//     - While the HUD is switched off the mask is 0, so everything goes the way the game hides it in replays.
//       Switching on again gives the game's mask back; nothing of the race logic changes.
// Every site is found by pattern (SPEED2.EXE v1.2 US). A missing site switches off only that fix and logs it.

export bool ComfortInRace();

namespace CF
{
    bool bSafeSave = true, bHideCursorInRace = true, bPauseRoadNoiseFix = true;
    uint8_t** pSoundMgr = nullptr;        // 0x82B884 EAXSound
    int* pGameFlowState = nullptr;        // 0x8654A4: 3 front end, 6 world
    int** pReplayManager = nullptr;       // 0x8650B8 ReplayManager (+0: playback)
    uintptr_t fnRenderCursor = 0;
    uintptr_t fnOpen = 0;                 // the game's CRT _open 0x7605C9 (its _write / _close use the same fd table)
    int nSaveBackups = 3;                 // [SAVES] SaveBackups: generations kept (0 = none)

    int* Rc() { return GameFlowManager::pRaceCoordinator ? *GameFlowManager::pRaceCoordinator : nullptr; }
    bool InRace()
    {
        if (!pGameFlowState || *pGameFlowState != 6) return false;
        // The dyno (RaceMode 0x89E7B0 == 8) runs as a race, but its tuning screens are menus that take the mouse.
        if (*reinterpret_cast<const int*>(0x89E7B0) == 8) return false;
        if (pReplayManager && *pReplayManager && **pReplayManager) return false;   // replay playback: the replay menu
        const int* rc = Rc();
        return rc && (rc[0] == 2 || rc[0] == 4);   // flyby, driving (not pause / post-race)
    }

    // ---------------------------------------------------------------- 1. safe save
    int __cdecl SaveOpen(const char* path, int flags, int mode) noexcept // the call at 0x6FD10F
    {
        const std::string tmp = std::string(path) + ".tmp";
        return reinterpret_cast<int(__cdecl*)(const char*, int, int)>(fnOpen)(tmp.c_str(), flags | 0x200, mode);   // + O_TRUNC
    }
    void SaveClosed(SafetyHookContext& regs) noexcept                  // 0x6FD1E3, right after _close: ebx the save object
    {
        const char* path = reinterpret_cast<const char*>(regs.ebp - 0x170);
        const std::string tmp = std::string(path) + ".tmp";
        const std::string name = std::filesystem::path(path).filename().string();
        // +0x2DC is 3 while saving and 1 once a block was cut short (the game's own test, 0x6FD16A).
        // The game resets it to 0 after this hook.
        if (*reinterpret_cast<const int*>(regs.ebx + 0x2DC) != 1)
        {
            // Flush the data before the rename, so a power loss right after the move still leaves a whole save.
            const HANDLE h = CreateFileA(tmp.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) { FlushFileBuffers(h); CloseHandle(h); }
            // Rotate the backups (.n-1 -> .n ... .1 -> .2), then copy the current save to .1.
            if (nSaveBackups > 0 && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
            {
                // path = <save folder>/<name>/<name>
                const std::filesystem::path root = std::filesystem::path(path).parent_path().parent_path();
                const std::string top = (root.parent_path() / "NFSU2 Save Backups").string(), dir = top + "\\" + name;
                CreateDirectoryA(top.c_str(), nullptr);
                CreateDirectoryA(dir.c_str(), nullptr);
                const std::string base = dir + "\\" + name + ".";
                for (int i = nSaveBackups; i > 1; --i)
                    MoveFileExA((base + std::to_string(i - 1)).c_str(), (base + std::to_string(i)).c_str(), MOVEFILE_REPLACE_EXISTING);
                if (!CopyFileA(path, (base + "1").c_str(), FALSE))
                    DiagNote("SafeSave: the backup of %s could not be written (error %lu)", name.c_str(), GetLastError());
            }
            if (MoveFileExA(tmp.c_str(), path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
            DiagNote("SafeSave: %s could not replace the save (error %lu) - the old save is kept", name.c_str(), GetLastError());
        }
        else DiagNote("SafeSave: writing %s failed - the old save is kept", name.c_str());
        DeleteFileA(tmp.c_str());
    }

    // ---------------------------------------------------------------- 2. the game's cursor sprite
    void __cdecl RenderCursorHook(int x, int y)
    {
        if (bHideCursorInRace && InRace()) return;
        reinterpret_cast<void(__cdecl*)(int, int)>(fnRenderCursor)(x, y);
    }

    // ---------------------------------------------------------------- 4. HUD on / off
    uintptr_t fnHudFeatures = 0;          // Player::DetermineHudFeatures 0x600090 (thiscall, 64-bit mask in edx:eax)
    uint8_t hudKey = 0;
    uint16_t hudButton = 0;
    bool bHudHidden = false, hudKeyWas = false, hudButtonWas = false;

    // the call at 0x600595 in Player::UpdateHud (once per frame and player, only in the world)
    uint64_t __fastcall HudFeatures(void* player, void*)
    {
        const HWND game = hWnd;
        const bool focus = game && GetForegroundWindow() == game;
        const bool key = focus && hudKey && (GetAsyncKeyState(hudKey) & 0x8000);
        const bool button = focus && hudButton && InputNativeActive() && (InputPad().wButtons & hudButton) == hudButton;
        if ((key && !hudKeyWas) || (button && !hudButtonWas)) bHudHidden = !bHudHidden;   // on the press, not while held
        hudKeyWas = key; hudButtonWas = button;
        const uint64_t features = reinterpret_cast<uint64_t(__thiscall*)(void*)>(fnHudFeatures)(player);
        return bHudHidden ? 0 : features;
    }
}

bool ComfortInRace() { return CF::bHideCursorInRace && CF::InRace(); }

class Comfort
{
public:
    Comfort()
    {
        WFP::onInitEvent() += []()
        {
            using namespace CF;
            CIniReader iniReader(WSF_INI);
            bSafeSave = iniReader.ReadInteger("SAVES", "SafeSave", 1) != 0;
            nSaveBackups = std::clamp(iniReader.ReadInteger("SAVES", "SaveBackups", 3), 0, 9);
            bHideCursorInRace = iniReader.ReadInteger("HUD", "HideCursorInRace", 1) != 0;
            bPauseRoadNoiseFix = iniReader.ReadInteger("AUDIO", "PauseRoadNoiseFix", 1) != 0;

            auto pState = hook::pattern("DB 44 24 1C D8 0D ? ? ? ? D8 1D ? ? ? ? DF E0 F6 C4 41 75 0D 83 3D ? ? ? ? 03");   // 0x50B4A8 (RenderCursor)
            if (pState.size() == 1) pGameFlowState = *pState.get_first<int*>(0x19);                                         // 0x8654A4
            auto pReplay = hook::pattern("8B 0D ? ? ? ? E8 ? ? ? ? 8B 15 ? ? ? ? 39 5A 1C 74 2C");                            // 0x581382 (BeginFrame call)
            if (pReplay.size() == 1) pReplayManager = *pReplay.get_first<int**>(2);                                         // 0x8650B8
            std::string notes;

            // 1. safe save
            if (bSafeSave)
            {
                auto p = hook::pattern("68 80 01 00 00 8D 85 90 FE FF FF 68 01 81 00 00 50 C6 43 70 00 E8");                  // 0x6FD0FA, call at +0x15
                auto c = hook::pattern("FF B3 F0 00 00 00 E8 ? ? ? ? 33 C0 59 89 83 F0 00 00 00 89 83 DC 02 00 00");          // 0x6FD1D8, after _close +0xB
                static SafetyHookMid closed;
                if (p.size() == 1 && c.size() == 1 && (closed = safetyhook::create_mid(c.get_first(0x0B), SaveClosed)))
                {
                    fnOpen = injector::GetBranchDestination(p.get_first(0x15)).as_int();                                   // 0x7605C9
                    injector::MakeCALL(p.get_first(0x15), SaveOpen, true);
                    notes += nSaveBackups ? " SafeSave(+" + std::to_string(nSaveBackups) + " backups)" : std::string(" SafeSave");
                }
                else notes += " SafeSave NOT FOUND";
            }

            // 2. the cursor sprite while racing
            if (bHideCursorInRace)
            {
                auto p = hook::pattern("A1 ? ? ? ? 8B 0D ? ? ? ? 50 51 E8 ? ? ? ? 83 C4 08 E9");                              // 0x537906, call at +0xD
                if (p.size() == 1 && pGameFlowState && GameFlowManager::pRaceCoordinator)
                {
                    fnRenderCursor = injector::GetBranchDestination(p.get_first<uint8_t>(0x0D)).as_int();                 // 0x50B460 (or a plugin hooked earlier)
                    injector::MakeCALL(p.get_first<uint8_t>(0x0D), RenderCursorHook, true);
                    notes += " HideCursorInRace";
                }
                else notes += " HideCursorInRace NOT FOUND";
            }
            // 4. HUD on / off by key or pad button
            hudKey = InputKeyByName(iniReader.ReadString("HUD", "HideHUDKey", "U").c_str());
            hudButton = InputPadButtonByName(iniReader.ReadString("HUD", "HideHUDButton", "").c_str());
            if (hudKey || hudButton)
            {
                auto p = hook::pattern("53 56 57 8B F1 E8 ? ? ? ? 8B F8 3B BE 58 02 00 00 8B DA");                         // 0x600590, call at +5
                if (p.size() == 1)
                {
                    fnHudFeatures = injector::GetBranchDestination(p.get_first(5)).as_int();                              // 0x600090 (or a plugin hooked earlier)
                    injector::MakeCALL(p.get_first(5), HudFeatures, true);
                    notes += " HideHUD";
                }
                else notes += " HideHUD NOT FOUND";
            }
            // 3. the right road-noise loops in the pause
            if (bPauseRoadNoiseFix)
            {
                auto p = hook::pattern("8A 91 E9 00 00 00 8B AE 04 01 00 00 C1 F8 0F");                                      // 0x47D1E4, hook at +0xC
                auto ps = hook::pattern("6A 01 6A FF E8 ? ? ? ? 8B 0D ? ? ? ? 6A 00 E8");                                     // 0x5CCDCD
                if (p.size() == 1 && ps.size() == 1)
                {
                    pSoundMgr = *ps.get_first<uint8_t**>(0x0B);                                                              // 0x82B884
                    static auto RoadNoise = safetyhook::create_mid(p.get_first<uint8_t>(0x0C), [](SafetyHookContext& regs)    // 0x47D1F0
                    {
                        const uint8_t* snd = *CF::pSoundMgr;
                        if (!snd) return;
                        // Same test as the left side (0x47CF8B..0x47CFB7): focus pause, or paused for more than 1 s.
                        if (snd[0x14] || (snd[0x13] && *reinterpret_cast<const float*>(snd + 0x18) + 1.0f < *reinterpret_cast<const float*>(snd + 0x1C)))
                            regs.eax = regs.ebp = 0;
                    });
                    notes += " PauseRoadNoiseFix";
                }
                else notes += " PauseRoadNoiseFix NOT FOUND";
            }
            if (!notes.empty()) DiagNote("Comfort:%s", notes.c_str());
        };
    }
} Comfort;
