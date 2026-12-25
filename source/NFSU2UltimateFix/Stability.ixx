module;

#include <stdafx.h>
#include <intrin.h>
#include <string>
#include <cstdarg>

export module Stability;

import ComVars;
import Diagnostics;

// NFSU2 stability fixes.
//
//  1. Pool lock (multi-core crashes, PR #1045 / issue #1573)
//     - The usual workaround, SingleCoreAffinity, itself hangs some current systems.
//     - MemoryPool::AllocateMemory and the pool's free run under the pool mutex.
//       But bWareMalloc (0x440390) links the new block into the in-use list AFTER releasing the mutex,
//       and bFree (0x440540) unlinks it BEFORE taking the mutex.
//     - A second thread (bMemoryAllocator::Free 0x440640 on a streaming thread) then corrupts the list.
//     - Fix: one separate recursive lock around both functions. It is always taken before the pool mutex, so no deadlock.
//  2. File request guard (crash 0x6F6AF9 after quick shop visits)
//     - The RealSystem file system (vtable 0x7C2E2C) slot 3 "open" takes a node from its free request list
//       without a check or a lock. Slot 4 "release" gives it back without a lock.
//     - Fix: both slots share one lock. Open on an empty list waits up to 200 ms for a release, then returns -1
//       (the caller tries the next search path) instead of writing through NULL.
//  3. LAA (4 GB patch), only when SPEED2.EXE is LARGE_ADDRESS_AWARE
//     - Two range checks compare pointers as signed ints. They become unsigned (jl -> jb):
//       bFree 0x44055E / 0x440567 (a block above 2 GB is "not found" -> int3) and
//       StreamHeap_Alloc 0x5DA4E3 / 0x5DA4E9 (no block, the loader waits forever).
//     - The VP6 movie scaler (0x719C5C / 0x719D30) and D3DX's MMX box filter (0x76EC86 .. 0x76ED27) are made unsigned too.
//     - The game's static D3DX (2004) tells a name from a D3DXHANDLE by the sign bit (0x65BE31: cmp esi, 0; jle).
//       So names it copies into its own allocations must stay below 2 GB.
//     - Fix: operator new (thunk 0x575620 -> malloc 0x75C6C8) called from D3DX code is served from a heap whose
//       whole 128 MB reserve lies below 2 GB. free (0x75C6DA) returns such blocks to that heap.
//     - D3DX's private arena for the effect compiler (VirtualAlloc MEM_RESERVE at 0x671D1D) is reserved below 2 GB.
//  4. Heap guard (crash in bFree while a track unloads)
//     - A block's list neighbour is already gone and the unlink writes through it.
//     - Fix: every free probes both neighbours first. A dead one is replaced by a spare block.
//  5. Mirror matrix (EA bug, crash 0x68CEA9)
//     - The short mirror path of CarRenderInfo::Render (0x626FA6) uses the right mirror's matrix whenever the left
//       mirror has one. On cars without a right mirror part that slot holds 0.
//     - Fix: without its own matrix the right mirror uses the car's matrix (ebx), as the long path (0x626A7C) does.
//  6. Reset guard
//     - The render-target release in the device reset (0x5BA6C2) releases the back buffer [0x87097C] without a NULL check.
//       After a failed reset the next one crashes (mov edx,[eax] with eax = 0).
//     - Fix: the release is skipped when the pointer is NULL.
//  7. Name guard (mod crash 0x43CBB4)
//     - FEngHashString (0x50B990, 0x50B9C0) formats its name into a 256-byte stack buffer with the game's
//       unbounded vsprintf 0x43FBC0. A mod's car / part name of 256 characters or more overruns it.
//     - Fix: measure the length first (that vsprintf only counts when given no buffer: 0x43CB9A, terminator 0x43F5C2).
//       A name that is too long becomes the empty name, whose hash finds nothing.
//     - FEngSPrintf (0x50C960) writes into caller buffers of different sizes and is left alone.
//
// Every site is found by pattern (SPEED2.EXE v1.2 US). With a different EXE the module stays off and logs it once.
// The patterns avoid function heads, because another plugin (NFSU2_ForceLOD2 carries the same fixes) may have hooked
// them first. A fix whose site already jumps out of SPEED2.EXE is left to that plugin and only noted in the log.

