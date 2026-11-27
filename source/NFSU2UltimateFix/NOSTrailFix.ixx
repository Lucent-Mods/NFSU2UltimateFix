module;

#include <stdafx.h>

export module NOSTrailFix;

import ComVars;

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
                const uintptr_t fn = injector::GetBranchDestination(pattern.get_first()).as_int();   // 0x61AD80: mov eax, [eFrameCounter]
                if (*reinterpret_cast<const uint8_t*>(fn) == 0xA1)
                {
                    pFrameCounter = *reinterpret_cast<const uint32_t* const*>(fn + 1);
                    shUpdateCarStreakingFlares = safetyhook::create_inline(fn, UpdateCarStreakingFlares);
                }
            }
        };
    }
} NOSTrailFix;