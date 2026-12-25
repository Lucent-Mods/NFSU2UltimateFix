module;

#include <stdafx.h>
#include <string>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <d3d9.h>
#include <wrl/client.h>
#include "BrightnessPS.h"

export module OptionsMenu;

import ComVars;
import Diagnostics;
import Timebase;
import Frontend;
import SMAA;
import Rumble;
import DualSense;
import Camera;
import Windowed;

// In-game options.
//
//  1. Texture Filtering ("Customize Display Settings", UI_PC_Customize_Options.fng, Setup 0x4B6510)
//     - The game builds it as a slider without a value text (AddSliderOption 0x54F410 never binds OPTION_DATA_n).
//     - It applies it only once, when the effects are created at start (eEffect::Init 0x5D2079 sets
//       BASEMINTEXTUREFILTER / BASEMAGTEXTUREFILTER / BASETEXTUREFILTERPARAM, read by every .fx sampler).
//       The menu's "device reset" flag never uploads them again.
//     - Fix: the row (block 0x4B6D6C..0x4B6DD1) becomes an arrow + text toggle Off / Trilinear / Anisotropic
//       (the game's 0 / 1 / 2 in g_TextureFiltering 0x870D18). There is no bilinear, since the .fx fixes the mip filter to LINEAR.
//     - It is followed by an "Anisotropy" slider (2x .. the card's maximum, [GRAPHICS] AnisotropyLevel).
//     - Both apply at once: whenever the value changes (menu, LOD preset, saved settings at start)
//       the three parameters are set again on every effect (ID3DXEffect::SetInt).
//  2. "Advanced" page (Gamma, FPS Limit, Frame Pacing and more, applied at once)
//     - An "Advanced" button (the game's own localised word 0x2DC3A54B) sits on the Display page right after "Customize",
//       in the front end (UI_Options.fng) and the pause menu (UI_PauseOptions.fng).
//     - The AddButtonOption call of their "Default Settings" row (0x4B72ED / 0x4C38CB)
//       first adds the fix's button, a copy of the Customize button 0x792060.
//     - Its Act sets the fix's flag and runs the Customize button's own Act, so the game itself switches to UI_PC_Customize_Options.fng.
//     - While the flag is set, that package's ScreenFactory creator (record pointer 0x7F7E3C) builds the fix's screen instead:
//       same base ctor 0x552780, a copy of vtable 0x795E00 (Setup = the added rows; NotificationMessage = Back returns to the
//       Display page with the cursor on "Advanced").
//     - Without the flag the real Customize page is built as before.
//     - "FOV Settings" (always) and "Camera Shake Settings" (only with Camera Shake on) open sub-pages with the
//       [DYNAMICCAMERA] values per camera. They are the same screen, rebuilt in place by the game's own rebuild message.
//  3. Brightness and Gamma, two separate settings
//     - Brightness: Customize page slider, 50..150 %, [GRAPHICS] Brightness. The picture is multiplied by the factor.
//     - Gamma: Advanced page, 1.6..2.8 (2.2 = the game's own), [GRAPHICS] Gamma. The picture looks as on a screen with that gamma.
//     - The game has neither (no SetGammaRamp, no option). A pass right before the frame's EndScene (0x5D2B65, after HUD
//       and menus) copies the back buffer and draws it back through a small pixel shader (Brightness.hlsl).
//     - At 100 % and 2.2 nothing is drawn and the copy is freed.
//  4. Display Mode and Monitor (Advanced page, Windowed.ixx), written to [DISPLAY] WindowedMode / Monitor
//     - When started in a window, window modes and monitor switch at once.
//     - Switching between exclusive fullscreen and a window, or the monitor in exclusive fullscreen, applies at the next start.
//       The row shows "(restart)" while the choice differs from what runs.
//  5. Audio Mode (see section 5 below) and the Controller page (Options > Controller).
// Every site is found by pattern (SPEED2.EXE v1.2 US). With a different EXE the module stays off and logs it once.

namespace OM
{
    int nAnisotropy = 16;                 // [GRAPHICS] AnisotropyLevel (2, 4, 8, 16), clamped to the card's maximum
    int nBrightness = 100;                // [GRAPHICS] Brightness, percent (50..150)
    int nGamma = 22;                      // [GRAPHICS] Gamma x 10 (16..28), 22 = unchanged
    void* brightVtbl[19];                 // DOTextureFiltering 0x791FC8 with replaced Act / Draw / SetInitialValues

    // ---------------------------------------------------------------- game functions / data (from patterns)
    uintptr_t fnMalloc, fnSliderCtor, fnAddSlider, fnToggleCtor, fnAddToggle, fnSetLanguageHash, fnPrintf, fnSliderSetCur, fnMagLevel;
    uintptr_t resumeRows;                 // 0x4B6DD1: the row after Texture Filtering (VSync)
    int* pTextureFiltering = nullptr;     // 0x870D18
    int* pFilterMax = nullptr;            // 0x876530 (0 none, 1 trilinear, 2 anisotropic)
    uint32_t* pVendor = nullptr;          // 0x86C548
    uint32_t* pMaxAniso = nullptr;        // 0x86E634 D3DCAPS9.MaxAnisotropy
    uintptr_t* pEffects = nullptr;        // 0x86EB28 eEffect*[23]
    void* toggleVtbl[17];                 // DOVSync 0x792018 with replaced Act / Draw
    void* sliderVtbl[19];                 // DOTextureFiltering 0x791FC8 with replaced Act / Draw / SetInitialValues

    constexpr uint32_t PAD_LEFT = 0x9120409E, PAD_RIGHT = 0xB5971BF1;
    constexpr uint32_t PC_DISPLAY_OPTION_TEXTURE = 0x61A50B8F;   // "Texture Filtering"

    void* GameMalloc(size_t n) { return reinterpret_cast<void*(__cdecl*)(size_t)>(fnMalloc)(n); }
    void SetLanguageHash(void* str, uint32_t hash) { reinterpret_cast<void(__cdecl*)(void*, uint32_t)>(fnSetLanguageHash)(str, hash); }
    template <class... A> void Printf(void* str, const char* fmt, A... a) { reinterpret_cast<void(__cdecl*)(void*, const char*, ...)>(fnPrintf)(str, fmt, a...); }
    void* Field(void* w, int off) { return *reinterpret_cast<void**>(static_cast<uint8_t*>(w) + off); }
    void VCall(void* w, int slot) { reinterpret_cast<void(__thiscall*)(void*)>((*reinterpret_cast<void***>(w))[slot])(w); }
    void Blink(void* w, uint32_t msg) { reinterpret_cast<void(__thiscall*)(void*, uint32_t)>((*reinterpret_cast<void***>(w))[16])(w, msg); }

    // ---------------------------------------------------------------- INI writes
    // A held slider changes its value many times a second, and every write reads and rewrites the whole INI.
    // The values are collected and written in one go: when the Advanced / Controller page is left, one second
    // after the last change (the game's own pages have no exit hook here), and at the latest when the game closes.
    std::vector<IniValue> iniPending;
    DWORD iniChanged = 0;
    void SaveIni(const char* section, const char* key, const std::string& value)
    {
        iniChanged = GetTickCount();
        for (IniValue& v : iniPending)
            if (!_stricmp(v.section.c_str(), section) && !_stricmp(v.key.c_str(), key)) { v.value = value; return; }
        iniPending.push_back({ section, key, value });
    }
    void SaveIni(const char* section, const char* key, int value) { SaveIni(section, key, std::to_string(value)); }
    void FlushIni()
    {
        if (iniPending.empty()) return;
        IniSetValues(iniPending);
        iniPending.clear();
    }

    int MaxAniso() { return pMaxAniso ? std::max(1, static_cast<int>(*pMaxAniso)) : 16; }
    int AnisoLevel() { int l = 2; while (l * 2 <= std::min(nAnisotropy, MaxAniso())) l *= 2; return std::min(l, MaxAniso()); }
    int Log2(int v) { int n = 0; while (v > 1) { v >>= 1; ++n; } return n; }


    // ---------------------------------------------------------------- applying the filter
    int appliedTF = -1, appliedAniso = -1;
    void ApplyFilter()
    {
        if (!pEffects || !pTextureFiltering) return;
        const int tf = *pTextureFiltering, aniso = AnisoLevel();
        if (tf == appliedTF && aniso == appliedAniso) return;
        if (tf < 0 || tf > 2) return;                                   // the game's own code only knows 0..2
        const int minF = tf == 0 ? 1 : tf == 1 ? 2 : (*pVendor != 0x102B ? 3 : 2);   // as eEffect::Init (Matrox: linear)
        const int magF = reinterpret_cast<int(__cdecl*)()>(fnMagLevel)();          // 0x5BE560 reads g_TextureFiltering
        int done = 0;
        for (int i = 0; i < 23; ++i)
        {
            uint8_t* e = reinterpret_cast<uint8_t*>(pEffects[i]);
            if (!e) continue;
            uint8_t* handles = *reinterpret_cast<uint8_t**>(e + 0x1C);
            void* fx = *reinterpret_cast<void**>(e + 0x20);
            if (!handles || !fx) continue;
            auto setInt = reinterpret_cast<HRESULT(__stdcall*)(void*, void*, int)>((*reinterpret_cast<void***>(fx))[0x68 / 4]);
            if (void* h = *reinterpret_cast<void**>(handles + 0x9C)) setInt(fx, h, minF);
            if (void* h = *reinterpret_cast<void**>(handles + 0xC4)) setInt(fx, h, magF);
            if (void* h = *reinterpret_cast<void**>(handles + 0xEC)) setInt(fx, h, aniso);
            ++done;
        }
        if (!done) return;                                              // the effects do not exist yet
        appliedTF = tf; appliedAniso = aniso;
    }