namespace ST
{
    bool bPoolLock = true, bFileGuard = true, bLAAFix = true, bHeapGuard = true, bMirrorFix = true, bResetGuard = true, bNameGuard = true;

    // ---------------------------------------------------------------- 7. name guard
    uintptr_t fnVSPrintf = 0;                                            // 0x43FBC0 (buffer, format, va_list) -> length
    int __cdecl NameFormat(char* buf, const char* fmt, va_list va)       // the 256-byte buffer of FEngHashString
    {
        auto vsp = reinterpret_cast<int(__cdecl*)(char*, const char*, va_list)>(fnVSPrintf);
        va_list count;                                                   // the count gets its own copy, the write uses va
        va_copy(count, va);
        const int n = vsp(nullptr, fmt, count);
        va_end(count);
        if (n < 0 || n > 255)
        {
            buf[0] = 0;
            return 0;
        }
        return vsp(buf, fmt, va);
    }

    // ---------------------------------------------------------------- 1. pool lock, 4. heap guard
    CRITICAL_SECTION poolCS;
    SafetyHookInline shWareMalloc = {}, shFree = {};
    bool lockOn = false, guardOn = false;          // lockOn: both hooks in place; guardOn: the bFree hook is in place
    const uint32_t* pFixedPools = nullptr;         // the game's fixed pools 0x82802C (8 slots: base +4, size +8)
    uint32_t spareBlock[8] = {};                   // a block header nobody frees: broken links are pointed here

    void* __cdecl WareMalloc(int size, const char* name, int line, int flags)
    {
        const bool lock = lockOn;
        if (lock) EnterCriticalSection(&poolCS);
        void* p = shWareMalloc.unsafe_ccall<void*>(size, name, line, flags);
        if (lock) LeaveCriticalSection(&poolCS);
        return p;
    }

