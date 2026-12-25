module;

#include <stdafx.h>
#include <d3d9.h>
#include <vector>

export module NOSTrailFix;

import ComVars;
import Diagnostics;

const uint32_t* pFrameCounter = nullptr;   // eFrameCounter 0x870818, read by the function's first instruction
SafetyHookInline shUpdateCarStreakingFlares = {};
// RenderCars calls this once per drawn view, so with the rear-view mirror (View 3) it runs twice per frame.
// The frame time is therefore added only once per game frame, keyed on the frame counter.
// The accumulator is capped at two intervals, so low frame rates cannot build up catch-up bursts.
// At most one update runs per frame, which matches the game's own gate on the same counter.
void __cdecl UpdateCarStreakingFlares(void* eView)
{
    static float accumulator = 0.0f;
    static uint32_t lastFrame = ~0u;
    constexpr float kBaseStreakUpdateInterval = 1.0f / 60.0f;

    if (*pFrameCounter != lastFrame)
    {
        lastFrame = *pFrameCounter;
        accumulator = (std::min)(accumulator + actualDeltaTime, 2.0f * kBaseStreakUpdateInterval);
    }

    if (accumulator >= kBaseStreakUpdateInterval)
    {
        accumulator -= kBaseStreakUpdateInterval;
        return shUpdateCarStreakingFlares.unsafe_ccall(eView);
    }
}

// NOS light trails in one draw per texture
//  - With nitrous on, RenderFlares (0x61AE90) draws every car's tail light flares again 3 x FlareDiv times (8, the copies
//    between the last three trail positions). Each copy draws two quads per flare, and each quad is its own effect pass
//    (0x5C5580: CommitChanges, BeginPass, DrawPrimitiveUP, EndPass).
//  - With several cars on nitrous (a race start) that is thousands of passes per view and frame: the frame rate drops
//    hard, and below 10 fps the fixed step can no longer keep the world at full speed.
//  - The copies' quads (call 0x61B1A2) are collected instead. After RenderFlares they are drawn in one pass per texture,
//    with the same states as the game's quad, as a triangle list.
//  - The copies now come after the view's other flares instead of between them. Everything else draws as before.
namespace NT
{
    uintptr_t fnFlaresOnCar = 0, fnRender = 0, fnSetTexture = 0, fnSetMatrix = 0;
    uint8_t** pViewHolder = nullptr;      // 0x870848: +4 = the view the matrix is set for
    uint32_t* pTexParam = nullptr;        // 0x8708B4
    uint8_t** pEffect = nullptr;          // 0x870910: +0x1C handle table, +0x20 ID3DXEffect
    uint8_t* pEffectOn = nullptr;         // 0x7FF05C
    uint32_t* pPassState = nullptr;       // 0x87092C, cleared before BeginPass
    IDirect3DDevice9** pDevice = nullptr; // 0x870974
    SafetyHookInline shRenderFlares = {};
    bool inTrail = false;

    struct Vertex { float x, y, z; uint32_t color; float u, v; uint32_t pad[2]; };   // the game's 32-byte quad vertex
    static_assert(sizeof(Vertex) == 32);
    struct Batch { void* tex; void* mtx; std::vector<Vertex> verts; };
    std::vector<Batch> batches;

    // One corner of the ePoly, converted as 0x5C5580 does it:
    //  - position at +0, uv at +64
    //  - colour bytes r, g, b, a at +96, written as ARGB
    Vertex FromPoly(const uint8_t* poly, int i)
    {
        Vertex v = {};
        const float* p = reinterpret_cast<const float*>(poly + i * 16);
        v.x = p[0]; v.y = p[1]; v.z = p[2];
        const uint8_t* c = poly + 96 + i * 4;
        v.color = (uint32_t(c[3]) << 24) | (uint32_t(c[0]) << 16) | (uint32_t(c[1]) << 8) | c[2];
        const float* uv = reinterpret_cast<const float*>(poly + 64 + i * 8);
        v.u = uv[0]; v.v = uv[1];
        return v;
    }