    // ---------------------------------------------------------------- Texture Filtering: arrow + text
    void __fastcall FilterDraw(void* w, void*)
    {
        static const char* kNames[] = { "Off", "Trilinear", "Anisotropic" };
        SetLanguageHash(Field(w, 0x2C), PC_DISPLAY_OPTION_TEXTURE);
        const int v = std::clamp(*pTextureFiltering, 0, 2);
        Printf(Field(w, 0x30), "%s", kNames[v]);
    }
    void __fastcall FilterAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            const int n = std::clamp(*pFilterMax, 0, 2) + 1;
            int v = std::clamp(*pTextureFiltering, 0, n - 1);
            v = (v + (msg == PAD_RIGHT ? 1 : n - 1)) % n;
            *pTextureFiltering = v;                                     // the game saves it with its settings
            Blink(w, msg);
            ApplyFilter();
        }
        VCall(w, 3);
    }

    // ---------------------------------------------------------------- Anisotropy: slider 2x .. max (value = log2)
    void __fastcall AnisoDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "Anisotropy %dx", AnisoLevel());
    }
    void __fastcall AnisoAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        uint8_t* slider = static_cast<uint8_t*>(w) + 0x54;
        const bool moved = reinterpret_cast<bool(__thiscall*)(void*, uint32_t)>((*reinterpret_cast<void***>(slider))[1])(slider, msg);   // cSlider::HandleMessage
        if (moved)
        {
            Blink(w, msg);
            const float v = *reinterpret_cast<float*>(static_cast<uint8_t*>(w) + 0x84);   // FESliderWidget::GetValue
            nAnisotropy = 1 << std::clamp(static_cast<int>(v + 0.5f), 1, 4);
            SaveIni("GRAPHICS", "AnisotropyLevel", nAnisotropy);
            ApplyFilter();
        }
        VCall(w, 3);
    }
    void __fastcall AnisoInit(void* w, void*)   // SetInitialValues (vtable slot 17), as 0x49B860
    {
        uint8_t* slider = static_cast<uint8_t*>(w) + 0x54;
        *reinterpret_cast<float*>(slider + 0x28) = 1.0f;                                  // min 2x
        *reinterpret_cast<float*>(slider + 0x24) = static_cast<float>(std::max(1, Log2(MaxAniso())));   // max
        *reinterpret_cast<float*>(slider + 0x38) = 1.0f;                                  // step: one doubling
        reinterpret_cast<void(__thiscall*)(void*, float)>(fnSliderSetCur)(slider, static_cast<float>(Log2(AnisoLevel())));
    }

    // ---------------------------------------------------------------- building the rows (in place of the game's slider)
    void __cdecl BuildRows(uint8_t* scr)
    {
        auto ctorArgs = [scr](void* w, uintptr_t ctor)
        {
            reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*, void*, int)>(ctor)(w, scr + 0xFC, scr + 0x10C, scr + 0x114, scr + 0x11C, 1);
        };
        auto roomFor = [scr]() { return *reinterpret_cast<int*>(scr + 0x12C) <= 25; };   // the package has 25 row slots
        if (*pFilterMax > 0 && roomFor())                                   // the game skips the filter row without the caps too
            if (void* w = GameMalloc(0x54))
            {
                ctorArgs(w, fnToggleCtor);
                *reinterpret_cast<void***>(w) = toggleVtbl;
                reinterpret_cast<void(__thiscall*)(void*, void*, int)>(fnAddToggle)(scr, w, 1);
            }
        if (*pFilterMax >= 2 && MaxAniso() >= 4 && roomFor())
            if (void* w = GameMalloc(0x98))
            {
                ctorArgs(w, fnSliderCtor);
                *reinterpret_cast<void***>(w) = sliderVtbl;
                reinterpret_cast<void(__thiscall*)(void*, void*, int)>(fnAddSlider)(scr, w, 1);
            }
        if (roomFor())
            if (void* w = GameMalloc(0x98))
            {
                ctorArgs(w, fnSliderCtor);
                *reinterpret_cast<void***>(w) = brightVtbl;
                reinterpret_cast<void(__thiscall*)(void*, void*, int)>(fnAddSlider)(scr, w, 1);
            }
    }

    // ---------------------------------------------------------------- Brightness: slider 0.50 .. 1.50
    void __fastcall BrightDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "Brightness %d%%", nBrightness);
    }
    void __fastcall BrightAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        uint8_t* slider = static_cast<uint8_t*>(w) + 0x54;
        const bool moved = reinterpret_cast<bool(__thiscall*)(void*, uint32_t)>((*reinterpret_cast<void***>(slider))[1])(slider, msg);
        if (moved)
        {
            Blink(w, msg);
            const float v = *reinterpret_cast<float*>(static_cast<uint8_t*>(w) + 0x84);
            nBrightness = std::clamp(static_cast<int>(lrintf(v * 20.0f)) * 5, 50, 150);   // 5 % steps
            SaveIni("GRAPHICS", "Brightness", nBrightness);
        }
        VCall(w, 3);
    }
    void __fastcall BrightInit(void* w, void*)
    {
        uint8_t* slider = static_cast<uint8_t*>(w) + 0x54;
        *reinterpret_cast<float*>(slider + 0x28) = 0.5f;
        *reinterpret_cast<float*>(slider + 0x24) = 1.5f;
        *reinterpret_cast<float*>(slider + 0x38) = 0.05f;
        reinterpret_cast<void(__thiscall*)(void*, float)>(fnSliderSetCur)(slider, nBrightness / 100.0f);
    }

    // ---------------------------------------------------------------- the brightness pass (before the frame's EndScene)
    IDirect3DTexture9* passTex = nullptr;
    IDirect3DSurface9* passSurf = nullptr;
    IDirect3DPixelShader9* passPS = nullptr;
    UINT passW = 0, passH = 0; D3DFORMAT passFmt = D3DFMT_UNKNOWN;
    void ReleasePass()
    {
        if (passSurf) { passSurf->Release(); passSurf = nullptr; }
        if (passTex) { passTex->Release(); passTex = nullptr; }
        passW = passH = 0;
    }
    void BrightnessPass()
    {
        if (nBrightness == 100 && nGamma == 22) { ReleasePass(); return; }   // nothing to do, no memory used
        IDirect3DDevice9* d = Direct3DDevice;
        if (!d) return;
        static bool pure = false;
        if (pure) return;
        if (IsPureDevice(d)) { pure = true; DiagNote("Brightness: OFF - the device's states cannot be read (pure device)"); return; }
        // Locals only: a reference the device's Get* handed out goes back when the pass ends (the device holds its own).
        Microsoft::WRL::ComPtr<IDirect3DSurface9> bb;
        if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
        D3DSURFACE_DESC desc; bb->GetDesc(&desc);
        if (!passTex || desc.Width != passW || desc.Height != passH || desc.Format != passFmt)
        {
            ReleasePass();
            if (FAILED(d->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &passTex, nullptr)) ||
                FAILED(passTex->GetSurfaceLevel(0, &passSurf))) { ReleasePass(); return; }
            passW = desc.Width; passH = desc.Height; passFmt = desc.Format;
        }
        if (!passPS && FAILED(d->CreatePixelShader(reinterpret_cast<const DWORD*>(kBrightnessPS), &passPS))) return;
        if (FAILED(d->StretchRect(bb.Get(), nullptr, passSurf, nullptr, D3DTEXF_NONE))) return;   // also resolves MSAA

        // save the states that get changed
        Microsoft::WRL::ComPtr<IDirect3DSurface9> oldRT; d->GetRenderTarget(0, &oldRT);
        D3DVIEWPORT9 oldVP = {}; d->GetViewport(&oldVP);
        Microsoft::WRL::ComPtr<IDirect3DPixelShader9> oldPS; d->GetPixelShader(&oldPS);
        Microsoft::WRL::ComPtr<IDirect3DVertexShader9> oldVS; d->GetVertexShader(&oldVS);
        Microsoft::WRL::ComPtr<IDirect3DVertexDeclaration9> oldDecl; d->GetVertexDeclaration(&oldDecl);
        DWORD oldFVF = 0; d->GetFVF(&oldFVF);
        Microsoft::WRL::ComPtr<IDirect3DVertexBuffer9> oldVB; UINT oldOff = 0, oldStride = 0; d->GetStreamSource(0, &oldVB, &oldOff, &oldStride);
        Microsoft::WRL::ComPtr<IDirect3DBaseTexture9> oldTex; d->GetTexture(0, &oldTex);
        float oldC[4] = {}; d->GetPixelShaderConstantF(0, oldC, 1);
        static const D3DRENDERSTATETYPE kRS[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_CULLMODE,
            D3DRS_STENCILENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE };
        static const DWORD kRSv[] = { FALSE, FALSE, FALSE, FALSE, D3DCULL_NONE, FALSE, FALSE, 0xF, FALSE, FALSE };
        DWORD oldRS[std::size(kRS)] = {};
        for (size_t i = 0; i < std::size(kRS); ++i) { d->GetRenderState(kRS[i], &oldRS[i]); d->SetRenderState(kRS[i], kRSv[i]); }
        static const D3DSAMPLERSTATETYPE kSS[] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE };
        static const DWORD kSSv[] = { D3DTEXF_POINT, D3DTEXF_POINT, D3DTEXF_NONE, D3DTADDRESS_CLAMP, D3DTADDRESS_CLAMP, FALSE };
        DWORD oldSS[std::size(kSS)] = {};
        for (size_t i = 0; i < std::size(kSS); ++i) { d->GetSamplerState(0, kSS[i], &oldSS[i]); d->SetSamplerState(0, kSS[i], kSSv[i]); }

        d->SetRenderTarget(0, bb.Get());
        D3DVIEWPORT9 vp = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f }; d->SetViewport(&vp);
        d->SetVertexShader(nullptr);
        d->SetPixelShader(passPS);
        d->SetTexture(0, passTex);
        const float b = nBrightness / 100.0f;
        const float c[4] = { b, nGamma / 22.0f, 0.0f, 0.0f };
        d->SetPixelShaderConstantF(0, c, 1);
        d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
        const float x0 = -0.5f, y0 = -0.5f, x1 = desc.Width - 0.5f, y1 = desc.Height - 0.5f;   // D3D9 half-pixel offset
        const float quad[4][6] = { { x0, y0, 0, 1, 0, 0 }, { x1, y0, 0, 1, 1, 0 }, { x0, y1, 0, 1, 0, 1 }, { x1, y1, 0, 1, 1, 1 } };
        d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));

        // restore
        for (size_t i = 0; i < std::size(kSS); ++i) d->SetSamplerState(0, kSS[i], oldSS[i]);
        for (size_t i = 0; i < std::size(kRS); ++i) d->SetRenderState(kRS[i], oldRS[i]);
        d->SetPixelShaderConstantF(0, oldC, 1);
        d->SetTexture(0, oldTex.Get());
        d->SetStreamSource(0, oldVB.Get(), oldOff, oldStride);   // DrawPrimitiveUP cleared stream 0
        if (oldDecl) d->SetVertexDeclaration(oldDecl.Get()); else d->SetFVF(oldFVF);
        d->SetVertexShader(oldVS.Get());
        d->SetPixelShader(oldPS.Get());
        if (oldRT) d->SetRenderTarget(0, oldRT.Get());
        d->SetViewport(&oldVP);
    }

    __declspec(naked) void RowsStub()   // at 0x4B6D6C, esi = the screen
    {
        __asm
        {
            pushad
            push esi
            call BuildRows
            add esp, 4
            popad
            jmp dword ptr [resumeRows]
        }
    }

    // ================================================================ 2. the "Advanced" page
    constexpr uint32_t Button_Pressed = 0x0C407210, PAD_BACK = 0x911AB364, FORWARD_END = 0xE1FDE1D1;
    constexpr uint32_t WORD_ADVANCED = 0x2DC3A54B, HEADER_TEXT = 0x42ADB44C;
    uintptr_t fnFeAddDefault, fnPauseAddDefault, fnButtonCtor, fnSwitchPackages;
    uintptr_t fnMenuCtor, fnFindString, fnScrollUpdate, fnSetInitialOption, fnHashUpper, fnFindObject, fnSetInvisible;
    uintptr_t fnCustomizeNotify, fnBaseNotify, fnPlatformCall = 0;
    uint32_t* pPlatform = nullptr; void** pPlatformObj = nullptr;
    const char* customizePkg = nullptr;   // "UI_PC_Customize_Options.fng"
    const char* playerName = nullptr;     // "PLAYER"
    uintptr_t* pCreate = nullptr;         // ScreenFactory record +4 of the package
    uintptr_t fnOrigCreate = 0;
    void* buttonVtbl[16];                 // Customize button 0x792060 with replaced Act / Draw
    uintptr_t fnCustomizeAct = 0;         // 0x49B930: starts FORWARD on Button_Pressed
    bool focusAdvRow = false;             // back from the Advanced page: the cursor goes to "Advanced"
    void* screenVtbl[5];                  // copy of 0x795E00: [2] AdvNotify, [4] AdvSetup
    void* fpsVtbl[17];
    void* pacingVtbl[17];
    void* smaaVtbl[17];
    // the Controller page (Options > Controller): the same Customize screen, a "Bindings" button + the pad's settings
    void* bindVtbl[16];                   // Customize button copy: opens the game's controls page
    void* iconsVtbl[17];                  // toggles
    void* rumbleVtbl[17];
    void* deadLVtbl[19];                  // sliders
    void* deadRVtbl[19];
    void* rumbleStrVtbl[19];
    void* rumbleTrgVtbl[19];
    void* resistVtbl[19];                 // DualSense trigger resistance 0..8
    void* gyroVtbl[17];                   // DualSense gyro steering
    void* scaleVtbl[17];                  // render scale (Advanced page)
    int nScalePending = -1;               // -1: not read yet
    // What the Customize screen made last shows. FOV and Camera Shake are sub-pages of the Advanced page:
    // the same screen, rebuilt in place.
    enum Page { PAGE_ADVANCED, PAGE_CONTROLLER, PAGE_FOV, PAGE_SHAKE } page = PAGE_ADVANCED;
    int pendingPage = -1, pendingRow = 0; // a rebuild asked for by a row, done after the message (the row is deleted by it)
    int fovRow = 0, shakeRow = 0, shakeSetRow = 0;   // rows of the Advanced page (1-based, 0 = not there)
    void* camToggleVtbl[17];              // the FOV and Camera Shake pages' rows (CamRows)
    void* camSliderVtbl[19];
    int* pOptionIndex = nullptr;          // 0x83AA04: the Options main menu's chosen entry (4 = Controller)
    const char* controlsPkg = nullptr;    // "UI_Options_PC_Controller.fng"
    const char* optionsMainPkg = nullptr; // "UI_OptionsMain.fng"
    int advRows = 0;                      // rows AdvSetup made (the scroll list's length)
    bool advPending = false;
    char returnPkg[64] = {};

    void* FindString(const char* pkg, uint32_t hash) { return reinterpret_cast<void*(__cdecl*)(const char*, uint32_t)>(fnFindString)(pkg, hash); }
    void SwitchPackages(const char* from, const char* to) { reinterpret_cast<void(__cdecl*)(const char*, const char*, int)>(fnSwitchPackages)(from, to, 0); }

    // FPS Limit: the INI's values (0 off, -1 refresh, -3 refresh - 3 %, n fps)
    const int kLimits[] = { 0, -1, -3, 30, 60, 120, 144, 165, 240, 360 };
    void __fastcall FpsDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "FPS Limit");
        const int v = TimebaseFPSLimit();
        const int hz = static_cast<int>(TimebaseRefreshRate() + 0.5f);
        if (!TimebaseActive()) Printf(Field(w, 0x30), "%s", "n/a");
        else if (v == 0) Printf(Field(w, 0x30), "%s", "Off");
        else if (v == -3) Printf(Field(w, 0x30), "G-Sync / FreeSync (%d)", static_cast<int>(TimebaseRefreshRate() * 0.97f));
        else if (v < 0) Printf(Field(w, 0x30), "Refresh rate (%d)", hz);   // -1 (and an old -2)
        else Printf(Field(w, 0x30), "%d", v);
    }
    void __fastcall FpsAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if ((msg == PAD_LEFT || msg == PAD_RIGHT) && TimebaseActive())
        {
            const int n = static_cast<int>(std::size(kLimits));
            const int cur = TimebaseFPSLimit();
            int i = -1;
            for (int k = 0; k < n; ++k) if (kLimits[k] == cur) i = k;
            if (i < 0)   // a custom value from the INI: continue from the next listed one
            {
                i = 3;   // the first fixed rate
                while (i < n && kLimits[i] < cur) ++i;
                i = msg == PAD_RIGHT ? (i % n) : (i - 1 + n) % n;
            }
            else i = (i + (msg == PAD_RIGHT ? 1 : n - 1)) % n;
            TimebaseSetFPSLimit(kLimits[i]);
            SaveIni("DISPLAY", "FPSLimit", kLimits[i]);
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    void* gammaVtbl[17];
    void* dynFovVtbl[17];                 // toggles
    void* shakeVtbl[17];
    void* hudScaleVtbl[19];               // sliders: copies of DOTextureFiltering 0x791FC8 with replaced Act / Draw / SetInitialValues
    void* hudSafeVtbl[19];

    // HUD Size (50..125 %) and HUD Safe Zone (0..10 %): Frontend.ixx HUD layout, [HUD] HUDScale / HUDSafeZone
    bool SliderMoved(void* w, uint32_t msg, float& value)
    {
        uint8_t* slider = static_cast<uint8_t*>(w) + 0x54;
        if (!reinterpret_cast<bool(__thiscall*)(void*, uint32_t)>((*reinterpret_cast<void***>(slider))[1])(slider, msg)) return false;   // cSlider::HandleMessage
        Blink(w, msg);
        value = *reinterpret_cast<float*>(static_cast<uint8_t*>(w) + 0x84);
        return true;
    }
    void SliderInit(void* w, float lo, float hi, float step, float cur)
    {
        uint8_t* slider = static_cast<uint8_t*>(w) + 0x54;
        *reinterpret_cast<float*>(slider + 0x28) = lo;
        *reinterpret_cast<float*>(slider + 0x24) = hi;
        *reinterpret_cast<float*>(slider + 0x38) = step;
        reinterpret_cast<void(__thiscall*)(void*, float)>(fnSliderSetCur)(slider, cur);
    }
    void __fastcall HudScaleDraw(void* w, void*) { Printf(Field(w, 0x2C), "HUD Size %d%%", HudLayoutScale()); }
    void __fastcall HudScaleInit(void* w, void*) { SliderInit(w, 50.0f, 125.0f, 5.0f, static_cast<float>(HudLayoutScale())); }
    void __fastcall HudScaleAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        float v;
        if (SliderMoved(w, msg, v))
        {
            HudLayoutSet(static_cast<int>(lrintf(v / 5.0f)) * 5, HudLayoutSafeZone());
            SaveIni("HUD", "HUDScale", HudLayoutScale());
        }
        VCall(w, 3);
    }
    void __fastcall HudSafeDraw(void* w, void*) { Printf(Field(w, 0x2C), "HUD Safe Zone %d%%", HudLayoutSafeZone()); }
    void __fastcall HudSafeInit(void* w, void*) { SliderInit(w, 0.0f, 10.0f, 1.0f, static_cast<float>(HudLayoutSafeZone())); }
    void __fastcall HudSafeAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        float v;
        if (SliderMoved(w, msg, v))
        {
            HudLayoutSet(HudLayoutScale(), static_cast<int>(lrintf(v)));
            SaveIni("HUD", "HUDSafeZone", HudLayoutSafeZone());
        }
        VCall(w, 3);
    }
    // Dynamic FOV and Camera Shake (Camera.ixx, [DYNAMICCAMERA]; the per-camera values on the FOV / Camera Shake pages)
    void __fastcall ShakeDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Camera Shake");
        Printf(Field(w, 0x30), "%s", CamShakeEnabled() ? "On" : "Off");
    }
    void __fastcall ShakeAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            CamShakeSetEnabled(!CamShakeEnabled());
            SaveIni("DYNAMICCAMERA", "CameraShake", CamShakeEnabled() ? 1 : 0);
            Blink(w, msg);
            pendingPage = PAGE_ADVANCED; pendingRow = shakeRow;   // "Camera Shake Settings" comes and goes with it
        }
        VCall(w, 3);
    }

    // ---- the FOV and Camera Shake pages ([DYNAMICCAMERA], Camera.ixx)
    // One row per value. Per camera rows are named after the camera, the INI key is <camera><key>.
    struct CamRow { const char* key; bool perCam, toggle; float lo, hi, step; const char* fmt; };
    const CamRow kFovBase      = { "FOV", true, false, 49.0f, 120.0f, 1.0f, "%s Camera FOV %d" };   // 49 = the game's own FOV
    const CamRow kFovDyn       = { "DynamicFOV", true, true, 0, 0, 0, "%s Camera Dynamic FOV" };
    const CamRow kFovWiden     = { "DynamicFOVWidening", true, false, 0.0f, 60.0f, 5.0f, "%s Camera Widening %d%%" };
    const CamRow kFovFull      = { "DynamicFOVFullSpeed", false, false, 100.0f, 400.0f, 10.0f, "Full Widening At %d km/h" };
    const CamRow kFovSmooth    = { "DynamicFOVSmoothing", false, false, 0.0f, 2000.0f, 50.0f, "Widening Smoothing %d ms" };
    const CamRow kFovDip       = { "ShiftDip", false, true, 0, 0, 0, "Shift Dip" };
    const CamRow kFovDipAmt    = { "ShiftDipStrength", false, false, 0.0f, 20.0f, 1.0f, "Shift Dip Strength %d%%" };
    const CamRow kShakeOn      = { "Shake", true, true, 0, 0, 0, "%s Camera Shake" };
    const CamRow kShakeAmt     = { "ShakeStrength", true, false, 0.0f, 200.0f, 10.0f, "%s Camera Shake Strength %d%%" };
    const CamRow kShakeFull    = { "CameraShakeFullSpeed", false, false, 100.0f, 400.0f, 10.0f, "Full Shake At %d km/h" };
    const CamRow kShakeFreq    = { "CameraShakeFrequency", false, false, 1.0f, 30.0f, 1.0f, "Shake Frequency %d Hz" };
    const CamRow kShakeIdle    = { "CameraShakeIdle", false, false, 0.0f, 100.0f, 5.0f, "Shake When Standing %d%%" };
    struct CamRowAt { const CamRow* row; int cam; };
    std::unordered_map<const void*, CamRowAt> camRows;   // widget -> its value, filled by AdvSetup

    void CamLabel(void* w, const CamRowAt& r, float v)
    {
        const char* cam = r.row->perCam ? CamName(r.cam) : "";
        const int n = static_cast<int>(lrintf(v));
        if (r.row == &kFovBase && v < 10.0f)
            Printf(Field(w, 0x2C), "%s Camera FOV Game (%d)", cam, static_cast<int>(lrintf(CamGameFov(r.cam))));
        else if (r.row->perCam) Printf(Field(w, 0x2C), r.row->fmt, cam, n);
        else Printf(Field(w, 0x2C), r.row->fmt, n);
    }
    void SaveCam(const CamRowAt& r, float v)
    {
        CamSet(r.row->key, r.cam, v);
        const std::string key = r.row->perCam ? std::string(CamName(r.cam)) + r.row->key : r.row->key;
        SaveIni("DYNAMICCAMERA", key.c_str(), static_cast<int>(lrintf(v)));
    }
    void __fastcall CamToggleDraw(void* w, void*)
    {
        auto it = camRows.find(w);
        if (it == camRows.end()) return;
        CamLabel(w, it->second, 0.0f);
        Printf(Field(w, 0x30), "%s", CamGet(it->second.row->key, it->second.cam) != 0.0f ? "On" : "Off");
    }
    void __fastcall CamToggleAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        auto it = camRows.find(w);
        if (it != camRows.end() && (msg == PAD_LEFT || msg == PAD_RIGHT))
        {
            SaveCam(it->second, CamGet(it->second.row->key, it->second.cam) != 0.0f ? 0.0f : 1.0f);
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    void __fastcall CamSliderDraw(void* w, void*)
    {
        auto it = camRows.find(w);
        if (it != camRows.end()) CamLabel(w, it->second, CamGet(it->second.row->key, it->second.cam));
    }
    void __fastcall CamSliderInit(void* w, void*)
    {
        auto it = camRows.find(w);
        if (it == camRows.end()) return;
        const CamRow& r = *it->second.row;
        const float v = CamGet(r.key, it->second.cam);
        SliderInit(w, r.lo, r.hi, r.step, std::clamp(&r == &kFovBase && v < 10.0f ? r.lo : v, r.lo, r.hi));
    }
    void __fastcall CamSliderAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        auto it = camRows.find(w);
        float v;
        if (it != camRows.end() && SliderMoved(w, msg, v))
        {
            const CamRow& r = *it->second.row;
            v = std::clamp(lrintf((v - r.lo) / r.step) * r.step + r.lo, r.lo, r.hi);
            SaveCam(it->second, &r == &kFovBase && v <= r.lo ? 0.0f : v);   // the bottom of the FOV slider is the game's value
        }
        VCall(w, 3);
    }

    // "FOV Settings" / "Camera Shake Settings" on the Advanced page: open the sub-page in place, no package switch
    template <Page P> void __fastcall SubAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == Button_Pressed) { pendingPage = P; pendingRow = 1; }
    }
    template <Page P> void __fastcall SubDraw(void* w, void*) { Printf(Field(w, 0x2C), "%s", P == PAGE_FOV ? "FOV Settings" : "Camera Shake Settings"); }
    void* fovSubVtbl[16];
    void* shakeSubVtbl[16];
    void __fastcall DynFovDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Dynamic FOV");
        Printf(Field(w, 0x30), "%s", DynFovEnabled() ? "On" : "Off");
    }
    void __fastcall DynFovAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            DynFovSetEnabled(!DynFovEnabled());
            SaveIni("DYNAMICCAMERA", "DynamicFOV", DynFovEnabled() ? 1 : 0);
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    void __fastcall GammaDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Gamma");
        if (nGamma == 22) Printf(Field(w, 0x30), "%s", "2.2 (standard)");
        else Printf(Field(w, 0x30), "%d.%d%s", nGamma / 10, nGamma % 10, nGamma < 22 ? " (brighter)" : " (darker)");
    }
    void __fastcall GammaAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            nGamma = std::clamp(nGamma + (msg == PAD_RIGHT ? 1 : -1), 16, 28);
            SaveIni("GRAPHICS", "Gamma", std::to_string(nGamma / 10) + "." + std::to_string(nGamma % 10));
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    void __fastcall PacingDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Frame Pacing");
        Printf(Field(w, 0x30), "%s", !TimebaseActive() ? "n/a" : TimebaseSmoothPacing() ? "Smooth" : "Low latency");
    }
    void __fastcall PacingAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if ((msg == PAD_LEFT || msg == PAD_RIGHT) && TimebaseActive())
        {
            TimebaseSetSmoothPacing(!TimebaseSmoothPacing());
            SaveIni("DISPLAY", "FramePacing", TimebaseSmoothPacing() ? 1 : 0);
            Blink(w, msg);
        }
        VCall(w, 3);
    }

    // Display Mode and Monitor: the INI's values; at once when Windowed.ixx can, else at the next start
    const int kModes[] = { 0, 4, 1, 2, 3 };
    const char* const kModeNames[] = { "Fullscreen", "Borderless Fullscreen", "Borderless Window", "Window", "Resizable Window" };
    int nModePending = -1, nMonitorPending = -1;   // -1: not read yet (Windowed.ixx reads the INI at init)
    std::vector<DisplayInfo> displays;    // read when the page is made and on every change
    void* modeVtbl[17];
    void* monitorVtbl[17];
    int ModeIndex(int v)
    {
        if (v == 5) v = 4;                // the old "stretched": borderless fullscreen
        for (int k = 0; k < 5; ++k) if (kModes[k] == v) return k;
        return 0;
    }
    void __fastcall ModeDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Display Mode");
        Printf(Field(w, 0x30), ModeIndex(nModePending) != ModeIndex(WindowedModeRunning()) ? "%s (restart)" : "%s", kModeNames[ModeIndex(nModePending)]);
    }
    void __fastcall ModeAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            nModePending = kModes[(ModeIndex(nModePending) + (msg == PAD_RIGHT ? 1 : 4)) % 5];
            SaveIni("DISPLAY", "WindowedMode", nModePending);
            WindowModeLive(nModePending);
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    void __fastcall MonitorDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Monitor");
        const char* restart = (nMonitorPending ? nMonitorPending : 1) != (MonitorRunning() ? MonitorRunning() : 1) ? " (restart)" : "";
        for (const auto& d : displays)
            if (nMonitorPending ? d.number == nMonitorPending : d.primary)
            {
                Printf(Field(w, 0x30), "%d: %s %dx%d%s", d.number, d.name.empty() ? "Monitor" : d.name.c_str(), d.width, d.height, restart);
                return;
            }
        Printf(Field(w, 0x30), "%d (not connected)%s", nMonitorPending, restart);
    }
    void __fastcall MonitorAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            displays = ListDisplays();
            std::vector<int> choices = { 0 };     // the primary, then the others by number
            for (const auto& d : displays) if (!d.primary) choices.push_back(d.number);
            const int n = static_cast<int>(choices.size());
            int i = 0;
            for (int k = 0; k < n; ++k) if (choices[k] == nMonitorPending) i = k;
            nMonitorPending = choices[(i + (msg == PAD_RIGHT ? 1 : n - 1)) % n];
            SaveIni("DISPLAY", "Monitor", nMonitorPending);
            MonitorLive(nMonitorPending);
            Blink(w, msg);
        }
        VCall(w, 3);
    }

    // SMAA (SMAA.ixx, [GRAPHICS] SMAA)
    void __fastcall SmaaDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Anti-Aliasing (SMAA)");
        Printf(Field(w, 0x30), "%s", !SMAAAvailable() ? "n/a" : SMAAEnabled() ? "On" : "Off");
    }
    void __fastcall SmaaAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if ((msg == PAD_LEFT || msg == PAD_RIGHT) && SMAAAvailable())
        {
            SMAASetEnabled(!SMAAEnabled());
            SaveIni("GRAPHICS", "SMAA", SMAAEnabled() ? 1 : 0);
            Blink(w, msg);
        }
        VCall(w, 3);
    }

    // ---- the Controller page's rows
    // Bindings: the Customize button's FORWARD, then AdvNotify switches to the controls page
    void __fastcall BindAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        reinterpret_cast<void(__thiscall*)(void*, const char*, uint32_t)>(fnCustomizeAct)(w, pkg, msg);
    }
    void __fastcall BindDraw(void* w, void*) { Printf(Field(w, 0x2C), "%s", "Bindings"); }

    // Button Icons (ComVars nButtonIcons, [CONTROLLER] ButtonIcons): Auto / Xbox / PlayStation / Keyboard / Off
    void __fastcall IconsDraw(void* w, void*)
    {
        static const char* const names[] = { "Auto", "Xbox", "PlayStation", "Keyboard", "Off" };
        Printf(Field(w, 0x2C), "%s", "Button Icons");
        Printf(Field(w, 0x30), "%s", names[std::clamp(nButtonIcons, 0, 4)]);
    }
    void __fastcall IconsAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            nButtonIcons = (nButtonIcons + (msg == PAD_RIGHT ? 1 : 4)) % 5;
            SaveIni("CONTROLLER", "ButtonIcons", nButtonIcons);
            Blink(w, msg);
        }
        VCall(w, 3);
    }

    // stick dead zones 0..90 % as the INI (ComVars fStickDeadzone, [MISC] Left / RightStickDeadzone)
    template <int Stick> void __fastcall DeadDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), Stick ? "Right Stick Dead Zone %d%%" : "Left Stick Dead Zone %d%%", static_cast<int>(lrintf(fStickDeadzone[Stick])));
    }
    template <int Stick> void __fastcall DeadInit(void* w, void*) { SliderInit(w, 0.0f, 90.0f, 1.0f, fStickDeadzone[Stick]); }
    template <int Stick> void __fastcall DeadAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        float v;
        if (SliderMoved(w, msg, v))
        {
            fStickDeadzone[Stick] = static_cast<float>(lrintf(v));
            SaveIni("CONTROLLER", Stick ? "RightStickDeadzone" : "LeftStickDeadzone", static_cast<int>(fStickDeadzone[Stick]));
        }
        VCall(w, 3);
    }

    // Vibration on / off, strength and trigger strength 0..200 % (Rumble.ixx, [CONTROLLER] Rumble / RumbleStrength / TriggerRumble)
    void __fastcall RumbleDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Vibration");
        Printf(Field(w, 0x30), "%s", !RumbleAvailable() ? "n/a" : RumbleEnabled() ? "On" : "Off");
    }
    void __fastcall RumbleAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if ((msg == PAD_LEFT || msg == PAD_RIGHT) && RumbleAvailable())
        {
            RumbleSet(!RumbleEnabled(), RumbleStrength(), RumbleTriggers());
            SaveIni("CONTROLLER", "Rumble", RumbleEnabled() ? 1 : 0);
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    template <bool Triggers> void __fastcall RumbleStrDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), Triggers ? "Trigger Vibration %d%%" : "Vibration Strength %d%%", Triggers ? RumbleTriggers() : RumbleStrength());
    }
    template <bool Triggers> void __fastcall RumbleStrInit(void* w, void*)
    {
        SliderInit(w, 0.0f, 200.0f, 10.0f, static_cast<float>(Triggers ? RumbleTriggers() : RumbleStrength()));
    }
    template <bool Triggers> void __fastcall RumbleStrAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        float v;
        if (SliderMoved(w, msg, v))
        {
            const int n = static_cast<int>(lrintf(v / 10.0f)) * 10;
            RumbleSet(RumbleEnabled(), Triggers ? RumbleStrength() : n, Triggers ? n : RumbleTriggers());
            SaveIni("CONTROLLER", Triggers ? "TriggerRumble" : "RumbleStrength", n);
        }
        VCall(w, 3);
    }

    // DualSense trigger resistance 0..8 (DualSense.ixx, [CONTROLLER] TriggerResistance), felt at once in a race
    void __fastcall ResistDraw(void* w, void*)
    {
        const int v = DualSenseResistanceLevel();
        if (v) Printf(Field(w, 0x2C), "Trigger Resistance %d (PS5)", v);
        else Printf(Field(w, 0x2C), "%s", "Trigger Resistance Off (PS5)");
    }
    void __fastcall ResistInit(void* w, void*) { SliderInit(w, 0.0f, 8.0f, 1.0f, static_cast<float>(DualSenseResistanceLevel())); }
    void __fastcall ResistAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        float v;
        if (SliderMoved(w, msg, v))
        {
            DualSenseSetResistanceLevel(static_cast<int>(lrintf(v)));
            SaveIni("CONTROLLER", "TriggerResistance", DualSenseResistanceLevel());
        }
        VCall(w, 3);
    }

    // ================================================================ 5. Audio Mode: Mono / Stereo / Quad / 5.1
    // The sound library has the whole quad / 5.1 path (2/4/6-channel output, speaker panning, channel order).
    // The game only cuts it off:
    //  - the Audio page's toggle wraps at 0..1 (0x49AB80) and its Draw names only 0 / 1 (0x49ABD0);
    //  - both places that hand g_AudioMode 0x83AA50 to Snd_SetOutputMode 0x721681 pass "!= 0"
    //    (0x486C63 at every world load, 0x46B2DD).
    // The fix lets 0..3 through. The library refuses a mode the sound card probe did not find (cap bytes 0x8B3FFC[mode]),
    // and the row then says so. Applied at the next world load (race or garage), as the game does it.
    uintptr_t fnAudioModeDraw = 0;
    SafetyHookInline shAudioModeDraw;
    void __fastcall AudioModeDraw(void* w, void*)
    {
        shAudioModeDraw.unsafe_thiscall<void>(w);
        const int mode = *reinterpret_cast<const int*>(0x83AA50);
        const bool supported = *reinterpret_cast<const uint8_t*>(0x8B3FFC + std::clamp(mode, 0, 3)) == 1;
        if (mode >= 2) Printf(Field(w, 0x30), "%s%s", mode == 2 ? "Quad" : "5.1", supported ? "" : " (not supported)");
    }
    bool InstallAudioMode()
    {
        if (GetModuleHandleA("BayviewForever.asi")) { DiagNote("OptionsMenu: Audio Mode Quad / 5.1 OFF - BayviewForever.asi is loaded (it has its own surround)"); return false; }
        auto down = hook::pattern("BF 01 00 00 00 EB 0F 3D F1 1B 97 B5");             // 0x49AB98 mov edi, 1 (wrap down)
        auto upw = hook::pattern("47 83 FF 01 7E 02 33 FF 8B 16");                     // 0x49ABA6 cmp edi, 1 (wrap up)
        auto load = hook::pattern("83 E8 00 74 05 6A 01 48 EB 02 6A 00 E8");           // 0x486C63
        auto set = hook::pattern("83 E8 00 74 12 6A 01 48 E8");                        // 0x46B2DD
        auto draw = hook::pattern("56 8B F1 8B 46 2C 68 87 AB 81 28 50 E8");           // 0x49ABD0
        if (down.size() != 1 || upw.size() != 1 || load.size() != 1 || set.size() != 1 || draw.size() != 1) return false;
        injector::WriteMemory<uint8_t>(down.get_first(1), 3, true);                    // mov edi, 3
        injector::WriteMemory<uint8_t>(upw.get_first(3), 3, true);                     // cmp edi, 3
        // push eax (the mode itself) and nop out the rest of the "!= 0" squash; the call follows.
        static const uint8_t pushLoad[12] = { 0x50, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
        static const uint8_t pushSet[8] = { 0x50, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
        injector::WriteMemoryRaw(load.get_first(), const_cast<uint8_t*>(pushLoad), sizeof(pushLoad), true);
        injector::WriteMemoryRaw(set.get_first(), const_cast<uint8_t*>(pushSet), sizeof(pushSet), true);
        shAudioModeDraw = safetyhook::create_inline(draw.get_first(), AudioModeDraw);
        return true;
    }

    // DualSense gyro steering on / off ([CONTROLLER] GyroSteering; range and dead zone only in the INI)
    void __fastcall GyroDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Gyro Steering (PS5)");
        Printf(Field(w, 0x30), "%s", DualSenseGyro() ? "On" : "Off");
    }
    void __fastcall GyroAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == PAD_LEFT || msg == PAD_RIGHT)
        {
            DualSenseSetGyro(!DualSenseGyro());
            SaveIni("CONTROLLER", "GyroSteering", DualSenseGyro() ? 1 : 0);
            Blink(w, msg);
        }
        VCall(w, 3);
    }
    // Render scale 100..200 % in 25 % steps ([DISPLAY] RenderScale, Windowed.ixx). Sets the device's size at the next start.
    // In exclusive fullscreen the display mode is the size.
    void __fastcall ScaleDraw(void* w, void*)
    {
        Printf(Field(w, 0x2C), "%s", "Render Scale");
        if (!WindowedModeRunning()) { Printf(Field(w, 0x30), "%s", "n/a (fullscreen)"); return; }
        Printf(Field(w, 0x30), nScalePending != RenderScaleRunning() ? "%d%% (restart)" : "%d%%", nScalePending);
    }
    void __fastcall ScaleAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if ((msg == PAD_LEFT || msg == PAD_RIGHT) && WindowedModeRunning())
        {
            nScalePending = std::clamp(nScalePending + (msg == PAD_RIGHT ? 25 : -25), 100, 200);
            SaveIni("DISPLAY", "RenderScale", nScalePending);
            Blink(w, msg);
        }
        VCall(w, 3);
    }

    // the screen's Setup (vtable slot 4, also the rebuild path): the added rows, "PLAYER" hidden as the game's Setup does
    void __fastcall AdvSetup(uint8_t* scr, void*)
    {
        advRows = 0;
        // The row's draw and initial value run inside the Add call, so a CamRow is registered before it (pre).
        auto toggle = [scr](void** vt, const CamRowAt* pre = nullptr)
        {
            if (void* w = GameMalloc(0x54))
            {
                reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*, void*, int)>(fnToggleCtor)(w, scr + 0xFC, scr + 0x10C, scr + 0x114, scr + 0x11C, 1);
                *reinterpret_cast<void***>(w) = vt;
                if (pre) camRows[w] = *pre;
                reinterpret_cast<void(__thiscall*)(void*, void*, int)>(fnAddToggle)(scr, w, 1);
                ++advRows;
            }
        };
        auto slider = [scr](void** vt, const CamRowAt* pre = nullptr)
        {
            if (void* w = GameMalloc(0x98))
            {
                reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*, void*, int)>(fnSliderCtor)(w, scr + 0xFC, scr + 0x10C, scr + 0x114, scr + 0x11C, 1);
                *reinterpret_cast<void***>(w) = vt;
                if (pre) camRows[w] = *pre;
                reinterpret_cast<void(__thiscall*)(void*, void*, int)>(fnAddSlider)(scr, w, 1);
                ++advRows;
            }
        };
        auto button = [scr](void** vt)
        {
            if (void* w = GameMalloc(0x38))
            {
                reinterpret_cast<void(__thiscall*)(void*, void*, void*, int)>(fnButtonCtor)(w, scr + 0xFC, scr + 0x10C, 1);
                *reinterpret_cast<void***>(w) = vt;
                reinterpret_cast<int(__thiscall*)(void*, void*)>(fnFeAddDefault)(scr, w);
                ++advRows;
            }
        };
        auto cam = [&toggle, &slider](const CamRow& r, int c)
        {
            const CamRowAt at = { &r, c };
            if (r.toggle) toggle(camToggleVtbl, &at); else slider(camSliderVtbl, &at);
        };
        camRows.clear();
        if (page == PAGE_CONTROLLER)   // Options > Controller: the bindings, then the pad's settings
        {
            button(bindVtbl);
            toggle(iconsVtbl); slider(deadLVtbl); slider(deadRVtbl);
            toggle(rumbleVtbl); slider(rumbleStrVtbl); slider(rumbleTrgVtbl); slider(resistVtbl); toggle(gyroVtbl);
        }
        else if (page == PAGE_FOV)      // base FOV always; the widening only with Dynamic FOV on
        {
            for (int c = 0; c < kCamCount; ++c)
            {
                cam(kFovBase, c);
                if (DynFovEnabled()) { cam(kFovDyn, c); cam(kFovWiden, c); }
            }
            if (DynFovEnabled()) { cam(kFovFull, 0); cam(kFovSmooth, 0); cam(kFovDip, 0); cam(kFovDipAmt, 0); }
        }
        else if (page == PAGE_SHAKE)
        {
            for (int c = 0; c < kCamCount; ++c) { cam(kShakeOn, c); cam(kShakeAmt, c); }
            cam(kShakeFull, 0); cam(kShakeFreq, 0); cam(kShakeIdle, 0);
        }
        else            // Display > Advanced: picture and timing, the camera, the HUD (only with FixHUD: the HUD layout hooks)
        {
            displays = ListDisplays();
            if (nModePending < 0) { nModePending = WindowedModeAtStart(); nMonitorPending = MonitorAtStart(); }
            if (nScalePending < 0) { CIniReader ini(WSF_INI); nScalePending = std::clamp(ini.ReadInteger("DISPLAY", "RenderScale", 100) / 25 * 25, 100, 200); }
            toggle(modeVtbl); toggle(monitorVtbl); toggle(scaleVtbl);
            toggle(gammaVtbl); toggle(fpsVtbl); toggle(pacingVtbl); toggle(smaaVtbl);
            fovRow = shakeRow = shakeSetRow = 0;
            if (DynFovAvailable())
            {
                toggle(dynFovVtbl); button(fovSubVtbl); fovRow = advRows;
                toggle(shakeVtbl); shakeRow = advRows;
                if (CamShakeEnabled()) { button(shakeSubVtbl); shakeSetRow = advRows; }
            }
            if (HudLayoutActive()) { slider(hudScaleVtbl); slider(hudSafeVtbl); }
        }
        const uint32_t player = reinterpret_cast<uint32_t(__cdecl*)(const char*)>(fnHashUpper)(playerName);
        reinterpret_cast<void(__cdecl*)(void*)>(fnSetInvisible)(reinterpret_cast<void*(__cdecl*)(const char*, uint32_t)>(fnFindObject)(customizePkg, player));
    }
    void Header(uint8_t* scr)
    {
        void* str = FindString(*reinterpret_cast<const char**>(scr + 4), HEADER_TEXT);
        if (page == PAGE_ADVANCED) SetLanguageHash(str, WORD_ADVANCED);
        else Printf(str, "%s", page == PAGE_CONTROLLER ? "Controller" : page == PAGE_FOV ? "FOV Settings" : "Camera Shake Settings");
    }
    // The game's own rebuild of an options page (UIOptionsScreen sends it, 0x49C85E): the base removes every row and
    // runs Setup again (0x556332). Then the scroll bar gets the new length and the cursor goes to the given row.
    constexpr uint32_t REBUILD = 0xAF0BBD92;
    void Rebuild(uint8_t* scr, Page p, int row)
    {
        page = p;
        reinterpret_cast<void(__thiscall*)(void*, uint32_t, void*, uint32_t, uint32_t)>(fnBaseNotify)(scr, REBUILD, nullptr, 0, 0);
        Header(scr);
        reinterpret_cast<void(__thiscall*)(void*, int, int, int)>(fnScrollUpdate)(scr + 0x6C, 8, advRows, 1);
        reinterpret_cast<void(__thiscall*)(void*, int)>(fnSetInitialOption)(scr, std::clamp(row, 1, std::max(advRows, 1)));
    }

    // The Advanced and Controller pages as the game's Customize page, except for where Back leads:
    //  - Advanced page: back to the Display page it was opened from.
    //  - Controller page: back to the Options main menu. "Bindings" opens the controls page.
    void NotifyAsGame(uint8_t* scr, uint32_t msg, void* obj, uint32_t a, uint32_t b)
    {
        auto base = [&]() { reinterpret_cast<void(__thiscall*)(void*, uint32_t, void*, uint32_t, uint32_t)>(fnBaseNotify)(scr, msg, obj, a, b); };
        const uint32_t why = *reinterpret_cast<uint32_t*>(scr + 0x138);
        if (page == PAGE_CONTROLLER && msg == FORWARD_END && (why == PAD_BACK || why == Button_Pressed))
        {
            base();
            FlushIni();
            SwitchPackages(*reinterpret_cast<const char**>(scr + 4), why == PAD_BACK ? optionsMainPkg : controlsPkg);
            return;
        }
        if (msg == FORWARD_END && why == PAD_BACK && returnPkg[0])
        {
            base();
            FlushIni();
            focusAdvRow = true;
            SwitchPackages(*reinterpret_cast<const char**>(scr + 4), returnPkg);
            return;
        }
        reinterpret_cast<void(__thiscall*)(void*, uint32_t, void*, uint32_t, uint32_t)>(fnCustomizeNotify)(scr, msg, obj, a, b);
    }
    // On Back the package fades the screen out (script FADE_OUT on the root object, 0x49C5D8).
    // When the fade ends (FORWARD_END) and Back is the stored reason, the game leaves the page.
    constexpr uint32_t ROOT_OBJ = 0x47FF4E7C, FADE_OUT = 0xDE6EFF34;
    uintptr_t fnSetScript = 0;            // 0x537C60 FEngSetScript(pkg, object, script, restart)
    uint32_t idleScript = 0;              // the root's script while the page is shown
    uint32_t RootScript()                 // FEObject +0x54: current script, script +0x30: its name hash
    {
        const uint8_t* root = reinterpret_cast<const uint8_t*(__cdecl*)(const char*, uint32_t)>(fnFindObject)(customizePkg, ROOT_OBJ);
        const uint8_t* cur = root ? *reinterpret_cast<const uint8_t* const*>(root + 0x54) : nullptr;
        return cur ? *reinterpret_cast<const uint32_t*>(cur + 0x30) : 0;
    }
    void ShowAgain()                      // stops a running fade-out and shows the page again
    {
        if (fnSetScript && idleScript && RootScript() == FADE_OUT)
            reinterpret_cast<void(__cdecl*)(const char*, uint32_t, uint32_t, bool)>(fnSetScript)(customizePkg, ROOT_OBJ, idleScript, true);
    }
    // NotificationMessage (slot 2)
    //  - FOV / Camera Shake page: Back returns to the Advanced page at once, the cursor on the row that opened it.
    //    The stored reason is cleared and the fade-out is undone, so the page is not left.
    //  - A row that asked for another page (pendingPage) gets it after the message, since the rebuild deletes the row.
    //  - Everything else goes to NotifyAsGame.
    void __fastcall AdvNotify(uint8_t* scr, void*, uint32_t msg, void* obj, uint32_t a, uint32_t b)
    {
        if (const uint32_t s = RootScript(); s && s != FADE_OUT) idleScript = s;
        uint32_t& why = *reinterpret_cast<uint32_t*>(scr + 0x138);   // the stored reason, set by the base on Back and press
        if ((page == PAGE_FOV || page == PAGE_SHAKE) && msg == PAD_BACK)
        {
            reinterpret_cast<void(__thiscall*)(void*, uint32_t, void*, uint32_t, uint32_t)>(fnBaseNotify)(scr, msg, obj, a, b);
            Rebuild(scr, PAGE_ADVANCED, page == PAGE_FOV ? fovRow : shakeSetRow);
            why = 0;
            ShowAgain();
            return;
        }
        if (msg == FORWARD_END && why == 0 && RootScript() == FADE_OUT)   // the fade-out started only after that Back
        {
            ShowAgain();
            return;
        }
        pendingPage = -1;
        NotifyAsGame(scr, msg, obj, a, b);
        if (pendingPage >= 0)
        {
            const Page p = static_cast<Page>(pendingPage);
            pendingPage = -1;
            Rebuild(scr, p, pendingRow);
        }
    }
    // ScreenFactory creator of UI_PC_Customize_Options.fng. Builds the fix's screen right after the Advanced button was pressed,
    // or when the Options main menu's "Controller" (entry 4) opens it. The game opens the Customize page only for entry 1.
    void* __cdecl AdvCreate(void* data)
    {
        // Entry 4 decides on its own. Display > Advanced is reached only with entries 0..3, so a stale advPending must not win.
        const bool ctrl = pOptionIndex && *pOptionIndex == 4;
        if (!advPending && !ctrl) return reinterpret_cast<void*(__cdecl*)(void*)>(fnOrigCreate)(data);
        advPending = false;
        page = ctrl ? PAGE_CONTROLLER : PAGE_ADVANCED;
        uint8_t* s = static_cast<uint8_t*>(GameMalloc(0x14C));
        if (!s) return nullptr;
        // as the game's ctor 0x4CF660
        reinterpret_cast<void(__thiscall*)(void*, void*)>(fnMenuCtor)(s, data);
        *reinterpret_cast<void***>(s) = screenVtbl;
        *reinterpret_cast<int*>(s + 0x134) = 8;
        AdvSetup(s, nullptr);
        const char* pkg = *reinterpret_cast<const char**>(s + 4);
        Header(s);
        reinterpret_cast<void(__thiscall*)(void*, int, int, int)>(fnScrollUpdate)(s + 0x6C, 8, advRows, 1);
        reinterpret_cast<void(__thiscall*)(void*, int)>(fnSetInitialOption)(s, 0);
        if (fnPlatformCall && *pPlatform == 8)
            reinterpret_cast<void(__thiscall*)(void*, uint32_t, const char*)>(fnPlatformCall)(*pPlatformObj, *reinterpret_cast<uint32_t*>(s + 0x20) | 0x4000, pkg);
        return s;
    }

    // the "Advanced" button (Customize button vtable copy): slot 1 Act (thiscall pkg, msg), slot 3 Draw
    void __fastcall AdvButtonAct(void* w, void*, const char* pkg, uint32_t msg)
    {
        if (msg == Button_Pressed) { strncpy_s(returnPkg, pkg, _TRUNCATE); advPending = true; }
        else if (msg == PAD_BACK) advPending = false;              // the base routes Back to the focused row too
        reinterpret_cast<void(__thiscall*)(void*, const char*, uint32_t)>(fnCustomizeAct)(w, pkg, msg);   // FORWARD, then the game switches
    }
    void __fastcall AdvButtonDraw(void* w, void*)
    {
        SetLanguageHash(Field(w, 0x2C), WORD_ADVANCED);
    }
    // replaces the Display page's AddButtonOption(Default Settings) call (thiscall screen, widget; returns the 1-based row)
    int AddDisplayRows(uint8_t* scr, void* defaultButton, uintptr_t addButton)
    {
        advPending = false;                                         // the page is (re)built: no switch is pending
        auto add = [addButton, scr](void* w) { return reinterpret_cast<int(__thiscall*)(void*, void*)>(addButton)(scr, w); };
        int ourRow = 0;
        if (*reinterpret_cast<int*>(scr + 0x12C) <= 11)             // row slots: pause 11, front end 13
            if (void* w = GameMalloc(0x38))
            {
                reinterpret_cast<void(__thiscall*)(void*, void*, void*, int)>(fnButtonCtor)(w, scr + 0xFC, scr + 0x10C, 1);
                *reinterpret_cast<void***>(w) = buttonVtbl;
                ourRow = add(w);
            }
        const int r = add(defaultButton);
        if (focusAdvRow && ourRow) reinterpret_cast<void(__thiscall*)(void*, int)>(fnSetInitialOption)(scr, ourRow);   // Setup's own call then does nothing
        focusAdvRow = false;
        return r;
    }
    int __fastcall FeAddDefault(uint8_t* scr, void*, void* w) { return AddDisplayRows(scr, w, fnFeAddDefault); }
    int __fastcall PauseAddDefault(uint8_t* scr, void*, void* w) { return AddDisplayRows(scr, w, fnPauseAddDefault); }
}

