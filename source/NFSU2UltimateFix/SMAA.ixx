module;

#include <stdafx.h>
#include <d3d9.h>
#include <cstring>
#include <wrl/client.h>
#include "smaa/SmaaEdgeVS.h"
#include "smaa/SmaaEdgePS.h"
#include "smaa/SmaaBlendVS.h"
#include "smaa/SmaaBlendPS.h"
#include "smaa/SmaaNeighVS.h"
#include "smaa/SmaaNeighPS.h"
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"

export module SMAA;

import ComVars;
import Diagnostics;

// SMAA 1x ULTRA post anti-aliasing ([GRAPHICS] SMAA = 1)
//  1. Why: unlike the game's MSAA it also smooths alpha-tested edges (palms, fences, grids).
//  2. Shaders and area / search textures are embedded (smaa/SMAA.hlsl, Jimenez et al., MIT). No D3DX needed.
//  3. Where: start of the HUD stage (0x5CBF40, mid hook 0x5CC0CA, the same place upstream WidescreenFix uses), once per frame.
//     The 3D picture is finished there. Rear-view mirror, HUD and menus are drawn later and stay sharp.
//  4. The back buffer's alpha is left alone, because the minimap and the nitro gauge mask themselves through it.
//  5. Off while the game's own MSAA is on (the back buffer is multisampled).

namespace SM
{
    using Microsoft::WRL::ComPtr;
    bool bEnabled = true;
    bool bHooked = false;                    // the HUD stage hook is in (the INI value only decides whether it works)
    bool bDoneThisFrame = false;
    IDirect3DDevice9* dev = nullptr;
    IDirect3DVertexShader9* vs[3] = {};
    IDirect3DPixelShader9* ps[3] = {};
    IDirect3DVertexDeclaration9* decl = nullptr;
    IDirect3DTexture9* areaTex = nullptr;
    IDirect3DTexture9* searchTex = nullptr;
    IDirect3DTexture9* sceneTex = nullptr;   IDirect3DSurface9* sceneSurf = nullptr;   // copy of the back buffer
    IDirect3DTexture9* edgesTex = nullptr;   IDirect3DSurface9* edgesSurf = nullptr;
    IDirect3DTexture9* blendTex = nullptr;   IDirect3DSurface9* blendSurf = nullptr;
    UINT texW = 0, texH = 0; D3DFORMAT texFmt = D3DFMT_UNKNOWN;
    bool bFailed = false;                    // shaders or reference textures failed: stays off, logged once

    template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

    // The targets live in D3DPOOL_DEFAULT, so they are released before every device reset.
    void ReleaseTargets()
    {
        SafeRelease(sceneSurf); SafeRelease(sceneTex);
        SafeRelease(edgesSurf); SafeRelease(edgesTex);
        SafeRelease(blendSurf); SafeRelease(blendTex);
        texW = texH = 0; texFmt = D3DFMT_UNKNOWN;
    }
    void ReleaseAll()
    {
        ReleaseTargets();
        for (auto*& v : vs) SafeRelease(v);
        for (auto*& p : ps) SafeRelease(p);
        SafeRelease(decl); SafeRelease(areaTex); SafeRelease(searchTex);
    }

    // A MANAGED texture filled row by row from the reference bytes.
    IDirect3DTexture9* MakeTexture(UINT w, UINT h, D3DFORMAT fmt, const unsigned char* bytes, UINT pitch)
    {
        IDirect3DTexture9* t = nullptr;
        if (FAILED(dev->CreateTexture(w, h, 1, 0, fmt, D3DPOOL_MANAGED, &t, nullptr)) || !t) return nullptr;
        D3DLOCKED_RECT lr;
        if (FAILED(t->LockRect(0, &lr, nullptr, 0))) { t->Release(); return nullptr; }
        for (UINT y = 0; y < h; ++y) memcpy(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch, bytes + y * pitch, pitch);
        t->UnlockRect(0);
        return t;
    }

