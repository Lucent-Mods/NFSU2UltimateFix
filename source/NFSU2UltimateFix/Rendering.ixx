module;

#include <stdafx.h>

export module Rendering;

import ComVars;
import Diagnostics;
import Resolution;

// Movie colours ([MOVIES] VideoColors)
//  - The game converts movie YUV to RGB on the CPU (0x700150, MMX) through three tables built once by 0x7004F7.
//  - Y table 0x8149E0 holds (Y, Y, Y, 255). Cb table 0x8151E0 holds (1.772, -0.344, 0, 0) x (c - 128).
//    Cr table 0x8159E0 holds (0, -0.714, 1.402, 0) x (c - 128). A pixel is the saturated sum of the three.
//  - The game treats Y as full range, but VP6 stores black at 16 and white at 235. Black shows as dark grey.
//  - The hook rebuilds the tables after the game's builder: Y as (Y - 16) x 255 / 219, colour terms x 255 / 224.
//    1 = BT.601 weights, 2 = BT.709 weights, 0 = game tables unchanged.
namespace VideoColors
{
    int nMode = 1;
    SafetyHookInline shBuild = {};
    void Rebuild()
    {
        if (!nMode) return;
        const bool bt709 = nMode == 2;
        const float kr = bt709 ? 1.5748f : 1.402f, kgr = bt709 ? -0.468124f : -0.714136f, kgb = bt709 ? -0.187324f : -0.344136f, kb = bt709 ? 1.8556f : 1.772f;
        const float c = 255.0f / 224.0f;
        int16_t* y = reinterpret_cast<int16_t*>(0x8149E0);
        int16_t* cb = reinterpret_cast<int16_t*>(0x8151E0);
        int16_t* cr = reinterpret_cast<int16_t*>(0x8159E0);
        for (int i = 0; i < 256; ++i)
        {
            const int16_t l = static_cast<int16_t>(lroundf((i - 16) * 255.0f / 219.0f));
            y[i * 4 + 0] = y[i * 4 + 1] = y[i * 4 + 2] = l; y[i * 4 + 3] = 0xFF;
            const float v = (i - 128) * c;
            cb[i * 4 + 0] = static_cast<int16_t>(lroundf(v * kb)); cb[i * 4 + 1] = static_cast<int16_t>(lroundf(v * kgb)); cb[i * 4 + 2] = 0; cb[i * 4 + 3] = 0;
            cr[i * 4 + 0] = 0; cr[i * 4 + 1] = static_cast<int16_t>(lroundf(v * kgr)); cr[i * 4 + 2] = static_cast<int16_t>(lroundf(v * kr)); cr[i * 4 + 3] = 0;
        }
    }
    void __cdecl Build()
    {
        shBuild.unsafe_ccall();
        Rebuild();
    }
}

// [GRAPHICS] FOVScaling: square pixels in the race views.
// The projection 0x5C7EC0 builds x = flt1 / tan(ax) and y = flt3 / tan(ay) with two separate angles:
//   ax = fov * [0x7A27DC] * 0.5,  ay = fov * ([0x7A27E0] / [0x7A27D8]) * flt2   (fov: camera +0xC4, 0x10000 = 360 degrees)
// FixFOV keeps y at 1.22 and gives x only (4/3) / aspect, so the picture comes out about 9 % too wide.
// For a round circle x must be y / aspect, so flt1 = flt3 * tan(ax) / tan(ay) / aspect.
// Both angles are worked out with the same x87 steps as the game (same rounding, truncated like __ftol2)
// and fed to the game's own bSin / bCos, so the ratio matches what the projection really uses.
static float SquarePixelScale(uint16_t fov, float flt2, float flt3)
{
    static auto bSin = reinterpret_cast<float(__cdecl*)(uint16_t)>(0x43C2B0);
    static auto bCos = reinterpret_cast<float(__cdecl*)(uint16_t)>(0x43C370);
    const int iFov = fov;
    float xMul = *reinterpret_cast<const float*>(0x7A27DC), yMul, half = 0.5f;
    const float* yNum = reinterpret_cast<const float*>(0x7A27E0);
    const float* yDen = reinterpret_cast<const float*>(0x7A27D8);
    int angX, angY;
    _asm
    {
        mov    eax, yNum
        fld    dword ptr [eax]
        mov    eax, yDen
        fdiv   dword ptr [eax]
        fstp   yMul
        fild   iFov
        fmul   xMul
        fmul   half
        fisttp angX
        fild   iFov
        fmul   yMul
        fmul   flt2
        fisttp angY
    }
    const float tanX = bSin(uint16_t(angX)) / bCos(uint16_t(angX));
    const float tanY = bSin(uint16_t(angY)) / bCos(uint16_t(angY));
    return flt3 * tanX / (tanY * GetAspectRatio());
}

