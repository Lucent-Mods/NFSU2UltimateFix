module;

#include <stdafx.h>
#include <d3d9.h>
#include <vector>
#include <unordered_map>
#include <wrl/client.h>

export module DeviceEx;

import ComVars;
import Diagnostics;
import Windowed;

// D3D9Ex device ([DISPLAY] D3D9Ex = 1)
//  1. Only with the d3d9.dll of Windows, or ReShade on top of it. Another d3d9.dll (DXVK, RTX Remix, a proxy) keeps the
//     plain device: it brings its own presentation.
//  2. Direct3DCreate9 (call 0x5D2503) becomes Direct3DCreate9Ex, the game's CreateDevice becomes CreateDeviceEx.
//  3. Window modes present with FLIPEX. In a window the plain device only copies the picture for the desktop compositor,
//     which drops frames at a capped frame rate. With FLIPEX the picture goes to the screen without that copy.
//     Not with MSAA: FLIPEX takes no multisampled back buffer.
//  4. RenderScale: FLIPEX shows the whole back buffer and takes no source rectangle, so the game's own swap chain
//     (larger than the window) is not shown. At Present its back buffer is shrunk with a filter into a second swap chain
//     of the window's size (FLIPEX), and that one is presented. It is made again when the window's size changes.
//  5. Ex has no managed pool:
//     - A D3DPOOL_MANAGED texture becomes a DEFAULT one (what the GPU samples) plus a SYSTEMMEM twin of the same size,
//       format and levels, as MANAGED kept its system copy. Locks and GetSurfaceLevel go to the twin (same pitch, content
//       kept for later locks), Unlock copies that level (or the locked rect) with UpdateSurface.
//       UpdateTexture is not used for 2D / cube: it tracks dirt on the top level only, the smaller mips never arrive.
//     - Volumes: AddDirtyBox(all) + UpdateTexture.
//     - A managed vertex or index buffer becomes a DEFAULT one.
//  6. Ex never reports a lost device. The plain device loses it on Alt+Tab in exclusive fullscreen: Present fails and the
//     window goes to the taskbar. An Ex device keeps presenting and fights the desktop over the screen mode (flicker).
//     - Exclusive fullscreen, game not in the foreground: the window is minimised and Present is skipped (the game gets
//       a lost device, as with the plain device).
//     - Back in the foreground: the game's own reset (0x5D1C40) runs once and takes the screen mode back.
//     - A mode change (S_PRESENT_MODE_CHANGED) also hands the game a lost device and its reset.
//     The device-level Reset is not reached on Ex, so the present parameters (0x86F870) are set right before the game's reset.
//  7. The methods are hooked at their code in d3d9.dll, not in the vtable: the device's vtable is a heap table that
//     changes after creation. Other devices and D3D objects in the process pass through unchanged.
namespace DX
{
    using Microsoft::WRL::ComPtr;
    enum { kCreateDevice = 16 };                                                    // IDirect3D9
    enum { kTestCooperativeLevel = 3, kPresent = 17, kCreateTexture = 23,
           kCreateVolumeTexture = 24, kCreateCubeTexture = 25, kCreateVertexBuffer = 26, kCreateIndexBuffer = 27 };   // IDirect3DDevice9
    enum { kGetLevel = 18, kLock = 19, kUnlock = 20 };                               // 2D / cube / volume texture
    enum { kSurfaceUnlock = 14, kVolumeUnlock = 10 };                                // IDirect3DSurface9 / IDirect3DVolume9

    void* Method(void* obj, int index) { return (*reinterpret_cast<void***>(obj))[index]; }

    IDirect3D9Ex* pD3D = nullptr;           // the game's D3D object
    IDirect3DDevice9Ex* pDevice = nullptr;  // the game's device
    bool bFlip = false;                     // FLIPEX on the game's swap chain
    bool bScaleChain = false;               // RenderScale: presented through the window-sized swap chain
    bool bFullscreen = false;               // exclusive fullscreen
    bool bAway = false;                     // exclusive fullscreen, another window in the foreground
    bool bModeChanged = false;              // the game's reset is due: TestCooperativeLevel reports it
    bool bInside = false;                   // inside CreateDeviceEx, which may call the hooked entries itself