    // Returns 0 = fine (or not a list block), bit 0 = previous neighbour unreadable, bit 1 = next unreadable,
    // 4 = the header itself is unreadable.
    int ProbeBlock(const uint8_t* h)
    {
        __try { if (h[9] != 0x22) return 0; } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return 4; }
        int bad = 0;
        __try { volatile uint32_t v = **reinterpret_cast<const uint32_t* const*>(h + 4); (void)v; } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { bad |= 1; }
        __try { volatile uint32_t v = *(*reinterpret_cast<const uint32_t* const*>(h) + 1); (void)v; } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { bad |= 2; }
        return bad;
    }
    void Guard(void* p)
    {
        // Blocks of the fixed pools have no list header.
        for (int i = 0; i < 8; ++i)
            if (const uint32_t* pool = reinterpret_cast<const uint32_t*>(pFixedPools[i]))
                if (reinterpret_cast<uint32_t>(p) >= pool[1] && reinterpret_cast<uint32_t>(p) < pool[1] + pool[2]) return;
        uint32_t* link = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(p) - 0x14);
        const int bad = ProbeBlock(reinterpret_cast<const uint8_t*>(link));
        // The unlink writes [prev] = next and [next + 4] = prev, so a dead neighbour is replaced by the spare block.
        if (bad & 1) link[1] = reinterpret_cast<uint32_t>(spareBlock);
        if (bad & 2) link[0] = reinterpret_cast<uint32_t>(spareBlock);
    }
    void __cdecl Free(void* p)
    {
        const bool lock = lockOn;
        if (lock) EnterCriticalSection(&poolCS);
        if (p && guardOn) Guard(p);
        shFree.unsafe_ccall(p);
        if (lock) LeaveCriticalSection(&poolCS);
    }

    // ---------------------------------------------------------------- 5. mirror matrix, 6. reset guard
    uintptr_t mirrorResume = 0;
    __declspec(naked) void MirrorMatrixStub()   // 0x626FA6: cmp eax, 1; mov edi, [esp+68]; jz 0x626FB1 (0x626FAF mov edi, ebx)
    {
        __asm
        {
            cmp  eax, 1
            jne  car
            mov  edi, dword ptr [esp + 0x68]
            test edi, edi
            jz   car
            jmp  dword ptr [mirrorResume]
        car:
            mov  edi, ebx
            jmp  dword ptr [mirrorResume]
        }
    }
    uintptr_t resetResume = 0;
    uint32_t* pBackBuffer = nullptr;            // [0x87097C]
    __declspec(naked) void BackBufferReleaseStub()   // 0x5BA6C2: mov eax, [0x87097C]; mov edx, [eax]; push eax; call [edx+8]
    {
        __asm
        {
            mov  eax, dword ptr [pBackBuffer]
            mov  eax, dword ptr [eax]
            test eax, eax
            jz   skip
            mov  edx, dword ptr [eax]
            push eax
            call dword ptr [edx + 8]
        skip:
            jmp  dword ptr [resetResume]
        }
    }

    // ---------------------------------------------------------------- 2. file request guard
    CRITICAL_SECTION fileCS;
    HANDLE fileReleased = nullptr;              // manual-reset: set by every release, reset under fileCS before a wait
    typedef int (__fastcall* Open_t)(uint8_t* self, void* edx, const char* path, int mode, int* out);
    typedef void (__fastcall* Release_t)(uint8_t* self, void* edx, int index);
    Open_t fnOpen = nullptr;
    Release_t fnRelease = nullptr;

    // Free request list: head +0x3C, tail +0x40, count +0x44.
    bool FreeEmpty(const uint8_t* self) { return *reinterpret_cast<const uint32_t*>(self + 0x3C) == 0 || *reinterpret_cast<const int*>(self + 0x44) <= 0; }

    int __fastcall OpenHook(uint8_t* self, void* edx, const char* path, int mode, int* out)
    {
        EnterCriticalSection(&fileCS);
        // An empty list waits up to 200 ms for a release. The event is reset while fileCS is held and set by the release
        // under fileCS, so a release between the check and the wait is not missed.
        const DWORD start = GetTickCount();
        while (FreeEmpty(self))
        {
            const DWORD waited = GetTickCount() - start;
            if (waited >= 200) break;
            ResetEvent(fileReleased);
            LeaveCriticalSection(&fileCS);
            WaitForSingleObject(fileReleased, 200 - waited);
            EnterCriticalSection(&fileCS);
        }
        if (FreeEmpty(self)) { LeaveCriticalSection(&fileCS); return -1; }   // "cannot open" instead of the NULL write
        const int r = fnOpen(self, edx, path, mode, out);
        LeaveCriticalSection(&fileCS);
        return r;
    }
    void __fastcall ReleaseHook(uint8_t* self, void* edx, int index)
    {
        EnterCriticalSection(&fileCS);
        fnRelease(self, edx, index);
        SetEvent(fileReleased);                 // wakes an open that waits for a free request
        LeaveCriticalSection(&fileCS);
    }

    // ---------------------------------------------------------------- 3. LAA: D3DX allocations below 2 GB
    HANDLE hLowHeap = nullptr;
    uintptr_t lowBase = 0, lowEnd = 0, d3dxLo = 0, d3dxHi = 0, fnMalloc = 0;
    SafetyHookInline shCrtFree = {};

    void* __cdecl NewHook(size_t n)
    {
        const uintptr_t ra = reinterpret_cast<uintptr_t>(_ReturnAddress());
        if (ra >= d3dxLo && ra < d3dxHi && hLowHeap)
            if (void* p = HeapAlloc(hLowHeap, 0, n ? n : 1)) return p;
        return reinterpret_cast<void* (__cdecl*)(size_t)>(fnMalloc)(n);
    }
    void __cdecl CrtFree(void* p)
    {
        const uintptr_t a = reinterpret_cast<uintptr_t>(p);
        if (a >= lowBase && a < lowEnd) { HeapFree(hLowHeap, 0, p); return; }
        shCrtFree.unsafe_ccall(p);
    }
    bool LowHeapCreate()
    {
        hLowHeap = HeapCreate(0, 1u << 20, 128u << 20);
        if (!hLowHeap) return false;
        MEMORY_BASIC_INFORMATION mbi = {};
        VirtualQuery(hLowHeap, &mbi, sizeof(mbi));
        lowBase = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
        uintptr_t a = lowBase;   // a fixed-size heap reserves one region; walk it to its end
        while (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) && reinterpret_cast<uintptr_t>(mbi.AllocationBase) == lowBase) a += mbi.RegionSize;
        lowEnd = a;
        if (lowEnd > 0x80000000u) { HeapDestroy(hLowHeap); hLowHeap = nullptr; lowBase = lowEnd = 0; return false; }
        return true;
    }

    bool ImageIsLAA()
    {
        const uint8_t* img = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
        const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew);
        return (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    }

    // jl (7C) -> jb (72) if the displacement matches. Already jb (patched by another plugin) is fine.
    void JlToJb(uint8_t* at, uint8_t disp)
    {
        if (at[0] == 0x7C && at[1] == disp) injector::WriteMemory<uint8_t>(at, 0x72, true);
    }

    // Makes a conditional jump unsigned: `from` -> `to` at the pattern's offset. Already `to` (another plugin) is fine.
    void SwapBytes(const char* pat, int offset, std::initializer_list<uint8_t> from, std::initializer_list<uint8_t> to)
    {
        auto p = hook::pattern(pat);
        if (p.size() != 1) return;
        uint8_t* at = p.get_first<uint8_t>(offset);
        if (std::equal(from.begin(), from.end(), at))
            injector::WriteMemoryRaw(at, const_cast<uint8_t*>(to.begin()), to.size(), true);
    }

    // Same signature as VirtualAlloc. D3DX's arena reservation (lpAddress 0, MEM_RESERVE) is placed below 2 GB.
    LPVOID WINAPI LowReserve(LPVOID addr, SIZE_T size, DWORD type, DWORD protect)
    {
        if (!addr && type == MEM_RESERVE)
        {
            const uintptr_t want = (size + 0xFFFF) & ~static_cast<SIZE_T>(0xFFFF);
            MEMORY_BASIC_INFORMATION mbi;
            for (uintptr_t a = 0x10000; a < 0x80000000u; )
            {
                if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi))) break;
                const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress), end = base + mbi.RegionSize;
                if (mbi.State == MEM_FREE)
                {
                    const uintptr_t b = (base + 0xFFFF) & ~static_cast<uintptr_t>(0xFFFF);
                    if (b < end && end - b >= want && b + want <= 0x80000000u)
                        if (LPVOID p = VirtualAlloc(reinterpret_cast<void*>(b), size, type, protect)) return p;
                }
                if (end <= a) break;
                a = end;
            }
        }
        return VirtualAlloc(addr, size, type, protect);
    }

    // Name of the module an address outside SPEED2.EXE belongs to; empty for addresses inside the game.
    std::string OwnerOutsideGame(uintptr_t a)
    {
        const uintptr_t img = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew);
        if (a >= img && a < img + nt->OptionalHeader.SizeOfImage) return {};
        HMODULE m = nullptr;
        char path[MAX_PATH] = "";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(a), &m) &&
            GetModuleFileNameA(m, path, MAX_PATH))
        {
            const char* name = strrchr(path, '\\');
            return name ? name + 1 : path;
        }
        return "another plugin";   // a trampoline in allocated memory
    }

    // Checks a function head: "" = still the game's bytes, otherwise who took it (jmp out of the game, or "changed").
    std::string HeadTakenBy(uintptr_t at, const std::initializer_list<uint8_t>& orig)
    {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(at);
        if (std::equal(orig.begin(), orig.end(), p)) return {};
        if (p[0] == 0xE9)
            if (std::string who = OwnerOutsideGame(injector::GetBranchDestination(at).as_int()); !who.empty()) return who;
        return "changed bytes (another plugin?)";
    }
}