class Rendering
{
public:
    Rendering()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            bool bFixFOV = iniReader.ReadInteger("GRAPHICS", "FixFOV", 1) != 0;
            static bool bFOVScaling = iniReader.ReadInteger("GRAPHICS", "FOVScaling", 1) != 0;
            static float fRainDropletsScale = iniReader.ReadFloat("GRAPHICS", "RainDropletsScale", 0.5f);

            // Movie colours: hook the game's table builder 0x7004F7 (bytes checked) and rebuild after it.
            VideoColors::nMode = std::clamp(iniReader.ReadInteger("MOVIES", "VideoColors", 2), 0, 2);
            {
                static const uint8_t kHead[] = { 0x55, 0x8B, 0xEC, 0x51, 0x51, 0x53, 0x56, 0x33, 0xC0, 0x57, 0xBE, 0xE0, 0x49, 0x81, 0x00, 0xBF, 0xE0, 0x51, 0x81, 0x00, 0xBB, 0xE0, 0x59, 0x81, 0x00 };
                if (VideoColors::nMode && memcmp(reinterpret_cast<const void*>(0x7004F7), kHead, sizeof(kHead)) == 0)
                {
                    VideoColors::shBuild = safetyhook::create_inline(0x7004F7, VideoColors::Build);
                    if (reinterpret_cast<const int16_t*>(0x8149E0)[255 * 4 + 3] == 0xFF) VideoColors::Rebuild();   // already built
                }
            }

            // The game creates its device with HARDWARE_VERTEXPROCESSING | PUREDEVICE (0x50, CreateDevice in 0x5B9B70).
            // A pure device answers no Get*State, GetTexture, Get*ShaderConstant or GetViewport calls.
            // The fix's passes need those to restore the game's state (SMAA runs in the middle of the HUD stage).
            // So the pure flag is dropped (0x40). The software fallback (0x20) is not pure anyway.
            {
                auto pattern = hook::pattern("6A 50 52 8B 15 ? ? ? ? 6A 01 52 50 FF 51 40");   // 0x5B9B88: push 0x50 (BehaviorFlags)
                if (pattern.size() == 1)
                    injector::WriteMemory<uint8_t>(pattern.get_first(1), 0x40, true);
                else if (hook::pattern("6A 40 52 8B 15 ? ? ? ? 6A 01 52 50 FF 51 40").size() != 1)   // not already dropped by another mod
                    DiagNote("Rendering: the device stays pure - CreateDevice's flags are not the game's v1.2 code (SMAA and brightness stay off)");
            }