    void Adjust(D3DPRESENT_PARAMETERS* pp)
    {
        bFullscreen = !pp->Windowed;
        const bool window = pp->Windowed && pp->MultiSampleType == D3DMULTISAMPLE_NONE;
        bFlip = window && RenderScaleRunning() == 100;
        bScaleChain = window && !bFlip;
        RenderScaleBySwapChain(bScaleChain);
        if (bFlip)
        {
            pp->SwapEffect = D3DSWAPEFFECT_FLIPEX;
            if (pp->BackBufferCount < 2) pp->BackBufferCount = 2;
        }
        else if (pp->SwapEffect == D3DSWAPEFFECT_FLIPEX)   // the game's first Resets reuse the last parameters (MSAA switched on)
        {
            pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
            pp->BackBufferCount = 0;
        }
    }
    D3DDISPLAYMODEEX* Mode(const D3DPRESENT_PARAMETERS* pp, D3DDISPLAYMODEEX& m)
    {
        if (pp->Windowed) return nullptr;
        // the same format as the back buffer: CreateDeviceEx refuses any other (A8R8G8B8 with an X8R8G8B8 mode fails)
        m = { sizeof(m), pp->BackBufferWidth, pp->BackBufferHeight, pp->FullScreen_RefreshRateInHz, pp->BackBufferFormat, D3DSCANLINEORDERING_PROGRESSIVE };
        return &m;
    }

    SafetyHookInline shCreateDevice, shTest, shPresent, shTex, shVol, shCube, shVb, shIb;
    SafetyHookInline shTexLevel, shTexLock, shTexUnlock, shCubeLevel, shCubeLock, shCubeUnlock, shVolLevel, shVolLock, shVolUnlock, shSurfUnlock, shVolumeUnlock;
    bool GameDevice(IDirect3DDevice9* d) { return d == pDevice && !bInside; }

