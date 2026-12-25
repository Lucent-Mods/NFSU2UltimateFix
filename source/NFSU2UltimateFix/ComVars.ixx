module;

#include "stdafx.h"
#include "d3d9.h"
#include <algorithm>
#include <initializer_list>

export module ComVars;

export struct bVector3
{
    float x;
    float y;
    float z;
};

export struct bVector4
{
    float x;
    float y;
    float z;
    float w;
};

export struct bMatrix4
{
    bVector4 v0;
    bVector4 v1;
    bVector4 v2;
    bVector4 v3;
};

export struct MouseData
{
    int   DeltaX = 0;
    int   DeltaY = 0;
    int   Wheel = 0;
} g_Mouse;

export struct StickData
{
    int   RawX = 0;
    int   RawY = 0;
    float X = 0.0f;
    float Y = 0.0f;
} g_RightStick;

export bool bHideCursorForMouseLook = false;
export bool bPadIsPlayStation = false;     // the pad in use is a DualSense or DualShock 4 (DualSense.ixx via Input.ixx): PlayStation names under ButtonIcons Auto
export bool bLastInputWasPad = false;      // button texts: the last input came from a pad (Controller.ixx, Input.ixx)
export bool bNativeInput = false;          // the built-in controller support runs (Input.ixx)
export bool bRecordingStepInput = false;   // the input of a world step that a replay records is being read (Timebase.ixx)
export int nButtonIcons = 0;               // [CONTROLLER] ButtonIcons: 0 auto, 1 Xbox, 2 PlayStation, 3 keyboard, 4 off (read by Input.ixx, set by the menu)
export float fStickDeadzone[2] = { 10.0f, 10.0f };   // [MISC] Left / RightStickDeadzone in % (read by Input.ixx, set by the menu)

export int SimRate = -1;

export GameRef<HWND> hWnd;
export GameRef<uint32_t> dwWindowedMode;
export GameRef<tagRECT> WindowRect;
export GameRef<int> g_RacingResolution;
export GameRef<IDirect3DDevice9*> Direct3DDevice;
export GameRef<uint8_t> bExitFEOptionsSystem;

// Game data read by several modules. Resolved once in Init (wsf_main.cpp), each from one instruction that uses it,
// before any module patches or starts a thread. nullptr when not found: the features that read it stay off.
export namespace Game
{
    int* pGameFlowState = nullptr;               // 0x8654A4: 3 front end, 6 world, else loading / unloading
    int* pRaceMode = nullptr;                    // 0x89E7B0 (8 = dyno)
    uintptr_t* pPlayers = nullptr;               // 0x8900B4 players, [0] the local one (+4 its car)
    float* pRealTimeElapsed = nullptr;           // 0x865198 the frame's real time in seconds
    uint8_t* pFEngClockSite = nullptr;           // 0x5662E9 the FEng clock code pRealTimeElapsed was read from (checked: exactly once)
    uint8_t** pEAXSound = nullptr;               // 0x82B884 EAXSound
    uint32_t(__cdecl* GetTicker)() = nullptr;    // 0x43BDF0 the 32-bit 10 MHz ticker
}

// The age of a ticker stamp is read as a signed 32-bit difference. After more than 214.7 s it wraps negative and a gate
// built on it stays shut for another 214.7 s. A stamp never lies in the future, so such a stamp is moved to half the range.
// Only for features that checked Game::GetTicker.
export void TickerUnwrap(uint32_t& stamp)
{
    const uint32_t now = Game::GetTicker();
    if (static_cast<int32_t>(now - stamp) < 0) stamp = now - 0x40000000;
}

// A pure device answers no Get*State, GetTexture or Get*ShaderConstant calls, so a pass that saves and restores
// the game's states would put garbage back. Rendering.ixx drops the game's pure flag; this catches the case where that failed.
export bool IsPureDevice(IDirect3DDevice9* d)
{
    D3DDEVICE_CREATION_PARAMETERS cp = {};
    return FAILED(d->GetCreationParameters(&cp)) || (cp.BehaviorFlags & D3DCREATE_PUREDEVICE) != 0;
}

export float actualDeltaTime = 0.0f;

export namespace cFEng
{
    void** pInstance = nullptr;
    void (__fastcall* MakeLoadedPackagesDirty)(void*, void*) = nullptr;
}

// The game's string hash (bStringHash 0x43DB50): from 0xFFFFFFFF, h = h * 33 + byte, the bytes unsigned (movzx).
// nullptr gives the empty string's hash. The xinput tables reach it as int bStringHash (wsf_main.cpp).
export constexpr uint32_t StringHash(const char* s)
{
    uint32_t h = 0xFFFFFFFF;
    if (s)
        for (; *s; ++s) h = h * 33 + static_cast<uint8_t>(*s);
    return h;
}

// The same over the upper-case name (FEHashUpper 0x505450: only a..z change, other bytes stay).
export constexpr uint32_t StringHashUpper(const char* s)
{
    uint32_t h = 0xFFFFFFFF;
    if (s)
        for (; *s; ++s)
        {
            const uint8_t c = static_cast<uint8_t>(*s);
            h = h * 33 + (c >= 'a' && c <= 'z' ? static_cast<uint8_t>(c - 0x20) : c);
        }
    return h;
}

// Compares the bytes at a game address with the expected original ones (a feature check).
export bool Bytes(uintptr_t at, std::initializer_list<uint8_t> b) { return std::equal(b.begin(), b.end(), reinterpret_cast<const uint8_t*>(at)); }

// Inline-hook fallback of the API wrappers (Registry.ixx, Windowed.ixx), used when the IAT hook found no import.
//  - Only calls from SPEED2.EXE go to the wrapper: a few frames up the stack must lie in the game.
//  - A wrapper that calls the same (or another hooked) API lands in the hook again, and the game's frames further up
//    would send it to the wrapper again: endless recursion. While a wrapper runs on the thread, only the hook and the
//    two frames above it count, so the wrapper's own calls reach the real API, as with the IAT hook. A game call made inside
//    a wrapper (the game's window procedure during CreateWindowEx) still goes to the wrapper.
// Skips itself and HookRoute (both not inlined), then looks at the hook and the frames above it.
export __declspec(noinline) bool CalledFromGame(size_t frames)
{
    const HMODULE game = GetModuleHandleA(nullptr);
    for (const auto& entry : std::stacktrace::current(2, frames))
    {
        HMODULE caller = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(entry.native_handle()), &caller) && caller == game)
            return true;
    }
    return false;
}
export bool& InHookWrapper() { static thread_local bool inside = false; return inside; }
export template <class R, class Wrapper, class... A> __declspec(noinline) R HookRoute(Wrapper wrapper, SafetyHookInline& original, A... args)
{
    bool& inside = InHookWrapper();
    if (!CalledFromGame(inside ? 3 : 4)) return original.stdcall<R>(args...);
    const bool outer = inside;
    inside = true;
    const R r = wrapper(args...);
    inside = outer;
    return r;
}

export namespace GameFlowManager
{
    int** pRaceCoordinator = nullptr;
    bool IsPaused()
    {
        if (pRaceCoordinator && *pRaceCoordinator && **pRaceCoordinator == 6)
            return true;

        if (bExitFEOptionsSystem)
            return true;

        return false;
    }
}

template<typename... Args>
class ResChange : public WFP::Event<Args...>
{
public:
    using WFP::Event<Args...>::Event;
};

export __declspec(noinline) ResChange<int, int>& onResChange()
{
    static ResChange<int, int> ResChangeEvent;
    return ResChangeEvent;
}
