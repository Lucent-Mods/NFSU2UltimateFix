module;

#include <stdafx.h>
#include "d3d9.h"

export module MSAA;

import ComVars;
import Diagnostics;

// MSAA line at the top and left screen edge, fixed at its cause (HideAABug only paints over it).
//  - The full-screen filter quads (0x5C5F70, 0x5C6520, 0x5C6BE0) span clip -1..1, i.e. pixel edges 0..W.
//    Their vertex shaders (FILTER, OVERBRIGHT, DEPTH_OF_FIELD, SCREENFILTER) pass the position through.
//  - In D3D9 pixel i covers i-0.5..i+0.5. The game applies the half texel to the UVs instead of the quad.
//  - Without MSAA the top row and left column still get their centre sample. With MSAA only half of their samples are drawn.
//  - The light-trail copy into the multisampled twin (0x5C7120, never cleared) therefore misses those samples.
//    They keep start-up garbage and unfaded flares, and the resolve writes them back into the trail buffer every frame.
// Fix: the quad moves half a pixel up-left and the UVs start at 0. Without MSAA the picture is the same; with MSAA every sample is covered.
namespace FullScreenQuad
{
    const float kNoHalfTexel = 0.0f;   // in place of the -0.5 the three divide by the target size (0 / size = no offset)

    bool Bytes(uintptr_t at, std::initializer_list<uint8_t> b) { return std::equal(b.begin(), b.end(), reinterpret_cast<const uint8_t*>(at)); }

    // right before the vertex array is handed to DrawPrimitiveUP: x half a pixel left, y half a pixel up
    template <int Vertices, int Stride>
    void Shift(SafetyHookContext& ctx)
    {
        auto* device = *reinterpret_cast<IDirect3DDevice9**>(0x870974);
        IDirect3DSurface9* rt = nullptr;
        if (FAILED(device->GetRenderTarget(0, &rt)) || !rt) return;
        D3DSURFACE_DESC desc = {};
        const bool ok = SUCCEEDED(rt->GetDesc(&desc));
        rt->Release();
        if (!ok || !desc.Width || !desc.Height) return;

        auto* v = reinterpret_cast<uint8_t*>(ctx.esp) + Vertices;
        for (int i = 0; i < 4; ++i, v += Stride)
        {
            reinterpret_cast<float*>(v)[0] -= 1.0f / desc.Width;    // clip space is 2 wide: 1/W = half a pixel
            reinterpret_cast<float*>(v)[1] += 1.0f / desc.Height;
        }
    }

    void Install()
    {
        const uintptr_t halfTexel[] = { 0x5C6042, 0x5C6064, 0x5C656C, 0x5C65FA, 0x5C6CCF, 0x5C6CF1 };   // fdivr [-0.5]
        bool ok = true;
        for (uintptr_t a : halfTexel)
            ok &= Bytes(a, { 0xD8, 0x3D }) && (*reinterpret_cast<const uint32_t*>(a + 2) == 0x7A27CC || *reinterpret_cast<const uint32_t*>(a + 2) == 0x7A27D0);
        // the DrawPrimitiveUP argument pushes: push stride; lea ecx, [esp + array + 4]
        ok &= Bytes(0x5C6475, { 0x6A, 0x30, 0x8D, 0x4C, 0x24, 0x34 }) && Bytes(0x5C6817, { 0x6A, 0x18, 0x8D, 0x4C, 0x24, 0x34 }) &&
              Bytes(0x5C7068, { 0x6A, 0x30, 0x8D, 0x4C, 0x24, 0x2C });
        if (!ok)
        {
            DiagNote("MSAA edge line fix: NOT (other code at the full-screen quads)");
            return;
        }

        static SafetyHookMid filter, screenFilter, quad;
        filter = safetyhook::create_mid(0x5C6475, Shift<0x30, 0x30>);         // 0x5C5F70: FILTER / OVERBRIGHT / DOF taps
        screenFilter = safetyhook::create_mid(0x5C6817, Shift<0x30, 0x18>);   // 0x5C6520: SCREENFILTER
        quad = safetyhook::create_mid(0x5C7068, Shift<0x28, 0x30>);           // 0x5C6BE0: light trails, glow, DOF
        if (!filter || !screenFilter || !quad)
        {
            DiagNote("MSAA edge line fix: NOT (hooks failed)");
            return;
        }
        for (uintptr_t a : halfTexel)
        {
            const float* p = &kNoHalfTexel;
            injector::WriteMemory(a + 2, p, true);
        }
        DiagNote("MSAA edge line fix: on (full-screen quads on the pixel grid)");
    }
}

class MSAA
{
public:
    MSAA()
    {
        WFP::onInitEvent() += []()
        {
            FullScreenQuad::Install();
        };
    }
} MSAA;