class OptionsMenu
{
public:
    OptionsMenu()
    {
        WFP::onInitEvent() += []()
        {
            using namespace OM;
            CIniReader iniReader(WSF_INI);
            nAnisotropy = std::clamp(iniReader.ReadInteger("GRAPHICS", "AnisotropyLevel", 16), 2, 16);
            nBrightness = std::clamp(iniReader.ReadInteger("GRAPHICS", "Brightness", 100) / 5 * 5, 50, 150);
            nGamma = std::clamp(static_cast<int>(lrintf(iniReader.ReadFloat("GRAPHICS", "Gamma", 2.2f) * 10.0f)), 16, 28);

            auto pRows = hook::pattern("A1 ? ? ? ? 85 C0 74 5C 68 98 00 00 00 E8 ? ? ? ? 8B F8 83 C4 04 89 7C 24 0C 85 FF C7 44 24 18 15 00 00 00 74 2D 6A 01 8D 8E 1C 01 00 00 51 8D 96 14 01 00 00 52 8D 86 0C 01 00 00 50 8D 8E FC 00 00 00 51 8B CF E8 ? ? ? ? C7 07 ? ? ? ? EB 02 33 FF 6A 01 57 8B CE 89 6C 24 20 E8 ? ? ? ? 6A 54 E8 ? ? ? ? 8B F8 83 C4 04 89 7C 24 0C 85 FF C7 44 24 18 16 00 00 00 74 2D 6A 01 8D 96 1C 01 00 00 52 8D 86 14 01 00 00 50 8D 8E 0C 01 00 00 51 8D 96 FC 00 00 00 52 8B CF E8 ? ? ? ? C7 07 ? ? ? ? EB 02 33 FF 6A 01 57 8B CE 89 6C 24 20 E8");   // 0x4B6D6C
            auto pDraw = hook::pattern("8B 41 2C 68 8F 0B A5 61 50 E8");                                      // 0x49B840 Texture Filtering Draw
            auto pPrintf = hook::pattern("8B 44 24 04 85 C0 74 14 8B 54 24 08 8D 4C 24 0C 51 52 50 E8");       // 0x537BE0 FEngPrintf
            auto pUpload = hook::pattern("8B 46 1C 8B 88 9C 00 00 00 3B CB 74 4D A1");                        // 0x5D2079 eEffect::Init filter upload
            auto pEffectTab = hook::pattern("8B 0C B5 ? ? ? ? 56 E8 ? ? ? ? 46 83 FE 16 7E ED");               // 0x5D2480 effect table
            PatternCheck filter("OptionsMenu");
            filter.Need(pRows, "Texture Filtering row"); filter.Need(pDraw, "Texture Filtering text"); filter.Need(pPrintf, "FEngPrintf");
            filter.Need(pUpload, "texture filter upload"); filter.Need(pEffectTab, "effect table");
            if (!filter.Ok())
            {
                const std::string missing = filter.List("\n- ");
                DiagNote("OptionsMenu: OFF - this SPEED2.EXE is not v1.2 US, not found:%s", missing.c_str());
                MessageBoxA(nullptr, ("This SPEED2.EXE is not the one the menu options were made for (v1.2 US). Not found:" + missing +
                    "\n\nThe Texture Filtering / Anisotropy options stay as in the game.").c_str(),
                    "NFSU2UltimateFix - Options", MB_ICONWARNING | MB_OK | MB_TOPMOST);
                return;
            }

            uint8_t* rows = pRows.get_first<uint8_t>();
            pFilterMax   = *reinterpret_cast<int**>(rows + 0x01);                                         // 0x876530
            fnMalloc     = injector::GetBranchDestination(rows + 0x0E).as_int();                          // 0x575620
            fnSliderCtor = injector::GetBranchDestination(rows + 0x48).as_int();                          // 0x51E840
            void** gameSlider = *reinterpret_cast<void***>(rows + 0x4F);                                  // 0x791FC8 DOTextureFiltering
            fnAddSlider  = injector::GetBranchDestination(rows + 0x60).as_int();                          // 0x54F410
            fnToggleCtor = injector::GetBranchDestination(rows + 0xA1).as_int();                          // 0x51E230
            void** gameToggle = *reinterpret_cast<void***>(rows + 0xA8);                                  // 0x792018 DOVSync
            fnAddToggle  = injector::GetBranchDestination(rows + 0xB9).as_int();                          // 0x54EF30
            resumeRows   = reinterpret_cast<uintptr_t>(rows + 0x65);                                      // 0x4B6DD1
            fnSetLanguageHash = injector::GetBranchDestination(pDraw.get_first<uint8_t>(9)).as_int();     // 0x50C900
            fnPrintf     = reinterpret_cast<uintptr_t>(pPrintf.get_first());
            uint8_t* up  = pUpload.get_first<uint8_t>();
            pTextureFiltering = *reinterpret_cast<int**>(up + 0x0E);                                      // 0x870D18
            pVendor      = *reinterpret_cast<uint32_t**>(up + 0x36);                                      // 0x86C548
            fnMagLevel   = injector::GetBranchDestination(up + 0x75).as_int();                            // 0x5BE560
            pMaxAniso    = *reinterpret_cast<uint32_t**>(up + 0xAC);                                      // 0x86E634
            pEffects     = *pEffectTab.get_first<uintptr_t*>(3);                                          // 0x86EB28
            fnSliderSetCur = injector::GetBranchDestination(reinterpret_cast<uint8_t*>(gameSlider[17]) + 0x2A).as_int();   // 0x4FF550 (from 0x49B860)

            for (int i = 0; i < 17; ++i) toggleVtbl[i] = gameToggle[i];
            toggleVtbl[1] = reinterpret_cast<void*>(&FilterAct);
            toggleVtbl[3] = reinterpret_cast<void*>(&FilterDraw);
            for (int i = 0; i < 19; ++i) sliderVtbl[i] = gameSlider[i];
            sliderVtbl[1] = reinterpret_cast<void*>(&AnisoAct);
            sliderVtbl[3] = reinterpret_cast<void*>(&AnisoDraw);
            sliderVtbl[17] = reinterpret_cast<void*>(&AnisoInit);
            for (int i = 0; i < 19; ++i) brightVtbl[i] = gameSlider[i];
            brightVtbl[1] = reinterpret_cast<void*>(&BrightAct);
            brightVtbl[3] = reinterpret_cast<void*>(&BrightDraw);
            brightVtbl[17] = reinterpret_cast<void*>(&BrightInit);
            WFP::onEndScene() += []() { OM::BrightnessPass(); };
            WFP::onBeforeReset() += []() { OM::ReleasePass(); };

            injector::MakeJMP(rows, RowsStub, true);

            WFP::onGameProcessEvent() += []()
            {
                OM::ApplyFilter();
                if (!OM::iniPending.empty() && GetTickCount() - OM::iniChanged >= 1000) OM::FlushIni();   // a second after the last change
            };
            WFP::onShutdownEvent() += []() { OM::FlushIni(); };   // last resort (DLL detach): a value changed right before closing
            DiagNote("OptionsMenu: Texture Filtering as Off / Trilinear / Anisotropic + Anisotropy slider, applied at once (AnisotropyLevel %d); Brightness %d %%, Gamma %d.%d", nAnisotropy, nBrightness, nGamma / 10, nGamma % 10);

            // ---- 2. the Advanced page ----
            auto pFeDisplay = hook::pattern("6A 38 89 9F 98 00 00 00 E8 ? ? ? ? 8B F8 83 C4 04 89 7C 24 10 85 FF C7 44 24 1C 02 00 00 00 74 ? 6A 01 8D 96 0C 01 00 00 52 8D 86 FC 00 00 00 50 8B CF E8 ? ? ? ? C7 07 ? ? ? ? EB 02 33 FF 57 8B CE 89 6C 24 20 E8 ? ? ? ? 6A 38 E8 ? ? ? ? 8B F8 83 C4 04 89 7C 24 10 85 FF C7 44 24 1C 03 00 00 00 74 ? 6A 01 8D 8E 0C 01 00 00 51 8D 96 FC 00 00 00 52 8B CF E8 ? ? ? ? C7 07 ? ? ? ? EB 02 33 FF 57 8B CE 89 6C 24 20 E8");   // 0x4B725A
            auto pPauseDisplay = hook::pattern("6A 38 89 9F 98 00 00 00 E8 ? ? ? ? 8B F8 83 C4 04 89 7C 24 0C 85 FF C7 44 24 18 02 00 00 00 74 ? 6A 01 8D 96 0C 01 00 00 52 8D 86 FC 00 00 00 50 8B CF E8 ? ? ? ? C7 07 ? ? ? ? EB 02 33 FF 83 CB FF 57 8B CE 89 5C 24 1C E8 ? ? ? ? 6A 38 E8 ? ? ? ? 8B F8 83 C4 04 89 7C 24 0C 85 FF C7 44 24 18 03 00 00 00 74 ? 6A 01 8D 8E 0C 01 00 00 51 8D 96 FC 00 00 00 52 8B CF E8 ? ? ? ? C7 07 ? ? ? ? EB 02 33 FF 57 8B CE 89 5C 24 1C E8");   // 0x4C3835
            auto pFactory = hook::pattern("BE ? ? ? ? 8B 56 FC 83 C9 FF 85 D2");                                             // 0x50B79C
            auto pCtor = hook::pattern("8B 44 24 14 56 8B F1 50 89 74 24 08 E8 ? ? ? ? 8B CE C7 44 24 10 00 00 00 00 C7 06 ? ? ? ? C7 86 34 01 00 00 08 00 00 00 E8 ? ? ? ? 8B 46 04 68 E9 E1 1F 38 68 4C B4 AD 42 50 E8 ? ? ? ? 83 C4 08 50 E8 ? ? ? ? 83 C4 08 6A 01 6A 16 6A 08 8D 4E 6C E8 ? ? ? ? 6A 00 8B CE E8");   // 0x4CF676
            auto pTail = hook::pattern("6A 01 57 8B CE 89 6C 24 20 E8 ? ? ? ? 68 ? ? ? ? E8 ? ? ? ? 50 68 ? ? ? ? E8 ? ? ? ? 50 E8");   // 0x4B6E1C
            auto pNotify = hook::pattern("E8 ? ? ? ? 81 FF 64 B3 1A 91 74 ? 81 FF D1 E1 FD E1 75 ? 81 BE 38 01 00 00 64 B3 1A 91 75 ? A1 ? ? ? ? 85 C0 74 ? 83 38 06");   // 0x49C55A
            PatternCheck adv("OptionsMenu Advanced page");
            adv.Need(pFeDisplay, "Display page (front end)"); adv.Need(pPauseDisplay, "Display page (pause)"); adv.Need(pFactory, "screen factory");
            adv.Need(pCtor, "Customize screen"); adv.Need(pTail, "Customize rows end");
            adv.Need(pNotify, "Customize back");
            if (adv.Ok())
            {
                uint8_t* c = pCtor.get_first<uint8_t>();
                fnMenuCtor = injector::GetBranchDestination(c + 0x0C).as_int();                                          // 0x552780
                void** gameScreen = *reinterpret_cast<void***>(c + 0x1D);                                                // 0x795E00
                fnFindString = injector::GetBranchDestination(c + 0x3E).as_int();                                        // 0x537A10
                fnScrollUpdate = injector::GetBranchDestination(c + 0x58).as_int();                                      // 0x538080
                fnSetInitialOption = injector::GetBranchDestination(c + 0x61).as_int();                                  // 0x539650
                if (c[0x66] == 0x83 && c[0x67] == 0x3D && c[0x83] == 0xE8)                                               // 0x4CF6DC: if ([0x850078] == 8) ...
                {
                    pPlatform = *reinterpret_cast<uint32_t**>(c + 0x68);
                    pPlatformObj = *reinterpret_cast<void***>(c + 0x78);
                    fnPlatformCall = injector::GetBranchDestination(c + 0x83).as_int();                                  // 0x54E6E0
                }
                uint8_t* t = pTail.get_first<uint8_t>();
                playerName = *reinterpret_cast<const char**>(t + 0x0F);                                                  // "PLAYER"
                fnHashUpper = injector::GetBranchDestination(t + 0x13).as_int();                                         // 0x505450
                customizePkg = *reinterpret_cast<const char**>(t + 0x1A);                                                // "UI_PC_Customize_Options.fng"
                fnFindObject = injector::GetBranchDestination(t + 0x1E).as_int();                                        // 0x5379C0
                fnSetInvisible = injector::GetBranchDestination(t + 0x24).as_int();                                      // 0x50CA00
                uint8_t* n = pNotify.get_first<uint8_t>();
                fnBaseNotify = injector::GetBranchDestination(n).as_int();                                               // 0x556020
                fnSwitchPackages = injector::GetBranchDestination(n + 0x3A).as_int();                                    // 0x537980
                fnCustomizeNotify = reinterpret_cast<uintptr_t>(gameScreen[2]);                                          // 0x49C540
                if (n[0x89] == 0xE8 && *reinterpret_cast<uint32_t*>(n + 0x7F) == FADE_OUT)                              // 0x49C5E3
                    fnSetScript = injector::GetBranchDestination(n + 0x89).as_int();                                     // 0x537C60
                uint8_t* fd = pFeDisplay.get_first<uint8_t>();
                fnButtonCtor = injector::GetBranchDestination(fd + 0x34).as_int();                                       // 0x51DFC0
                void** gameButton = *reinterpret_cast<void***>(fd + 0x3B);                                               // 0x792060 Customize
                for (int i = 0; i < 16; ++i) buttonVtbl[i] = gameButton[i];
                fnCustomizeAct = reinterpret_cast<uintptr_t>(gameButton[1]);                                             // 0x49B930
                buttonVtbl[1] = reinterpret_cast<void*>(&AdvButtonAct);
                buttonVtbl[3] = reinterpret_cast<void*>(&AdvButtonDraw);

                // the package's ScreenFactory record (stride 0x1C: +0 name, +4 Create)
                uint8_t* f = pFactory.get_first<uint8_t>();
                uintptr_t rec = *reinterpret_cast<uintptr_t*>(f + 1);                                                    // 0x7F7DCC = &record[0].Create
                const uintptr_t end = (f[0x3C] == 0x81 && f[0x3D] == 0xFE) ? *reinterpret_cast<uintptr_t*>(f + 0x3E) : rec + 0x1C * 400;   // 0x7F917C
                for (; rec < end; rec += 0x1C)
                {
                    const char* name = *reinterpret_cast<const char**>(rec - 4);
                    if (name && !_stricmp(name, customizePkg)) { pCreate = reinterpret_cast<uintptr_t*>(rec); break; }
                }
                if (!pCreate) adv.Miss("screen factory record");
            }
            if (!adv.Ok())
            {
                const std::string miss2 = adv.List("\n- ");
                DiagNote("OptionsMenu: Advanced page OFF - not found:%s", miss2.c_str());
                MessageBoxA(nullptr, ("This SPEED2.EXE is not the one the menu options were made for (v1.2 US). Not found:" + miss2 +
                    "\n\nThe Advanced options page stays off (the INI settings still work).").c_str(),
                    "NFSU2UltimateFix - Options", MB_ICONWARNING | MB_OK | MB_TOPMOST);
                return;
            }
            void** gameScreen = *reinterpret_cast<void***>(pCtor.get_first<uint8_t>(0x1D));
            for (int i = 0; i < 5; ++i) screenVtbl[i] = gameScreen[i];
            screenVtbl[2] = reinterpret_cast<void*>(&AdvNotify);
            screenVtbl[4] = reinterpret_cast<void*>(&AdvSetup);
            for (int i = 0; i < 17; ++i) fpsVtbl[i] = pacingVtbl[i] = toggleVtbl[i];
            fpsVtbl[1] = reinterpret_cast<void*>(&FpsAct); fpsVtbl[3] = reinterpret_cast<void*>(&FpsDraw);
            for (int i = 0; i < 17; ++i) gammaVtbl[i] = toggleVtbl[i];
            gammaVtbl[1] = reinterpret_cast<void*>(&GammaAct); gammaVtbl[3] = reinterpret_cast<void*>(&GammaDraw);
            for (int i = 0; i < 19; ++i) hudScaleVtbl[i] = hudSafeVtbl[i] = sliderVtbl[i];
            hudScaleVtbl[1] = reinterpret_cast<void*>(&HudScaleAct); hudScaleVtbl[3] = reinterpret_cast<void*>(&HudScaleDraw); hudScaleVtbl[17] = reinterpret_cast<void*>(&HudScaleInit);
            hudSafeVtbl[1] = reinterpret_cast<void*>(&HudSafeAct); hudSafeVtbl[3] = reinterpret_cast<void*>(&HudSafeDraw); hudSafeVtbl[17] = reinterpret_cast<void*>(&HudSafeInit);
            pacingVtbl[1] = reinterpret_cast<void*>(&PacingAct); pacingVtbl[3] = reinterpret_cast<void*>(&PacingDraw);
            for (int i = 0; i < 17; ++i) smaaVtbl[i] = toggleVtbl[i];
            smaaVtbl[1] = reinterpret_cast<void*>(&SmaaAct); smaaVtbl[3] = reinterpret_cast<void*>(&SmaaDraw);
            for (int i = 0; i < 17; ++i) dynFovVtbl[i] = toggleVtbl[i];
            dynFovVtbl[1] = reinterpret_cast<void*>(&DynFovAct); dynFovVtbl[3] = reinterpret_cast<void*>(&DynFovDraw);
            for (int i = 0; i < 17; ++i) shakeVtbl[i] = toggleVtbl[i];
            shakeVtbl[1] = reinterpret_cast<void*>(&ShakeAct); shakeVtbl[3] = reinterpret_cast<void*>(&ShakeDraw);
            for (int i = 0; i < 17; ++i) modeVtbl[i] = monitorVtbl[i] = toggleVtbl[i];
            modeVtbl[1] = reinterpret_cast<void*>(&ModeAct); modeVtbl[3] = reinterpret_cast<void*>(&ModeDraw);
            monitorVtbl[1] = reinterpret_cast<void*>(&MonitorAct); monitorVtbl[3] = reinterpret_cast<void*>(&MonitorDraw);
            auto copyToggle = [](void** vt, void* act, void* draw) { for (int i = 0; i < 17; ++i) vt[i] = toggleVtbl[i]; vt[1] = act; vt[3] = draw; };
            auto copySlider = [](void** vt, void* act, void* draw, void* init)
            {
                for (int i = 0; i < 19; ++i) vt[i] = sliderVtbl[i];
                vt[1] = act; vt[3] = draw; vt[17] = init;
            };
            for (int i = 0; i < 16; ++i) bindVtbl[i] = buttonVtbl[i];
            bindVtbl[1] = reinterpret_cast<void*>(&BindAct); bindVtbl[3] = reinterpret_cast<void*>(&BindDraw);
            for (int i = 0; i < 16; ++i) fovSubVtbl[i] = shakeSubVtbl[i] = buttonVtbl[i];
            fovSubVtbl[1] = reinterpret_cast<void*>(&SubAct<PAGE_FOV>); fovSubVtbl[3] = reinterpret_cast<void*>(&SubDraw<PAGE_FOV>);
            shakeSubVtbl[1] = reinterpret_cast<void*>(&SubAct<PAGE_SHAKE>); shakeSubVtbl[3] = reinterpret_cast<void*>(&SubDraw<PAGE_SHAKE>);
            copyToggle(camToggleVtbl, reinterpret_cast<void*>(&CamToggleAct), reinterpret_cast<void*>(&CamToggleDraw));
            copySlider(camSliderVtbl, reinterpret_cast<void*>(&CamSliderAct), reinterpret_cast<void*>(&CamSliderDraw), reinterpret_cast<void*>(&CamSliderInit));
            copyToggle(iconsVtbl, reinterpret_cast<void*>(&IconsAct), reinterpret_cast<void*>(&IconsDraw));
            copyToggle(rumbleVtbl, reinterpret_cast<void*>(&RumbleAct), reinterpret_cast<void*>(&RumbleDraw));
            copySlider(deadLVtbl, reinterpret_cast<void*>(&DeadAct<0>), reinterpret_cast<void*>(&DeadDraw<0>), reinterpret_cast<void*>(&DeadInit<0>));
            copySlider(deadRVtbl, reinterpret_cast<void*>(&DeadAct<1>), reinterpret_cast<void*>(&DeadDraw<1>), reinterpret_cast<void*>(&DeadInit<1>));
            copySlider(rumbleStrVtbl, reinterpret_cast<void*>(&RumbleStrAct<false>), reinterpret_cast<void*>(&RumbleStrDraw<false>), reinterpret_cast<void*>(&RumbleStrInit<false>));
            copySlider(rumbleTrgVtbl, reinterpret_cast<void*>(&RumbleStrAct<true>), reinterpret_cast<void*>(&RumbleStrDraw<true>), reinterpret_cast<void*>(&RumbleStrInit<true>));
            copySlider(resistVtbl, reinterpret_cast<void*>(&ResistAct), reinterpret_cast<void*>(&ResistDraw), reinterpret_cast<void*>(&ResistInit));
            copyToggle(gyroVtbl, reinterpret_cast<void*>(&GyroAct), reinterpret_cast<void*>(&GyroDraw));
            DiagNote(InstallAudioMode() ? "OptionsMenu: Audio Mode Mono / Stereo / Quad / 5.1 on the Audio page (applied at the next world load)"
                                        : "OptionsMenu: Audio Mode stays Mono / Stereo - the sound code is not the game's v1.2 code");
            copyToggle(scaleVtbl, reinterpret_cast<void*>(&ScaleAct), reinterpret_cast<void*>(&ScaleDraw));

            fnOrigCreate = *pCreate;                                                                                     // 0x4E36B0 (or a plugin hooked earlier)
            injector::WriteMemory<uintptr_t>(pCreate, reinterpret_cast<uintptr_t>(&AdvCreate), true);
            uint8_t* fe = pFeDisplay.get_first<uint8_t>(0x93);                                                           // 0x4B72ED
            fnFeAddDefault = injector::GetBranchDestination(fe).as_int();                                                // 0x54EE40 (or a plugin hooked earlier)
            injector::MakeCALL(fe, FeAddDefault, true);
            uint8_t* pa = pPauseDisplay.get_first<uint8_t>(0x96);                                                        // 0x4C38CB
            fnPauseAddDefault = injector::GetBranchDestination(pa).as_int();
            injector::MakeCALL(pa, PauseAddDefault, true);
            DiagNote("OptionsMenu: Advanced page (Display Mode, Monitor, Render Scale, Gamma, FPS Limit, Frame Pacing, SMAA, Dynamic FOV + FOV Settings, Camera Shake + its settings, HUD Size, HUD Safe Zone) from the Display options, front end and pause");

            // ---- The Controller page: Options main menu entry 4 opens it instead of the controls page,
            // and the controls page's Back returns to it (v1.2: the two package pushes and the entry variable are checked).
            const bool ok = *reinterpret_cast<const uint8_t*>(0x4B61A5) == 0x68 && *reinterpret_cast<const uint8_t*>(0x4F97DF) == 0x68 &&
                            *reinterpret_cast<const uint8_t*>(0x4B6173) == 0xA1 && *reinterpret_cast<int* const*>(0x4B6174) == reinterpret_cast<int*>(0x83AA04);
            const char* ctl = ok ? *reinterpret_cast<const char* const*>(0x4B61A6) : nullptr;
            const char* mainPkg = ok ? *reinterpret_cast<const char* const*>(0x4F97E0) : nullptr;
            if (ctl && mainPkg && !_stricmp(ctl, "UI_Options_PC_Controller.fng") && !_stricmp(mainPkg, "UI_OptionsMain.fng"))
            {
                controlsPkg = ctl; optionsMainPkg = mainPkg;
                pOptionIndex = reinterpret_cast<int*>(0x83AA04);
                injector::WriteMemory<const char*>(0x4B61A6, customizePkg, true);
                injector::WriteMemory<const char*>(0x4F97E0, customizePkg, true);
                DiagNote("OptionsMenu: Controller page (Bindings, Button Icons, dead zones, vibration) from Options > Controller");
            }
            else DiagNote("OptionsMenu: Controller page OFF - Options > Controller is not the game's v1.2 code (another plugin?)");
        };
    }
} OptionsMenu;