    // Replaces the flare quad's call of eViewPlatInterface::Render 0x5C7E80 at 0x491824.
    // Outside the trail copies it draws as before; inside, the quad goes into its texture's batch.
    int __stdcall FlareRender(const uint8_t* poly, void* tex, void* mtx, int a4, float a5)
    {
        if (!inTrail) return reinterpret_cast<int(__stdcall*)(const uint8_t*, void*, void*, int, float)>(fnRender)(poly, tex, mtx, a4, a5);
        Batch* b = nullptr;
        for (Batch& e : batches) if (e.tex == tex && e.mtx == mtx) { b = &e; break; }
        if (!b) b = &batches.emplace_back(Batch{ tex, mtx, {} });
        const Vertex q[4] = { FromPoly(poly, 0), FromPoly(poly, 1), FromPoly(poly, 2), FromPoly(poly, 3) };
        b->verts.insert(b->verts.end(), { q[0], q[1], q[2], q[0], q[2], q[3] });   // the fan as two triangles
        return 0;
    }

    // Replaces the trail copies' call of CarRenderInfo::RenderFlaresOnCar 0x615630 at 0x61B1A2.
    int __fastcall TrailFlares(void* info, void*, void* view, void* pos, void* mtx, int flags, int a6, float strength)
    {
        inTrail = true;
        const int r = reinterpret_cast<int(__thiscall*)(void*, void*, void*, void*, int, int, float)>(fnFlaresOnCar)(info, view, pos, mtx, flags, a6, strength);
        inTrail = false;
        return r;
    }