    bool Target(UINT w, UINT h, D3DFORMAT fmt, IDirect3DTexture9*& tex, IDirect3DSurface9*& surf)
    {
        return SUCCEEDED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &tex, nullptr)) && tex &&
               SUCCEEDED(tex->GetSurfaceLevel(0, &surf)) && surf;
    }

    // Returns 0 = ready, 1 = render targets failed (retried next frame), 2 = shaders or reference textures failed.
    int Ensure(IDirect3DDevice9* d, const D3DSURFACE_DESC& bb)
    {
        if (d != dev) { ReleaseAll(); dev = d; }
        static const DWORD* const vsCode[3] = { reinterpret_cast<const DWORD*>(kSmaaEdgeVS), reinterpret_cast<const DWORD*>(kSmaaBlendVS), reinterpret_cast<const DWORD*>(kSmaaNeighVS) };
        static const DWORD* const psCode[3] = { reinterpret_cast<const DWORD*>(kSmaaEdgePS), reinterpret_cast<const DWORD*>(kSmaaBlendPS), reinterpret_cast<const DWORD*>(kSmaaNeighPS) };
        for (int i = 0; i < 3; ++i)
        {
            if (!vs[i] && FAILED(dev->CreateVertexShader(vsCode[i], &vs[i]))) return 2;
            if (!ps[i] && FAILED(dev->CreatePixelShader(psCode[i], &ps[i]))) return 2;
        }
        if (!decl)
        {
            const D3DVERTEXELEMENT9 el[] = {
                { 0, 0,  D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
                { 0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
                D3DDECL_END() };
            if (FAILED(dev->CreateVertexDeclaration(el, &decl))) return 2;
        }
        if (!areaTex && !(areaTex = MakeTexture(AREATEX_WIDTH, AREATEX_HEIGHT, D3DFMT_A8L8, areaTexBytes, AREATEX_PITCH))) return 2;
        if (!searchTex && !(searchTex = MakeTexture(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, D3DFMT_L8, searchTexBytes, SEARCHTEX_PITCH))) return 2;
        if (!sceneTex || bb.Width != texW || bb.Height != texH || bb.Format != texFmt)
        {
            ReleaseTargets();
            if (!Target(bb.Width, bb.Height, bb.Format, sceneTex, sceneSurf) ||
                !Target(bb.Width, bb.Height, D3DFMT_A8R8G8B8, edgesTex, edgesSurf) ||
                !Target(bb.Width, bb.Height, D3DFMT_A8R8G8B8, blendTex, blendSurf)) { ReleaseTargets(); return 1; }
            texW = bb.Width; texH = bb.Height; texFmt = bb.Format;
        }
        return 0;
    }

    void Sampler(DWORD stage, IDirect3DBaseTexture9* tex, bool linear)
    {
        dev->SetTexture(stage, tex);
        dev->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        const DWORD f = linear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
        dev->SetSamplerState(stage, D3DSAMP_MINFILTER, f); dev->SetSamplerState(stage, D3DSAMP_MAGFILTER, f);
        dev->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE); dev->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }

    void Quad(int pass)
    {
        struct V { float x, y, z, w, u, v; };
        static const V q[4] = { { -1.f, 1.f, 0.f, 1.f, 0.f, 0.f }, { 1.f, 1.f, 0.f, 1.f, 1.f, 0.f },
                                { -1.f, -1.f, 0.f, 1.f, 0.f, 1.f }, { 1.f, -1.f, 0.f, 1.f, 1.f, 1.f } };
        dev->SetVertexShader(vs[pass]);
        dev->SetPixelShader(ps[pass]);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
    }

    void Apply()
    {
        if (!bEnabled || bFailed || bDoneThisFrame) return;
        IDirect3DDevice9* d = Direct3DDevice;
        if (!d) return;
        if (IsPureDevice(d)) { bFailed = true; DiagNote("SMAA: OFF - the device's states cannot be read (pure device)"); return; }
        bDoneThisFrame = true;
        // Locals only: a reference the device's Get* handed out goes back when the pass ends (the device holds its own).
        ComPtr<IDirect3DSurface9> bb;
        if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
        D3DSURFACE_DESC desc; bb->GetDesc(&desc);
        if (desc.MultiSampleType != D3DMULTISAMPLE_NONE) return;   // the game's MSAA is on
        if (const int r = Ensure(d, desc))
        {
            if (r == 2)
            {
                bFailed = true;
                ReleaseAll();
                DiagNote("SMAA: OFF - the shaders (vs_3_0 / ps_3_0) or the reference textures could not be created");
            }
            return;
        }
        if (FAILED(dev->StretchRect(bb.Get(), nullptr, sceneSurf, nullptr, D3DTEXF_NONE))) return;

        // save the states that get changed
        ComPtr<IDirect3DSurface9> oldRT; dev->GetRenderTarget(0, &oldRT);
        D3DVIEWPORT9 oldVP = {}; dev->GetViewport(&oldVP);
        ComPtr<IDirect3DPixelShader9> oldPS; dev->GetPixelShader(&oldPS);
        ComPtr<IDirect3DVertexShader9> oldVS; dev->GetVertexShader(&oldVS);
        ComPtr<IDirect3DVertexDeclaration9> oldDecl; dev->GetVertexDeclaration(&oldDecl);
        DWORD oldFVF = 0; dev->GetFVF(&oldFVF);
        ComPtr<IDirect3DVertexBuffer9> oldVB; UINT oldOff = 0, oldStride = 0; dev->GetStreamSource(0, &oldVB, &oldOff, &oldStride);
        ComPtr<IDirect3DBaseTexture9> oldTex[5];
        static const D3DSAMPLERSTATETYPE kSS[] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE };
        DWORD oldSS[5][std::size(kSS)] = {};
        for (DWORD s = 0; s < 5; ++s)
        {
            dev->GetTexture(s, &oldTex[s]);
            for (size_t i = 0; i < std::size(kSS); ++i) dev->GetSamplerState(s, kSS[i], &oldSS[s][i]);
        }
        float oldVC[4] = {}, oldPC[8] = {};
        dev->GetVertexShaderConstantF(0, oldVC, 1);
        dev->GetPixelShaderConstantF(0, oldPC, 2);
        static const D3DRENDERSTATETYPE kRS[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_SEPARATEALPHABLENDENABLE,
            D3DRS_CULLMODE, D3DRS_FOGENABLE, D3DRS_STENCILENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_COLORWRITEENABLE };
        static const DWORD kRSv[] = { FALSE, FALSE, FALSE, FALSE, FALSE, D3DCULL_NONE, FALSE, FALSE, FALSE, FALSE, 0xF };
        DWORD oldRS[std::size(kRS)] = {};
        for (size_t i = 0; i < std::size(kRS); ++i) { dev->GetRenderState(kRS[i], &oldRS[i]); dev->SetRenderState(kRS[i], kRSv[i]); }

        const float metrics[4] = { 1.0f / desc.Width, 1.0f / desc.Height, static_cast<float>(desc.Width), static_cast<float>(desc.Height) };
        const float subsample[4] = {};   // SMAA 1x
        dev->SetVertexShaderConstantF(0, metrics, 1);
        dev->SetPixelShaderConstantF(0, metrics, 1);
        dev->SetPixelShaderConstantF(1, subsample, 1);
        dev->SetVertexDeclaration(decl);
        // 1) luma edges
        dev->SetRenderTarget(0, edgesSurf);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
        Sampler(0, sceneTex, true);
        Quad(0);
        // 2) blending weights
        dev->SetRenderTarget(0, blendSurf);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
        Sampler(1, edgesTex, true);
        Sampler(2, areaTex, true);
        Sampler(3, searchTex, false);
        Quad(1);
        // 3) neighbourhood blending into the back buffer, colour only (its alpha holds the HUD masks)
        Sampler(4, blendTex, true);
        dev->SetRenderTarget(0, bb.Get());   // also sets the full viewport
        dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
        Quad(2);

        // Restore the render target first (it resets the viewport), then the rest.
        if (oldRT) dev->SetRenderTarget(0, oldRT.Get());
        dev->SetViewport(&oldVP);
        for (size_t i = 0; i < std::size(kRS); ++i) dev->SetRenderState(kRS[i], oldRS[i]);
        dev->SetVertexShaderConstantF(0, oldVC, 1);
        dev->SetPixelShaderConstantF(0, oldPC, 2);
        for (DWORD s = 0; s < 5; ++s)
        {
            for (size_t i = 0; i < std::size(kSS); ++i) dev->SetSamplerState(s, kSS[i], oldSS[s][i]);
            dev->SetTexture(s, oldTex[s].Get());
        }
        dev->SetStreamSource(0, oldVB.Get(), oldOff, oldStride);   // DrawPrimitiveUP cleared stream 0
        if (oldDecl) dev->SetVertexDeclaration(oldDecl.Get()); else dev->SetFVF(oldFVF);
        dev->SetVertexShader(oldVS.Get());
        dev->SetPixelShader(oldPS.Get());
    }
}