            // FOV: the hook starts 6 bytes before its pattern (cmp ecx, 1; mov eax, [ebp+58h]), so those bytes are compared
            auto pFOV = hook::pattern("DB 40 18 C7 44 24 20 00 00 80 3F DA 70 14");
            auto pFlt1 = hook::pattern("D8 3D ? ? ? ? D9 5C 24 1C DB 44 24 2C D8 4C 24 28 D8 0D ? ? ? ? E8");
            auto pFlt2 = hook::pattern("D8 0D ? ? ? ? E8 ? ? ? ? 8B D8 53");
            auto pFlt3 = hook::pattern("D8 3D ? ? ? ? D9 5C 24 38 D9 44 24 24 D8 64 24 30 D8 7C 24 24 D9 5C 24 34");
            PatternCheck fov("Rendering FixFOV");
            if (bFixFOV)
            {
                if (fov.Need(pFOV, "projection FOV"))
                    fov.Bytes(pFOV.get_first(-6), { 0x83, 0xF9, 0x01, 0x8B, 0x45, 0x58 }, "projection FOV start");
                fov.Need(pFlt1, "FOV scale 1"); fov.Need(pFlt2, "FOV scale 2", 2); fov.Need(pFlt3, "FOV scale 3");
            }
            if (bFixFOV && fov.Report())
            {
                static float flt1 = 0.0f;
                static float flt2 = 0.0f;
                static float flt3 = 0.0f;

                uint32_t* dword_5C7F56 = pFOV.count(1).get(0).get<uint32_t>(0);
                struct FOVHook
                {
                    void operator()(injector::reg_pack& regs)
                    {
                        regs.eax = *(uint32_t*)(regs.ebp + 0x58);

                        float hor3DScale = 1.0f / (GetAspectRatio() / (4.0f / 3.0f));
                        float ver3DScale = 1.0f; // don't touch this
                        float mirrorScale = 0.45f;
                        float f122 = 1.22f;
                        float f043511 = 0.43511f;
                        float f1 = 1.0f; // horizontal for vehicle reflection

                        if (regs.ecx == 1 || regs.ecx == 4) //Headlights stretching, reflections etc
                        {
                            flt1 = bFOVScaling ? SquarePixelScale(*(uint16_t*)(regs.edi + 0xC4), f043511, f122) : hor3DScale;
                            flt2 = f043511;
                            flt3 = f122;
                        }
                        else
                        {
                            if (regs.ecx > 10)
                            {
                                flt1 = f1;
                                flt2 = 0.5f;
                                flt3 = 1.0f;
                                _asm fld ds : f1
                                return;
                            }
                            else
                            {
                                flt1 = 1.0f;
                                flt2 = 0.5f;
                                flt3 = 1.0f;
                            }
                        }

                        if (regs.ecx == 3) //if rearview mirror
                            _asm fld ds : mirrorScale
                        else
                            _asm fld ds : ver3DScale
                    }
                }; injector::MakeInline<FOVHook>((uint32_t)dword_5C7F56 - 6, (uint32_t)dword_5C7F56 + 3);
                injector::WriteMemory((uint32_t)dword_5C7F56 - 1, 0x9001F983, true); //cmp     ecx, 1
                injector::MakeNOP((uint32_t)dword_5C7F56 + 3 + 8, 3, true); //nop fidiv

                uint32_t* dword_5C7FE8 = pFlt1.count(1).get(0).get<uint32_t>(2);
                injector::WriteMemory(dword_5C7FE8, &flt1, true);

                // FOV being different in menus and in-game fix
                uint32_t* dword_5C7FFA = pFlt2.count(2).get(1).get<uint32_t>(2);
                injector::WriteMemory(dword_5C7FFA, &flt2, true);

                uint32_t* dword_5C801F = pFlt3.count(1).get(0).get<uint32_t>(2);
                injector::WriteMemory(dword_5C801F, &flt3, true);
            }

            //Rain droplets (the Y hook at +30 lies after the pattern: mov [esp+38h], eax; fadd [esp+8])
            auto pattern = hook::pattern("D9 44 24 0C D8 44 24 10 8B 44 24 08 8B 54 24 10 8B C8");
            PatternCheck rain("Rendering rain droplets");
            if (rain.Need(pattern, "rain droplets"))
                rain.Bytes(pattern.get_first(30), { 0x89, 0x44, 0x24, 0x38, 0xD8, 0x44, 0x24, 0x08 }, "rain droplets Y");
            if (!rain.Report()) return;
            struct RainDropletsHook
            {
                void operator()(injector::reg_pack& regs)
                {
                    float fRainScaleX = ((0.75f / GetAspectRatio()) * (4.0f / 3.0f));
                    float esp0C = *(float*)(regs.esp + 0x0C);
                    float esp10 = *(float*)(regs.esp + 0x10);
                    _asm {fld dword ptr[esp0C]}
                    _asm {fmul dword ptr[fRainScaleX]}
                    _asm {fmul dword ptr[fRainDropletsScale]}
                    _asm {fadd dword ptr[esp10]}
                }
            }; injector::MakeInline<RainDropletsHook>(pattern.get_first(0), pattern.get_first(8)); //5C7C35

            struct RainDropletsYScaleHook
            {
                void operator()(injector::reg_pack& regs)
                {
                    float esp08 = *(float*)(regs.esp + 0x08);
                    _asm {fmul dword ptr[fRainDropletsScale]}
                    _asm {fadd dword ptr[esp08]}
                    *(uintptr_t*)(regs.esp + 0x38) = regs.eax;
                }
            }; injector::MakeInline<RainDropletsYScaleHook>(pattern.get_first(30), pattern.get_first(30 + 8)); //5C7C53
        };
    }
} Rendering;