class Stability
{
public:
    Stability()
    {
        WFP::onInitEvent() += []()
        {
            using namespace ST;
            CIniReader iniReader(WSF_INI);
            bPoolLock = iniReader.ReadInteger("STABILITY", "PoolLock", 1) != 0;
            bFileGuard = iniReader.ReadInteger("STABILITY", "FileGuard", 1) != 0;
            bLAAFix = iniReader.ReadInteger("STABILITY", "LAAFix", 1) != 0;
            bHeapGuard = iniReader.ReadInteger("STABILITY", "HeapGuard", 1) != 0;
            bMirrorFix = iniReader.ReadInteger("STABILITY", "MirrorCrashFix", 1) != 0;
            bResetGuard = iniReader.ReadInteger("STABILITY", "ResetGuard", 1) != 0;
            bNameGuard = iniReader.ReadInteger("STABILITY", "NameGuard", 1) != 0;

            // Find every site first. A different EXE leaves the module off with a message instead of crashing.
            auto pWareMalloc = hook::pattern("85 FF 74 18 68 ? ? ? ? 57 E8");                                                            // 0x440398 = bWareMalloc 0x440390 + 8
            auto pFree = hook::pattern("85 C0 74 10 8B 48 04 3B F9 ? 09 8B 70 08 03 F1 3B FE ? 44");                                     // 0x440555 = bFree 0x440540 + 0x15
            auto pStreamHeap = hook::pattern("3B D6 7C 0D 8B 41 08 3B E8 ? 06 03 C2 3B E8 ? 4E 8B 09 3B CF 75");                         // 0x5DA4DA
            auto pFileSys = hook::pattern("33 C0 C7 06 ? ? ? ? 89 46 28 89 46 24");                                                      // 0x6F6B83 (vtable 0x7C2E2C)
            auto pMalloc = hook::pattern("FF 35 ? ? ? ? FF 74 24 08 E8 ? ? ? ? 59 59 C3");                                               // 0x75C6C8 malloc, free at +0x12
            auto pD3DX = hook::pattern("8B F9 75 07 33 C0 E9 ? ? ? ? 53 33 DB 3B F3 0F 8E");                                             // 0x65BE21 (D3DX name / handle test)
            PatternCheck chk("Stability");
            chk.Need(pWareMalloc, "bWareMalloc"); chk.Need(pFree, "bFree"); chk.Need(pStreamHeap, "StreamHeap_Alloc"); chk.Need(pFileSys, "RealSystem file system");
            chk.Need(pMalloc, "CRT malloc / free"); chk.Need(pD3DX, "D3DX name test");
            if (!chk.Ok())
            {
                const std::string missing = chk.List("\n- ");
                DiagNote("Stability: OFF - this SPEED2.EXE is not v1.2 US, not found:%s", missing.c_str());
                MessageBoxA(nullptr, ("This SPEED2.EXE is not the one these fixes were made for (v1.2 US). Not found:" + missing +
                    "\n\nPool lock, file request guard and LAA fixes stay off; the game runs as without them.").c_str(),
                    "NFSU2UltimateFix - Stability", MB_ICONWARNING | MB_OK | MB_TOPMOST);
                return;
            }

            const uintptr_t wareMalloc = reinterpret_cast<uintptr_t>(pWareMalloc.get_first()) - 8;   // 0x440390
            const uintptr_t freeFn = reinterpret_cast<uintptr_t>(pFree.get_first()) - 0x15;           // 0x440540
            fnMalloc = reinterpret_cast<uintptr_t>(pMalloc.get_first());

            // 1. Pool lock: both functions or none, since a lock around one side would not close the race.
            // 4. Heap guard: on bFree.
            if (bPoolLock || bHeapGuard)
            {
                const std::string byWare = HeadTakenBy(wareMalloc, { 0x51, 0x53, 0x55, 0x57, 0x8B, 0x7C, 0x24, 0x18 });
                const std::string byFree = HeadTakenBy(freeFn, { 0x57, 0x8B, 0x7C, 0x24, 0x08 });
                if (!byFree.empty())
                {
                    if (byWare.empty() && bPoolLock)   // e.g. ForceLOD2 with HeapGuard on and its PoolLock off: only bFree is taken
                        DiagNote("Stability: PoolLock OFF - bFree is hooked by %s, bWareMalloc is not (turn its PoolLock on)", byFree.c_str());
                    else DiagNote("Stability: PoolLock / HeapGuard left to %s (bFree already hooked there)", byFree.c_str());
                }
                else
                {
                    pFixedPools = *reinterpret_cast<const uint32_t* const*>(freeFn + 0xE);   // mov edx, 0x82802C
                    spareBlock[0] = spareBlock[1] = reinterpret_cast<uint32_t>(spareBlock);
                    InitializeCriticalSectionAndSpinCount(&poolCS, 4000);
                    shFree = safetyhook::create_inline(freeFn, Free);
                    guardOn = shFree && bHeapGuard;
                    if (shFree && bPoolLock && byWare.empty())
                    {
                        shWareMalloc = safetyhook::create_inline(wareMalloc, WareMalloc);
                        lockOn = static_cast<bool>(shWareMalloc);
                    }
                    if (!shFree) DiagNote("Stability: PoolLock / HeapGuard FAILED (bFree hook)");
                    else DiagNote("Stability: PoolLock %s, HeapGuard %s", lockOn ? "on" : !bPoolLock ? "off" : !byWare.empty() ? "OFF (bWareMalloc taken by another plugin)" : "FAILED (hook)",
                                  guardOn ? "on" : "off");
                }
            }
            else DiagNote("Stability: PoolLock off, HeapGuard off");

            // 5. mirror matrix
            if (bMirrorFix)
            {
                auto m = hook::pattern("75 04 8B F9 EB 0B 83 F8 01 8B 7C 24 68 74 02 8B FB");   // 0x626FA0
                if (m.size() == 1)
                {
                    mirrorResume = reinterpret_cast<uintptr_t>(m.get_first(0x11));               // 0x626FB1
                    injector::MakeJMP(m.get_first(6), MirrorMatrixStub, true);                   // 0x626FA6
                }
                DiagNote("Stability: MirrorCrashFix %s", m.size() == 1 ? "on" : "not installed (site changed by another plugin?)");
            }

            // 6. reset guard
            if (bResetGuard)
            {
                auto r = hook::pattern("89 3D ? ? ? ? A1 ? ? ? ? 8B 10 50 FF 52 08 A1");          // 0x5BA6BC
                if (r.size() == 1)
                {
                    pBackBuffer = *r.get_first<uint32_t*>(7);                                     // 0x87097C
                    resetResume = reinterpret_cast<uintptr_t>(r.get_first(6 + 11));              // 0x5BA6CD
                    injector::MakeJMP(r.get_first(6), BackBufferReleaseStub, true);              // 0x5BA6C2
                }
                DiagNote("Stability: ResetGuard %s", r.size() == 1 ? "on" : "not installed (site changed by another plugin?)");
            }

            // 7. Name guard: the two vsprintf calls of FEngHashString.
            if (bNameGuard)
            {
                auto h1 = hook::pattern("51 8D 54 24 08 52 E8 ? ? ? ? 8D 44 24 0C 50 E8");               // 0x50B9A2, call at +6
                auto h2 = hook::pattern("51 8D 54 24 08 52 E8 ? ? ? ? 8A 4C 24 0C 83 C4 0C");            // 0x50B9D2, call at +6
                const bool ok = h1.size() == 1 && h2.size() == 1 &&
                                injector::GetBranchDestination(h1.get_first(6)).as_int() == injector::GetBranchDestination(h2.get_first(6)).as_int();
                if (ok)
                {
                    fnVSPrintf = injector::GetBranchDestination(h1.get_first(6)).as_int();
                    injector::MakeCALL(h1.get_first(6), NameFormat, true);
                    injector::MakeCALL(h2.get_first(6), NameFormat, true);
                }
                DiagNote("Stability: NameGuard %s", ok ? "on" : "not installed (site changed by another plugin?)");
            }

            // 2. File request guard: vtable slots 3 (open) and 4 (release).
            if (bFileGuard)
            {
                uintptr_t* vt = *pFileSys.get_first<uintptr_t*>(4);
                std::string by = OwnerOutsideGame(vt[3]);
                if (by.empty()) by = OwnerOutsideGame(vt[4]);
                if (!by.empty()) DiagNote("Stability: FileGuard left to %s (file system slots already replaced)", by.c_str());
                else if (!(fileReleased = CreateEventW(nullptr, TRUE, FALSE, nullptr))) DiagNote("Stability: FileGuard FAILED (event)");
                else
                {
                    InitializeCriticalSectionAndSpinCount(&fileCS, 4000);
                    fnOpen = reinterpret_cast<Open_t>(vt[3]);
                    fnRelease = reinterpret_cast<Release_t>(vt[4]);
                    injector::WriteMemory(&vt[3], reinterpret_cast<uintptr_t>(&OpenHook), true);
                    injector::WriteMemory(&vt[4], reinterpret_cast<uintptr_t>(&ReleaseHook), true);
                    DiagNote("Stability: FileGuard on");
                }
            }
            else DiagNote("Stability: FileGuard off");

            // 3. LAA: only when the EXE is large address aware.
            if (!bLAAFix) DiagNote("Stability: LAAFix off");
            else if (!ImageIsLAA()) DiagNote("Stability: WARNING - SPEED2.EXE has no 4 GB patch, the game can use only 2 GB. "
                                             "With HD texture or car mods this is the usual 'out of memory' crash. Apply a 4 GB patch (see readme).");
            if (bLAAFix && ImageIsLAA())
            {
                uint8_t* f = reinterpret_cast<uint8_t*>(freeFn);
                JlToJb(f + 0x1E, 0x09);                                  // 0x44055E
                JlToJb(f + 0x27, 0x44);                                  // 0x440567
                uint8_t* s = pStreamHeap.get_first<uint8_t>();
                JlToJb(s + 0x09, 0x06);                                  // 0x5DA4E3
                JlToJb(s + 0x0F, 0x4E);                                  // 0x5DA4E9
                SwapBytes("0F 67 C7 0F 7E 47 FC ? B4 8B 06 8B D8", 7, { 0x7C }, { 0x72 });               // 0x719C5C VP6 movie scaler
                SwapBytes("0F 67 D7 0F 7E 57 FC ? A8 0F 6F 06", 7, { 0x7C }, { 0x72 });                  // 0x719D30 VP6 movie scaler (MMX)
                SwapBytes("0F EF F6 3B 45 14 ? ? A1 00 00 00 8B F8", 6, { 0x0F, 0x8D }, { 0x0F, 0x83 }); // 0x76EC86 D3DX MMX box filter
                SwapBytes("89 55 FC 8B C2 3B FB ? 71 0F 6F 07", 7, { 0x7D }, { 0x73 });                  // 0x76ECA2
                SwapBytes("0F 67 C4 0F 7F 01 ? 8F 8B 55 FC", 6, { 0x7C }, { 0x72 });                     // 0x76ED13
                SwapBytes("03 55 1C 3B 45 14 ? ? 5F FF FF FF 0F 77", 6, { 0x0F, 0x8C }, { 0x0F, 0x82 }); // 0x76ED27

                // D3DX below 2 GB: hook free 0x75C6DA and redirect operator new (0x575620: jmp malloc).
                const char* lowState = "NOT moved (low heap / hook failed)";
                std::string by = HeadTakenBy(fnMalloc + 0x12, { 0x6A, 0x0C, 0x68 });
                uintptr_t newThunk = 0;
                if (by.empty())
                {
                    auto thunks = hook::pattern("E9 ? ? ? ? 90 90 90 90 90 90 90 90 90 90 90");
                    for (size_t i = 0; i < thunks.size(); ++i)
                    {
                        const uintptr_t a = reinterpret_cast<uintptr_t>(thunks.get(i).get<void>(0));
                        if (injector::GetBranchDestination(a).as_int() == fnMalloc) { if (newThunk) { newThunk = 0; break; } newThunk = a; }
                    }
                    if (!newThunk) by = "another plugin (operator new no longer jumps to malloc)";
                }
                if (!by.empty())
                {
                    DiagNote("Stability: D3DX allocations below 2 GB left to %s", by.c_str());
                    lowState = "left to the other plugin";
                }
                else
                {
                    const uintptr_t anchor = reinterpret_cast<uintptr_t>(pD3DX.get_first());   // the D3DX code 0x63C000..0x6E0000
                    d3dxLo = anchor - (0x65BE21 - 0x63C000);
                    d3dxHi = anchor + (0x6E0000 - 0x65BE21);
                    if (LowHeapCreate())
                    {
                        shCrtFree = safetyhook::create_inline(fnMalloc + 0x12, CrtFree);   // free 0x75C6DA
                        if (shCrtFree) { injector::MakeJMP(newThunk, NewHook, true); lowState = "below 2 GB"; }
                    }
                    // The effect compiler's arena: call [VirtualAlloc] (FF 15) -> call LowReserve + nop.
                    auto arena = hook::pattern("75 0C 6A 00 ? ? ? ? ? ? 85 C0 89 45 FC");                   // 0x671D19
                    if (shCrtFree && arena.size() == 1 && *arena.get_first<uint8_t>(4) == 0xFF && *arena.get_first<uint8_t>(5) == 0x15)
                    {
                        injector::MakeCALL(arena.get_first(4), LowReserve, true);
                        injector::MakeNOP(arena.get_first(9), 1, true);
                    }
                }
                DiagNote("Stability: LAAFix on (4 GB patch found): unsigned compares in bFree / StreamHeap_Alloc, D3DX allocations %s", lowState);
            }
        };
    }
} Stability;