class SMAA
{
public:
    SMAA()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            SM::bEnabled = iniReader.ReadInteger("GRAPHICS", "SMAA", 1) != 0;
            auto pattern = hook::pattern("A1 ? ? ? ? 85 C0 0F 84 ? ? ? ? 6A 03");   // 0x5CC0CA in the HUD stage 0x5CBF40
            if (pattern.size() != 1) { DiagNote("SMAA: OFF - the HUD stage (0x5CC0CA) was not found"); return; }
            static auto HudStage = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext&) { SM::Apply(); });
            WFP::onEndScene() += []() { SM::bDoneThisFrame = false; };
            WFP::onBeforeReset() += []() { SM::ReleaseTargets(); };
            SM::bHooked = true;
            DiagNote("SMAA: %s (SMAA 1x ULTRA before the HUD; off while the game's MSAA is on; switchable in Advanced)", SM::bEnabled ? "on" : "off (INI)");
        };
    }
} SMAA;

// For the Advanced page: on / off at any time. Off frees the three screen-sized targets.
export bool SMAAAvailable() { return SM::bHooked && !SM::bFailed; }
export bool SMAAEnabled() { return SM::bEnabled; }
export void SMAASetEnabled(bool on)
{
    SM::bEnabled = on;
    if (!on) SM::ReleaseTargets();
}