    // ---- RenderScale: the window-sized FLIPEX swap chain ----
    IDirect3DSwapChain9* scaleChain = nullptr;
    UINT chainW = 0, chainH = 0;
    void ReleaseChain() { if (scaleChain) { scaleChain->Release(); scaleChain = nullptr; } }
    bool ScaleChain()
    {
        D3DPRESENT_PARAMETERS gp = {};
        bool ok;
        {
            ComPtr<IDirect3DSwapChain9> game;
            if (FAILED(pDevice->GetSwapChain(0, &game))) return false;
            ok = SUCCEEDED(game->GetPresentParameters(&gp));
        }
        RECT client;
        if (!ok || !GetClientRect(gp.hDeviceWindow, &client) || client.right <= 0 || client.bottom <= 0) return false;
        const UINT w = UINT(client.right), h = UINT(client.bottom);
        if (scaleChain && (w != chainW || h != chainH)) ReleaseChain();
        if (scaleChain) return true;
        D3DPRESENT_PARAMETERS pp = {};
        pp.BackBufferWidth = w; pp.BackBufferHeight = h; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 2;
        pp.SwapEffect = D3DSWAPEFFECT_FLIPEX; pp.hDeviceWindow = gp.hDeviceWindow; pp.Windowed = TRUE;
        pp.PresentationInterval = gp.PresentationInterval;
        const HRESULT hr = pDevice->CreateAdditionalSwapChain(&pp, &scaleChain);
        static bool logged = false;
        if (!logged) { logged = true; DiagNote("D3D9Ex: render scale %ux%u -> FLIPEX swap chain %ux%u %s (0x%08lX)", gp.BackBufferWidth, gp.BackBufferHeight, w, h, SUCCEEDED(hr) ? "on" : "FAILED", hr); }
        if (FAILED(hr)) { scaleChain = nullptr; return false; }
        chainW = w; chainH = h;
        return true;
    }
    // shrinks the game's back buffer into the swap chain and presents it; false = the game's own Present runs
    bool PresentScaled(HRESULT& hr)
    {
        if (!ScaleChain()) return false;
        bool ok;
        {
            ComPtr<IDirect3DSurface9> src, dst;
            ok = SUCCEEDED(pDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &src)) && SUCCEEDED(scaleChain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &dst)) &&
                 SUCCEEDED(pDevice->StretchRect(src.Get(), nullptr, dst.Get(), nullptr, D3DTEXF_LINEAR));
        }
        if (!ok) return false;
        hr = scaleChain->Present(nullptr, nullptr, nullptr, nullptr, 0);
        return true;
    }

    HRESULT WINAPI TestHook(IDirect3DDevice9* d) noexcept
    {
        if (GameDevice(d) && bModeChanged) return D3DERR_DEVICENOTRESET;
        return shTest.unsafe_stdcall<HRESULT>(d);
    }
    // exclusive fullscreen: Alt+Tab as the plain device handled it; true = Present is skipped
    bool AwayFromScreen(HWND wnd)
    {
        static bool seen = false;   // in the foreground once: the start (window not shown yet) is no Alt+Tab
        if (GetForegroundWindow() == wnd) seen = true;
        else if (seen)
        {
            if (!IsIconic(wnd)) ShowWindow(wnd, SW_MINIMIZE);
            bAway = true;
            return true;
        }
        if (bAway) { bAway = false; bModeChanged = true; return true; }   // one reset takes the screen back
        return false;
    }
    HRESULT WINAPI PresentHook(IDirect3DDevice9* d, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) noexcept
    {
        if (GameDevice(d) && bFullscreen)
        {
            D3DDEVICE_CREATION_PARAMETERS cp = {};
            if (SUCCEEDED(pDevice->GetCreationParameters(&cp)) && AwayFromScreen(cp.hFocusWindow)) return D3DERR_DEVICELOST;
        }
        HRESULT hr = S_OK;
        if (!GameDevice(d) || !bScaleChain || !PresentScaled(hr)) hr = shPresent.unsafe_stdcall<HRESULT>(d, src, dst, wnd, dirty);
        if (!GameDevice(d)) return hr;
        if (hr == S_PRESENT_MODE_CHANGED) { bModeChanged = true; return D3DERR_DEVICELOST; }
        static bool logged = false;   // the game knows no hung or removed device
        if ((hr == D3DERR_DEVICEHUNG || hr == D3DERR_DEVICEREMOVED) && !logged) { logged = true; DiagNote("D3D9Ex: Present 0x%08lX (device hung or removed)", hr); }
        return hr;
    }

    // ---- MANAGED emulation: DEFAULT texture + SYSTEMMEM twin ----
    // The two maps share one slim reader / writer lock: every Lock, Unlock and GetSurfaceLevel only looks up (shared),
    // only creating a twin, a new surface entry and a twin's end change them (exclusive).
    // A lookup's twin is used after the lock is let go, as before: the hooks call into d3d9 (and back into these hooks),
    // which must not happen under the lock. The texture the caller holds keeps its twin alive meanwhile.
    struct Twin;
    SRWLOCK lock = SRWLOCK_INIT;
    struct ReadLock { ReadLock() { AcquireSRWLockShared(&lock); } ~ReadLock() { ReleaseSRWLockShared(&lock); } };
    struct WriteLock { WriteLock() { AcquireSRWLockExclusive(&lock); } ~WriteLock() { ReleaseSRWLockExclusive(&lock); } };
    std::unordered_map<void*, Twin*> byReal;                                  // DEFAULT texture -> twin
    struct SurfRef { Twin* twin; UINT level; int face; };
    std::unordered_map<void*, SurfRef> bySurface;                             // twin surface / volume -> twin, level, face
    const GUID kTwinGuid = { 0x3a91c6d2, 0x7f04, 0x4b8e, { 0xa5, 0x1c, 0x62, 0xd9, 0x0e, 0x47, 0xb3, 0x18 } };

    struct Twin : IUnknown
    {
        LONG refs = 1;
        IDirect3DBaseTexture9* real;     // not owned (it owns the twin)
        IDirect3DBaseTexture9* sys;      // owned
        int kind;                        // 0 2D, 1 cube, 2 volume
        bool compressed;
        RECT rect[6][16] = {}; bool hasRect[6][16] = {}; bool readOnly[6][16] = {};
        std::vector<void*> surfaces;     // its keys in bySurface (under the write lock): removed with it, no walk over every surface
        Twin(IDirect3DBaseTexture9* r, IDirect3DBaseTexture9* s, int k, bool c) : real(r), sys(s), kind(k), compressed(c) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override { *out = nullptr; return E_NOINTERFACE; }
        ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
        ULONG STDMETHODCALLTYPE Release() override
        {
            const LONG r = InterlockedDecrement(&refs);
            if (r) return r;
            {
                WriteLock g;
                byReal.erase(real);
                for (void* s : surfaces)
                    if (auto it = bySurface.find(s); it != bySurface.end() && it->second.twin == this) bySurface.erase(it);
            }
            sys->Release();
            delete this;
            return 0;
        }
        void Note(int face, UINT level, const RECT* r, DWORD flags)
        {
            if (face < 0 || face > 5 || level > 15) return;
            hasRect[face][level] = r && !compressed;
            if (r) rect[face][level] = *r;
            readOnly[face][level] = (flags & D3DLOCK_READONLY) != 0;
        }
        void Upload(int face, UINT level);
    };
    Twin* FindReal(void* real) { ReadLock g; auto it = byReal.find(real); return it == byReal.end() ? nullptr : it->second; }
    SurfRef FindSurface(void* s) { ReadLock g; auto it = bySurface.find(s); return it == bySurface.end() ? SurfRef{} : it->second; }
    // a twin surface handed out by GetSurfaceLevel & co.: the same object every time, so mostly only looked up
    void NoteSurface(void* s, Twin* w, UINT level, int face)
    {
        const SurfRef ref = FindSurface(s);
        if (ref.twin == w && ref.level == level && ref.face == face) return;
        WriteLock g;
        SurfRef& e = bySurface[s];
        if (e.twin != w) w->surfaces.push_back(s);
        e = { w, level, face };
    }
    bool Compressed(D3DFORMAT f) { return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5; }
    void Attach(IDirect3DBaseTexture9* real, IDirect3DBaseTexture9* sys, int kind, D3DFORMAT f)
    {
        Twin* t = new Twin(real, sys, kind, Compressed(f));
        { WriteLock g; byReal[real] = t; }
        real->SetPrivateData(kTwinGuid, t, sizeof(IUnknown*), D3DSPD_IUNKNOWN);   // the texture holds the twin now
        t->Release();
    }
    // the lock flags MANAGED took; DISCARD / NOOVERWRITE mean nothing on the system twin
    DWORD TwinFlags(DWORD f) { return f & (D3DLOCK_READONLY | D3DLOCK_NOSYSLOCK | D3DLOCK_NO_DIRTY_UPDATE); }

    void Twin::Upload(int face, UINT level)
    {
        if (face < 0 || face > 5 || level > 15 || readOnly[face][level]) return;
        if (kind == 2)                                                     // volume: everything, through UpdateTexture
        {
            static_cast<IDirect3DVolumeTexture9*>(sys)->AddDirtyBox(nullptr);
            pDevice->UpdateTexture(sys, real);
            return;
        }
        ComPtr<IDirect3DSurface9> src, dst;
        if (kind == 0)
        {
            static_cast<IDirect3DTexture9*>(sys)->GetSurfaceLevel(level, &src);   // SYSTEMMEM: not in byReal, passes through
            shTexLevel.unsafe_stdcall<HRESULT>(real, level, dst.GetAddressOf());
        }
        else
        {
            static_cast<IDirect3DCubeTexture9*>(sys)->GetCubeMapSurface(D3DCUBEMAP_FACES(face), level, &src);
            shCubeLevel.unsafe_stdcall<HRESULT>(real, D3DCUBEMAP_FACES(face), level, dst.GetAddressOf());
        }
        if (src && dst)
        {
            if (hasRect[face][level])
            {
                const POINT p = { rect[face][level].left, rect[face][level].top };
                pDevice->UpdateSurface(src.Get(), &rect[face][level], dst.Get(), &p);
            }
            else pDevice->UpdateSurface(src.Get(), nullptr, dst.Get(), nullptr);
        }
    }

    HRESULT WINAPI TexLevelHook(IDirect3DTexture9* t, UINT l, IDirect3DSurface9** s) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shTexLevel.unsafe_stdcall<HRESULT>(t, l, s);
        const HRESULT hr = static_cast<IDirect3DTexture9*>(w->sys)->GetSurfaceLevel(l, s);
        if (SUCCEEDED(hr) && *s) NoteSurface(*s, w, l, 0);
        return hr;
    }
    HRESULT WINAPI TexLockHook(IDirect3DTexture9* t, UINT l, D3DLOCKED_RECT* lr, const RECT* r, DWORD f) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shTexLock.unsafe_stdcall<HRESULT>(t, l, lr, r, f);
        w->Note(0, l, r, f);
        return static_cast<IDirect3DTexture9*>(w->sys)->LockRect(l, lr, r, TwinFlags(f));
    }
    HRESULT WINAPI TexUnlockHook(IDirect3DTexture9* t, UINT l) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shTexUnlock.unsafe_stdcall<HRESULT>(t, l);
        const HRESULT hr = static_cast<IDirect3DTexture9*>(w->sys)->UnlockRect(l);
        w->Upload(0, l);
        return hr;
    }
    HRESULT WINAPI CubeLevelHook(IDirect3DCubeTexture9* t, D3DCUBEMAP_FACES face, UINT l, IDirect3DSurface9** s) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shCubeLevel.unsafe_stdcall<HRESULT>(t, face, l, s);
        const HRESULT hr = static_cast<IDirect3DCubeTexture9*>(w->sys)->GetCubeMapSurface(face, l, s);
        if (SUCCEEDED(hr) && *s) NoteSurface(*s, w, l, int(face));
        return hr;
    }
    HRESULT WINAPI CubeLockHook(IDirect3DCubeTexture9* t, D3DCUBEMAP_FACES face, UINT l, D3DLOCKED_RECT* lr, const RECT* r, DWORD f) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shCubeLock.unsafe_stdcall<HRESULT>(t, face, l, lr, r, f);
        w->Note(int(face), l, r, f);
        return static_cast<IDirect3DCubeTexture9*>(w->sys)->LockRect(face, l, lr, r, TwinFlags(f));
    }
    HRESULT WINAPI CubeUnlockHook(IDirect3DCubeTexture9* t, D3DCUBEMAP_FACES face, UINT l) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shCubeUnlock.unsafe_stdcall<HRESULT>(t, face, l);
        const HRESULT hr = static_cast<IDirect3DCubeTexture9*>(w->sys)->UnlockRect(face, l);
        w->Upload(int(face), l);
        return hr;
    }
    HRESULT WINAPI VolLevelHook(IDirect3DVolumeTexture9* t, UINT l, IDirect3DVolume9** v) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shVolLevel.unsafe_stdcall<HRESULT>(t, l, v);
        const HRESULT hr = static_cast<IDirect3DVolumeTexture9*>(w->sys)->GetVolumeLevel(l, v);
        if (SUCCEEDED(hr) && *v) NoteSurface(*v, w, l, 0);
        return hr;
    }
    HRESULT WINAPI VolLockHook(IDirect3DVolumeTexture9* t, UINT l, D3DLOCKED_BOX* lb, const D3DBOX* b, DWORD f) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shVolLock.unsafe_stdcall<HRESULT>(t, l, lb, b, f);
        return static_cast<IDirect3DVolumeTexture9*>(w->sys)->LockBox(l, lb, b, TwinFlags(f));
    }
    HRESULT WINAPI VolUnlockHook(IDirect3DVolumeTexture9* t, UINT l) noexcept
    {
        Twin* w = FindReal(t);
        if (!w) return shVolUnlock.unsafe_stdcall<HRESULT>(t, l);
        const HRESULT hr = static_cast<IDirect3DVolumeTexture9*>(w->sys)->UnlockBox(l);
        w->Upload(0, l);
        return hr;
    }
    // the twin's surfaces (D3DX loads through them): their unlock reaches the GPU copy too
    HRESULT WINAPI SurfUnlockHook(IDirect3DSurface9* s) noexcept
    {
        const HRESULT hr = shSurfUnlock.unsafe_stdcall<HRESULT>(s);
        const SurfRef ref = FindSurface(s);
        if (ref.twin) { ref.twin->hasRect[ref.face][ref.level] = false; ref.twin->readOnly[ref.face][ref.level] = false; ref.twin->Upload(ref.face, ref.level); }
        return hr;
    }
    HRESULT WINAPI VolumeUnlockHook(IDirect3DVolume9* v) noexcept
    {
        const HRESULT hr = shVolumeUnlock.unsafe_stdcall<HRESULT>(v);
        const SurfRef ref = FindSurface(v);
        if (ref.twin) ref.twin->Upload(0, 0);
        return hr;
    }

    // texture vtables are shared by every texture of a kind: hooked once per kind, the lookup decides per object
    void HookKind(IDirect3DBaseTexture9* t, int kind)
    {
        static bool hooked[3] = {};
        if (hooked[kind]) return;
        hooked[kind] = true;
        if (kind == 0)
        {
            shTexLevel = safetyhook::create_inline(Method(t, kGetLevel), TexLevelHook);
            shTexLock = safetyhook::create_inline(Method(t, kLock), TexLockHook);
            shTexUnlock = safetyhook::create_inline(Method(t, kUnlock), TexUnlockHook);
            ComPtr<IDirect3DSurface9> s;   // the surface code: from a real surface of this texture
            if (SUCCEEDED(shTexLevel.unsafe_stdcall<HRESULT>(t, 0u, s.GetAddressOf())) && s)
                shSurfUnlock = safetyhook::create_inline(Method(s.Get(), kSurfaceUnlock), SurfUnlockHook);
        }
        else if (kind == 1)
        {
            shCubeLevel = safetyhook::create_inline(Method(t, kGetLevel), CubeLevelHook);
            shCubeLock = safetyhook::create_inline(Method(t, kLock), CubeLockHook);
            shCubeUnlock = safetyhook::create_inline(Method(t, kUnlock), CubeUnlockHook);
        }
        else
        {
            shVolLevel = safetyhook::create_inline(Method(t, kGetLevel), VolLevelHook);
            shVolLock = safetyhook::create_inline(Method(t, kLock), VolLockHook);
            shVolUnlock = safetyhook::create_inline(Method(t, kUnlock), VolUnlockHook);
            ComPtr<IDirect3DVolume9> v;
            if (SUCCEEDED(shVolLevel.unsafe_stdcall<HRESULT>(t, 0u, v.GetAddressOf())) && v)
                shVolumeUnlock = safetyhook::create_inline(Method(v.Get(), kVolumeUnlock), VolumeUnlockHook);
        }
    }

    void LogFailed(const char* what, D3DFORMAT f, HRESULT hr)   // once: a managed resource that could not be emulated
    {
        static bool logged = false;
        if (!logged) { logged = true; DiagNote("D3D9Ex: managed %s (format %u) FAILED (0x%08lX)", what, unsigned(f), hr); }
    }
    HRESULT WINAPI TexHook(IDirect3DDevice9* d, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool, IDirect3DTexture9** out, HANDLE* sh) noexcept
    {
        if (pool != D3DPOOL_MANAGED || !GameDevice(d)) return shTex.unsafe_stdcall<HRESULT>(d, w, h, levels, usage, f, pool, out, sh);
        IDirect3DTexture9 *real = nullptr, *sys = nullptr;
        HRESULT hr = shTex.unsafe_stdcall<HRESULT>(d, w, h, levels, usage & ~DWORD(D3DUSAGE_DYNAMIC), f, D3DPOOL_DEFAULT, &real, nullptr);
        if (SUCCEEDED(hr)) hr = shTex.unsafe_stdcall<HRESULT>(d, w, h, real->GetLevelCount(), DWORD(0), f, D3DPOOL_SYSTEMMEM, &sys, nullptr);
        if (FAILED(hr)) { if (real) real->Release(); *out = nullptr; LogFailed("texture", f, hr); return hr; }
        HookKind(real, 0);
        Attach(real, sys, 0, f);
        *out = real;
        return D3D_OK;
    }
    HRESULT WINAPI CubeHook(IDirect3DDevice9* d, UINT edge, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool, IDirect3DCubeTexture9** out, HANDLE* sh) noexcept
    {
        if (pool != D3DPOOL_MANAGED || !GameDevice(d)) return shCube.unsafe_stdcall<HRESULT>(d, edge, levels, usage, f, pool, out, sh);
        IDirect3DCubeTexture9 *real = nullptr, *sys = nullptr;
        HRESULT hr = shCube.unsafe_stdcall<HRESULT>(d, edge, levels, usage & ~DWORD(D3DUSAGE_DYNAMIC), f, D3DPOOL_DEFAULT, &real, nullptr);
        if (SUCCEEDED(hr)) hr = shCube.unsafe_stdcall<HRESULT>(d, edge, real->GetLevelCount(), DWORD(0), f, D3DPOOL_SYSTEMMEM, &sys, nullptr);
        if (FAILED(hr)) { if (real) real->Release(); *out = nullptr; LogFailed("cube texture", f, hr); return hr; }
        HookKind(real, 1);
        Attach(real, sys, 1, f);
        *out = real;
        return D3D_OK;
    }
    HRESULT WINAPI VolHook(IDirect3DDevice9* d, UINT w, UINT h, UINT depth, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool, IDirect3DVolumeTexture9** out, HANDLE* sh) noexcept
    {
        if (pool != D3DPOOL_MANAGED || !GameDevice(d)) return shVol.unsafe_stdcall<HRESULT>(d, w, h, depth, levels, usage, f, pool, out, sh);
        IDirect3DVolumeTexture9 *real = nullptr, *sys = nullptr;
        HRESULT hr = shVol.unsafe_stdcall<HRESULT>(d, w, h, depth, levels, usage & ~DWORD(D3DUSAGE_DYNAMIC), f, D3DPOOL_DEFAULT, &real, nullptr);
        if (SUCCEEDED(hr)) hr = shVol.unsafe_stdcall<HRESULT>(d, w, h, depth, real->GetLevelCount(), DWORD(0), f, D3DPOOL_SYSTEMMEM, &sys, nullptr);
        if (FAILED(hr)) { if (real) real->Release(); *out = nullptr; LogFailed("volume texture", f, hr); return hr; }
        HookKind(real, 2);
        Attach(real, sys, 2, f);
        *out = real;
        return D3D_OK;
    }
    HRESULT WINAPI VbHook(IDirect3DDevice9* d, UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9** b, HANDLE* sh) noexcept
    {
        if (pool == D3DPOOL_MANAGED && GameDevice(d)) pool = D3DPOOL_DEFAULT;
        return shVb.unsafe_stdcall<HRESULT>(d, len, usage, fvf, pool, b, sh);
    }
    HRESULT WINAPI IbHook(IDirect3DDevice9* d, UINT len, DWORD usage, D3DFORMAT f, D3DPOOL pool, IDirect3DIndexBuffer9** b, HANDLE* sh) noexcept
    {
        if (pool == D3DPOOL_MANAGED && GameDevice(d)) pool = D3DPOOL_DEFAULT;
        return shIb.unsafe_stdcall<HRESULT>(d, len, usage, f, pool, b, sh);
    }

    void HookDevice(IDirect3DDevice9* d)
    {
        if (shPresent) return;   // the code is shared by every device: hooked once
        shTest = safetyhook::create_inline(Method(d, kTestCooperativeLevel), TestHook);
        shPresent = safetyhook::create_inline(Method(d, kPresent), PresentHook);
        shTex = safetyhook::create_inline(Method(d, kCreateTexture), TexHook);
        shVol = safetyhook::create_inline(Method(d, kCreateVolumeTexture), VolHook);
        shCube = safetyhook::create_inline(Method(d, kCreateCubeTexture), CubeHook);
        shVb = safetyhook::create_inline(Method(d, kCreateVertexBuffer), VbHook);
        shIb = safetyhook::create_inline(Method(d, kCreateIndexBuffer), IbHook);
        if (!(shTest && shPresent && shTex && shVol && shCube && shVb && shIb))
            DiagNote("D3D9Ex: a device method could not be hooked - managed resources will fail");
    }

    HRESULT WINAPI CreateDeviceHook(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND wnd, DWORD flags, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) noexcept
    {
        if (d3d != pD3D || bInside) return shCreateDevice.unsafe_stdcall<HRESULT>(d3d, adapter, type, wnd, flags, pp, out);
        Adjust(pp);
        D3DDISPLAYMODEEX m;
        IDirect3DDevice9Ex* dev = nullptr;
        bInside = true;
        const HRESULT hr = pD3D->CreateDeviceEx(adapter, type, wnd, flags, pp, Mode(pp, m), &dev);
        bInside = false;
        if (SUCCEEDED(hr)) { pDevice = dev; HookDevice(dev); }
        *out = dev;
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            DiagNote("D3D9Ex: device %s (0x%08lX), %s", SUCCEEDED(hr) ? "created" : "FAILED", hr,
                     bFlip ? "FLIPEX" : bScaleChain ? "render scale through a FLIPEX swap chain" : pp->Windowed ? "window without FLIPEX (MSAA)" : "exclusive fullscreen");
        }
        return hr;
    }

    using Create9ExFn = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);
    Create9ExFn fnCreate9Ex = nullptr;
    IDirect3D9* WINAPI Create9(UINT sdk) noexcept
    {
        IDirect3D9Ex* d3d = nullptr;
        if (FAILED(fnCreate9Ex(sdk, &d3d)) || !d3d)
        {
            DiagNote("D3D9Ex: Direct3DCreate9Ex FAILED - the plain device is used");
            return Direct3DCreate9(sdk);
        }
        pD3D = d3d;
        if (!shCreateDevice) shCreateDevice = safetyhook::create_inline(Method(d3d, kCreateDevice), CreateDeviceHook);   // CreateDeviceEx in its place
        return d3d;
    }

    // the d3d9.dll of Windows (System32 or SysWOW64), or ReShade on top of it
    bool SystemD3D9(HMODULE m)
    {
        if (GetProcAddress(m, "ReShadeRegisterAddon")) return true;
        wchar_t path[MAX_PATH], dir[MAX_PATH];
        if (!GetModuleFileNameW(m, path, MAX_PATH)) return false;
        auto inDir = [&](UINT n) { return n && n < MAX_PATH && _wcsnicmp(path, dir, n) == 0 && path[n] == L'\\'; };
        return inDir(GetSystemDirectoryW(dir, MAX_PATH)) || inDir(GetSystemWow64DirectoryW(dir, MAX_PATH));
    }
}