    // Draws each batch like the game's quad (0x5C5580), once per texture.
    void Flush()
    {
        for (Batch& b : batches)
        {
            if (b.verts.empty()) continue;
            reinterpret_cast<void(__cdecl*)(void*)>(fnSetTexture)(b.tex);
            reinterpret_cast<void(__cdecl*)(void*, uint32_t)>(fnSetMatrix)(b.mtx, *reinterpret_cast<uint32_t*>(*pViewHolder + 4));
            uint8_t* fx = *pEffect;
            void* effect = *reinterpret_cast<void**>(fx + 0x20);
            void** vt = *reinterpret_cast<void***>(effect);
            if (*pTexParam)
            {
                const uint32_t handle = *reinterpret_cast<uint32_t*>(*reinterpret_cast<uint8_t**>(fx + 0x1C) + 0x1B4);
                reinterpret_cast<HRESULT(__stdcall*)(void*, uint32_t, uint32_t)>(vt[0xD0 / 4])(effect, handle, *pTexParam);   // SetTexture
            }
            if (*pEffectOn)
            {
                reinterpret_cast<HRESULT(__stdcall*)(void*)>(vt[0x10C / 4])(effect);                 // CommitChanges
                *pPassState = 0;
                reinterpret_cast<HRESULT(__stdcall*)(void*, UINT)>(vt[0x108 / 4])(effect, 0);        // BeginPass
                (*pDevice)->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(b.verts.size() / 3), b.verts.data(), sizeof(Vertex));
                reinterpret_cast<HRESULT(__stdcall*)(void*)>(vt[0x110 / 4])(effect);                 // EndPass
            }
            b.verts.clear();
        }
    }

    void __cdecl RenderFlares(void* view, int a2)
    {
        shRenderFlares.unsafe_ccall(view, a2);
        Flush();
    }

    bool Install()
    {
        auto trail = hook::pattern("D9 58 08 E8 ? ? ? ? 8B 44 24 24 3B 05");                    // 0x61B19F
        auto quad = hook::pattern("D9 9C 24 C8 01 00 00 E8 ? ? ? ? 8B 4C 24 64");                // 0x49181D
        auto pass = hook::pattern("8B 84 24 88 00 00 00 50 E8 ? ? ? ? 8B 0D ? ? ? ? 8B 51 04 8B 84 24 90 00 00 00 52 50 E8 ? ? ? ? "
                                  "8B 15 ? ? ? ? 83 C4 0C 85 D2 74 1F 8B 0D ? ? ? ? 8B 41 20 8B 49 1C 56 8B 30 52 8B 91 B4 01 00 00 "
                                  "52 50 FF 96 D0 00 00 00 5E A0 ? ? ? ? 84 C0 74 5A A1 ? ? ? ? 8B 40 20 8B 08 50 FF 91 0C 01 00 00 "
                                  "8B 15 ? ? ? ? C7 05 ? ? ? ? 00 00 00 00 8B 42 20 8B 08 6A 00 50 FF 91 08 01 00 00 A1 ? ? ? ? "
                                  "8B 10 6A 20 8D 4C 24 04 51 6A 02 6A 06 50 FF 92 4C 01 00 00");                // 0x5C5690
        auto flares = hook::pattern("55 8B EC 83 E4 F0 83 EC 34 A1 ? ? ? ? 85 C0");              // 0x61AE90 RenderFlares
        if (trail.size() != 1 || quad.size() != 1 || pass.size() != 1 || flares.size() != 1) return false;
        uint8_t* p = pass.get_first<uint8_t>();
        fnSetTexture = injector::GetBranchDestination(p + 0x08).as_int();      // 0x5BCC30
        pViewHolder  = *reinterpret_cast<uint8_t***>(p + 0x0F);
        fnSetMatrix  = injector::GetBranchDestination(p + 0x1F).as_int();      // 0x5BDDE0
        pTexParam    = *reinterpret_cast<uint32_t**>(p + 0x26);
        pEffect      = *reinterpret_cast<uint8_t***>(p + 0x33);
        pEffectOn    = *reinterpret_cast<uint8_t**>(p + 0x51);
        pPassState   = *reinterpret_cast<uint32_t**>(p + 0x72);
        pDevice      = *reinterpret_cast<IDirect3DDevice9***>(p + 0x89);
        fnFlaresOnCar = injector::GetBranchDestination(trail.get_first(3)).as_int();
        fnRender = injector::GetBranchDestination(quad.get_first(7)).as_int();
        injector::MakeCALL(trail.get_first(3), TrailFlares, true);
        injector::MakeCALL(quad.get_first(7), FlareRender, true);
        shRenderFlares = safetyhook::create_inline(flares.get_first(), RenderFlares);
        return true;
    }
}

class NOSTrailFix
{
public:
    NOSTrailFix()
    {
        // Patched synchronously in the init event, not on a worker thread.
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            bool bFixNOSTrailLength = iniReader.ReadInteger("HIGHFPS", "FixNOSTrailLength", 1) == 1;

            if (bFixNOSTrailLength)
            {
                auto pattern = hook::pattern("E8 ? ? ? ? 8B 15 ? ? ? ? 8B 47");
                PatternCheck chk("NOSTrailFix trail length");
                chk.Need(pattern, "UpdateCarStreakingFlares call");
                const uintptr_t fn = chk.Report() ? injector::GetBranchDestination(pattern.get_first()).as_int() : 0;   // 0x61AD80: mov eax, [eFrameCounter]
                if (fn && *reinterpret_cast<const uint8_t*>(fn) == 0xA1)
                {
                    pFrameCounter = *reinterpret_cast<const uint32_t* const*>(fn + 1);
                    shUpdateCarStreakingFlares = safetyhook::create_inline(fn, UpdateCarStreakingFlares);
                }
            }
            DiagNote(NT::Install() ? "NOSTrailFix: NOS light trails drawn in one pass per texture"
                                   : "NOSTrailFix: NOS light trails as in the game - the flare code is not the game's v1.2 code");
        };
    }
} NOSTrailFix;