class DeviceEx
{
public:
    DeviceEx()
    {
        WFP::onInitEvent() += []()
        {
            if (!CIniReader(WSF_INI).ReadInteger("DISPLAY", "D3D9Ex", 1)) { DiagNote("D3D9Ex: off (INI)"); return; }
            const HMODULE m = GetModuleHandleW(L"d3d9.dll");
            if (!m || !DX::SystemD3D9(m)) { DiagNote("D3D9Ex: off - another d3d9.dll is loaded (DXVK, RTX Remix or a proxy)"); return; }
            DX::fnCreate9Ex = reinterpret_cast<DX::Create9ExFn>(GetProcAddress(m, "Direct3DCreate9Ex"));
            auto call = hook::pattern("6A 20 C7 05 ? ? ? ? 01 00 00 00 E8");                                              // 0x5D24F7
            static const uint8_t kParams[] = { 0xBF, 0x70, 0xF8, 0x86, 0x00 };   // 0x5B9A68 mov edi, 0x86F870: the present parameters Adjust writes
            if (!DX::fnCreate9Ex || call.size() != 1 || memcmp(reinterpret_cast<const void*>(0x5B9A68), kParams, sizeof(kParams)) != 0)
            { DiagNote("D3D9Ex: off - Direct3DCreate9Ex or the game's D3D init not found"); return; }
            injector::MakeCALL(call.get_first(12), DX::Create9, true);                                                    // 0x5D2503
            // right before the game's reset (0x5D1C97): the present parameters it passes to Reset
            WFP::onBeforeReset() += []()
            {
                DX::bModeChanged = false;
                DX::ReleaseChain();
                if (DX::pDevice) DX::Adjust(reinterpret_cast<D3DPRESENT_PARAMETERS*>(0x86F870));
            };
        };
    }
} DeviceEx;
