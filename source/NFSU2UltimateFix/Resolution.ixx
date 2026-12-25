module;

#include <stdafx.h>
#include <d3d9.h>

export module Resolution;

import ComVars;
import Diagnostics;
import Windowed;

struct Res
{
    int width;
    int height;
    int refreshRate;
};

std::vector<Res> ResList;
std::vector<std::string> ResListText;
std::vector<int> dwSupportedResolutionsArray;
int cachedWidth, cachedHeight;

namespace DALOptions
{
    uint8_t* byte_8709D1 = nullptr;

    SafetyHookInline shIncScreenRes = {};
    void __fastcall IncScreenRes(void* _this, void* edx, int a2, int actionId)
    {
        const int MAX_RES_INDEX = (int)ResList.size() - 1;

        int oldRes = g_RacingResolution;
        int newRes = oldRes;

        if (actionId == 0xB5971BF1)
        {
            if (oldRes < MAX_RES_INDEX)
            {
                newRes = oldRes + 1;
                while (newRes < MAX_RES_INDEX && !dwSupportedResolutionsArray[newRes])
                    newRes++;
            }
        }
        else if (actionId == 0x9120409E && oldRes > 0)
        {
            newRes = oldRes - 1;
            while (newRes > 0 && !dwSupportedResolutionsArray[newRes])
                newRes--;
        }

        g_RacingResolution = newRes;

        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(_this);
        using UpdateFn = void (__thiscall*)(void*);
        UpdateFn update = reinterpret_cast<UpdateFn>(vtable[3]);

        if (dwSupportedResolutionsArray[newRes])
        {
            if (newRes != oldRes)
                *byte_8709D1 = 1;

            update(_this);
        }
        else
        {
            g_RacingResolution = oldRes;
            update(_this);
        }
    }
}

void __stdcall GetResolution(int* outWidth, int* outHeight)
{
    if (!outWidth || !outHeight)
        return;

    if (g_RacingResolution < 0 || g_RacingResolution >= (int)ResList.size())
    {
        auto desktopRes = GetDesktopRes();
        *outWidth = std::get<0>(desktopRes);
        *outHeight = std::get<1>(desktopRes);
    }
    else
    {
        *outWidth = ResList[g_RacingResolution].width;
        *outHeight = ResList[g_RacingResolution].height;
    }
}

SafetyHookInline shsub_5BF610 = {};
void __stdcall GetRacingResolution(int* outWidth, int* outHeight)
{
    GetResolution(outWidth, outHeight);
    const int scale = dwWindowedMode ? RenderScaleRunning() : 100;   // the game gets the picture size; the device renders at RenderScale
    cachedWidth = *outWidth * scale / 100;
    cachedHeight = *outHeight * scale / 100;
    onResChange().executeAll(cachedWidth, cachedHeight);
}

// 0x5B9A60 fills the present parameters (0x86F870) for CreateDevice and every Reset. FullScreen_RefreshRateInHz (+0x30)
// stays 0, the driver's default, which in exclusive fullscreen is often 60 Hz. The highest rate the adapter lists for the
// chosen size goes in instead (only rates D3D itself lists, so CreateDevice / Reset never get one they refuse).
SafetyHookInline shFillPresentParams = {};
// After a failed Reset, 0x5D1C40 fills the parameters again (0x5D1D06, 0x5D1D69) and finally lowers the resolution.
// Those calls keep the driver's default rate, so a refused rate never costs the chosen size.
void __cdecl FillPresentParams(int width, int height)
{
    const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    shFillPresentParams.unsafe_ccall(width, height);
    auto* pp = reinterpret_cast<D3DPRESENT_PARAMETERS*>(0x86F870);
    auto* d3d = *reinterpret_cast<IDirect3D9**>(0x870970);
    const UINT adapter = *reinterpret_cast<const UINT*>(0x8709AC);
    if (pp->Windowed || !d3d || (caller >= 0x5D1C40 && caller < 0x5D1E18)) return;
    // the mode list takes display formats only
    const D3DFORMAT fmt = pp->BackBufferFormat == D3DFMT_A8R8G8B8 ? D3DFMT_X8R8G8B8 : pp->BackBufferFormat == D3DFMT_A1R5G5B5 ? D3DFMT_X1R5G5B5 : pp->BackBufferFormat;
    UINT best = 0;
    for (UINT i = 0, n = d3d->GetAdapterModeCount(adapter, fmt); i < n; ++i)
    {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(d3d->EnumAdapterModes(adapter, fmt, i, &m)) && m.Width == pp->BackBufferWidth && m.Height == pp->BackBufferHeight)
            best = (std::max)(best, m.RefreshRate);
    }
    pp->FullScreen_RefreshRateInHz = best;
}

SafetyHookInline shGetLocalizedString = {};
char* __cdecl GetLocalizedString(int hash)
{
    return shGetLocalizedString.unsafe_ccall<char*>(hash);
}

SafetyHookInline shGetLocalizedWideString = {};
char __cdecl GetLocalizedWideString(wchar_t* out, int size, int hash)
{
    return shGetLocalizedWideString.unsafe_ccall<char>(out, size, hash);
}

namespace FEString
{
    void (__fastcall* SetString)(void* FEString, void* edx, const char* str) = nullptr;
}

namespace DALLangHash
{
    void (__cdecl* FEngSetLanguageHash)(void* FEString, int hash) = nullptr;

    SafetyHookInline shGetLocg_RacingResolution = {};
    void __fastcall GetLocg_RacingResolution(void** _this, void* edx)
    {
        FEngSetLanguageHash(_this[11], 0xA9A76BBA);

        if (g_RacingResolution < 0 || g_RacingResolution >= (int)ResList.size())
            return FEString::SetString(_this[12], edx, "undefined");

        FEString::SetString(_this[12], edx, ResListText[g_RacingResolution].c_str());
    }
}

// 0x5D1C40 runs after a resolution change in the options. In a window, the hook then resizes the window and updates the HUD size.
SafetyHookInline shsub_5D1C40 = {};
void __cdecl sub_5D1C40()
{
    shsub_5D1C40.unsafe_ccall();

    if (dwWindowedMode)
    {
        // Place the window for the new picture size on the chosen monitor (Windowed.ixx, same as at start and in the menu).
        int Width, Height;
        GetRacingResolution(&Width, &Height);
        WindowPlace(Width, Height);
        // Report the new picture size to the HUD even when the window keeps its size (no WM_SIZE arrives then).
        cachedWidth = Width * RenderScaleRunning() / 100;
        cachedHeight = Height * RenderScaleRunning() / 100;
        onResChange().executeAll(cachedWidth, cachedHeight);
        RECT r;
        GetWindowRect(hWnd, &r);
        WindowRect->left = r.left;
        WindowRect->top = r.top;
        WindowRect->right = r.right;
        WindowRect->bottom = r.bottom;
    }
}

SafetyHookInline shWndProc = {};
LRESULT __stdcall WndProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    switch (Msg)
    {
        case WM_SYSKEYDOWN:
        {
            if (dwWindowedMode && wParam == VK_MENU)
                return 0;
        }
        break;
        case WM_SETCURSOR:
        {
            if (dwWindowedMode && LOWORD(lParam) != HTCLIENT)
                return DefWindowProc(hWnd, Msg, wParam, lParam);
        }
        break;
        case WM_SIZE:
        {
            // Minimized (alt-tab out of fullscreen too): 0 x 0 would make the aspect ratio and the HUD scale NaN / infinite.
            // The size that comes with the restore sets everything again.
            if (wParam == SIZE_MINIMIZED || !LOWORD(lParam) || !HIWORD(lParam))
                break;
            // In a window the picture size is the back buffer size, whatever the window's size
            // (fitted to the screen, RenderScale, dragged). D3D scales it into the window,
            // so the HUD and everything drawn in pixels follow the back buffer.
            if (dwWindowedMode && LOWORD(lParam) && HIWORD(lParam))
            {
                int w, h;
                GetResolution(&w, &h);
                cachedWidth = w * RenderScaleRunning() / 100;
                cachedHeight = h * RenderScaleRunning() / 100;
            }
            else
            {
                cachedWidth = LOWORD(lParam);
                cachedHeight = HIWORD(lParam);
            }
            onResChange().executeAll(cachedWidth, cachedHeight);
        }
        break;
    }

    return shWndProc.unsafe_stdcall<LRESULT>(hWnd, Msg, wParam, lParam);
}

export std::pair<int, int> GetRes()
{
    return { cachedWidth, cachedHeight };
}

// the picture size picked in the options (once the game has read its settings)
export std::pair<int, int> GetChosenRes()
{
    int w = 0, h = 0;
    GetResolution(&w, &h);
    return { w, h };
}

export float GetAspectRatio()
{
    auto [Width, Height] = GetRes();
    if (Width <= 0 || Height <= 0) std::tie(Width, Height) = GetChosenRes();   // before the first resolution event: the chosen size, not 0 / 0
    return static_cast<float>(Width) / static_cast<float>(Height);
}

class Resolution
{
public:
    Resolution()
    {
        WFP::onInitEvent() += []()
        {
            for (const auto& res : GetResolutionsList(false))
            {
                auto [width, height, refresh] = res;
                ResList.push_back({ width, height, refresh });
                auto label = std::format("{}x{}", width, height);
                ResListText.push_back(label);
                dwSupportedResolutionsArray.push_back(1);
            }

            // The resolution list replaces the game's; every site must be there, otherwise the game keeps its own list.
            auto pSupported = hook::pattern("8B 0C 85 ? ? ? ? 85 C9 75 ? 85 C0");
            auto pSupported2 = hook::pattern("8B 0C 85 ? ? ? ? 85 C9 75 ? 48");
            auto pChanged = FindCounted("C6 05 ? ? ? ? ? ? ? FF 50", "C6 05 ? ? ? ? ? 8B 14 85");      // counted in full once (chk.Counted)
            auto pIncRes = FindCounted("8B 54 24 ? 81 FA ? ? ? ? A1 ? ? ? ? 56", "8B 44 24 ? 3D ? ? ? ? 75 ? A1");
            auto pStore1 = hook::pattern("89 35 ? ? ? ? A1 ? ? ? ? 89 35");
            auto pStore2 = hook::pattern("89 35 ? ? ? ? E8 ? ? ? ? 83 C4 ? E8 ? ? ? ? A1");
            auto pStore3 = hook::pattern("89 35 ? ? ? ? E8 ? ? ? ? 81 3D");
            auto pGetRes = hook::pattern("A1 ? ? ? ? 83 F8 ? 0F 87 ? ? ? ? FF 24 85 ? ? ? ? 8B 44 24");
            auto pLangHash = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? 83 C4 ? 83 F8 ? 77 ? FF 24 85 ? ? ? ? 8B 4E");
            auto pSetString = hook::pattern("E8 ? ? ? ? 5F 81 C4");
            auto pResText = hook::pattern("56 8B F1 8B 46 ? 68 ? ? ? ? 50 E8 ? ? ? ? A1 ? ? ? ? 83 C4 ? 83 F8 ? 77");
            auto pRegSet = hook::pattern("6A ? 68 ? ? ? ? 6A ? 6A ? 68 ? ? ? ? 52 FF D6 8B 44 24 ? 6A ? 68 ? ? ? ? 6A");
            auto pRegGet = hook::pattern("8B 44 24 ? 8D 4C 24 ? 51 68 ? ? ? ? 8D 54 24 ? 52 6A ? 68 ? ? ? ? 50 89 7C 24 ? 89 7C 24 ? FF D6 8B 44 24 ? 8D 4C 24 ? 51 68 ? ? ? ? 8D 54 24 ? 52 6A ? 68 ? ? ? ? 50 89 7C 24 ? 89 7C 24 ? FF D6 8B 4C 24");
            auto pAfterChange = hook::pattern("E8 ? ? ? ? C6 05 ? ? ? ? ? 39 3D");
            auto pWndProc = hook::pattern("C7 44 24 ? ? ? ? ? 89 74 24 ? 89 74 24 ? FF D5");
            PatternCheck chk("Resolution list");
            chk.Need(pSupported, "supported resolutions"); chk.Need(pSupported2, "supported resolutions");
            chk.Counted(pChanged, "resolution changed flag"); chk.Counted(pIncRes, "IncScreenRes"); chk.Need(pStore1, "resolution store");
            chk.Need(pStore2, "resolution store"); chk.Need(pStore3, "resolution store"); chk.Need(pGetRes, "GetRacingResolution");
            chk.Need(pLangHash, "FEngSetLanguageHash"); chk.Need(pSetString, "FEString::SetString"); chk.Need(pResText, "resolution text");
            chk.Need(pRegSet, "resolution save", 8); chk.Need(pRegGet, "resolution load"); chk.Need(pAfterChange, "resolution change");
            chk.Need(pWndProc, "WndProc");
            // An empty list would hand the game a null table and an index range of -1.
            if (ResList.empty()) DiagNote("Resolution list: OFF - Windows lists no display modes; the game keeps its own list");
            else if (chk.Report())
            {
                auto pattern = pSupported;
                auto pSupportedResolutionsArray = *pattern.get_first<void*>(3);

                injector::AdjustPointer(pattern.get_first(), dwSupportedResolutionsArray.data(), pSupportedResolutionsArray, pSupportedResolutionsArray);

                pattern = pSupported2;
                injector::AdjustPointer(pattern.get_first(), dwSupportedResolutionsArray.data(), pSupportedResolutionsArray, pSupportedResolutionsArray);

                pattern = pChanged;
                DALOptions::byte_8709D1 = *pattern.get_first<uint8_t*>(2);

                pattern = pIncRes;
                DALOptions::shIncScreenRes = safetyhook::create_inline(pattern.get_first(), DALOptions::IncScreenRes);

                pattern = pStore1;
                injector::MakeNOP(pattern.get_first(), 6, true);

                pattern = pStore2;
                injector::MakeNOP(pattern.get_first(), 6, true);

                pattern = pStore3;
                injector::MakeNOP(pattern.get_first(), 6, true);

                pattern = pGetRes;
                shsub_5BF610 = safetyhook::create_inline(pattern.get_first(), GetRacingResolution);

                pattern = pLangHash;
                DALLangHash::FEngSetLanguageHash = (decltype(DALLangHash::FEngSetLanguageHash))injector::GetBranchDestination(pattern.get_first()).as_int();

                pattern = pSetString;
                FEString::SetString = (decltype(FEString::SetString))injector::GetBranchDestination(pattern.get_first()).as_int();

                pattern = pResText;
                DALLangHash::shGetLocg_RacingResolution = safetyhook::create_inline(pattern.get_first(), DALLangHash::GetLocg_RacingResolution);

                pattern = pRegSet;
                static auto RacingResolutionSet = safetyhook::create_mid(pattern.count_hint(8).get(7).get<void*>(7), [](SafetyHookContext& regs)
                {
                    int index = g_RacingResolution;
                    if (index >= 0 && index < (int)ResList.size())
                    {
                        static int packed = 0;
                        int width = ResList[index].width;
                        int height = ResList[index].height;
                        // Pack width and height as shorts into an int, and set sign bit as flag: (width << 16) | height | 0x80000000
                        packed = (width << 16) | (height & 0xFFFF) | 0x80000000;
                        *(int**)(regs.esp + 0) = &packed;
                    }
                });

                pattern = pRegGet;
                static auto RacingResolutionGet = safetyhook::create_mid(pattern.get_first(0), [](SafetyHookContext& regs)
                {
                    int packed = g_RacingResolution;
                    int index = -1;
                    if (packed & 0x80000000) // Sign bit set, it's packed
                    {
                        int width = (packed & 0x7FFF0000) >> 16;
                        int height = packed & 0xFFFF;
                        for (size_t i = 0; i < ResList.size(); ++i)
                        {
                            if (ResList[i].width == width && ResList[i].height == height)
                            {
                                index = (int)i;
                                break;
                            }
                        }
                    }
                    // If not packed or not found, default to desktop resolution index
                    if (index == -1)
                    {
                        auto [deskW, deskH] = GetDesktopRes();
                        for (size_t i = 0; i < ResList.size(); ++i)
                        {
                            if (ResList[i].width == deskW && ResList[i].height == deskH)
                            {
                                index = (int)i;
                                break;
                            }
                        }
                        // desktop size not in the list (custom resolution, odd scaling): the largest mode that fits the desktop,
                        // else the largest mode, never the smallest
                        for (int pass = 0; index == -1 && pass < 2; ++pass)
                        {
                            long long best = -1;
                            for (size_t i = 0; i < ResList.size(); ++i)
                            {
                                const long long area = 1LL * ResList[i].width * ResList[i].height;
                                if ((pass || (ResList[i].width <= deskW && ResList[i].height <= deskH)) && area > best) { best = area; index = (int)i; }
                            }
                        }
                        if (index == -1) index = 0;
                    }
                    g_RacingResolution = index;
                });

                pattern = pAfterChange;
                shsub_5D1C40 = safetyhook::create_inline(injector::GetBranchDestination(pattern.get_first()).as_int(), sub_5D1C40);

                pattern = pWndProc;
                shWndProc = safetyhook::create_inline(*pattern.get_first<void*>(4), WndProc);
            }

            auto pLocString = hook::pattern("E8 ? ? ? ? 8B 4C 24 ? 83 C4 ? 50 51 E8 ? ? ? ? 8B 47");
            auto pLocWideString = hook::pattern("E8 ? ? ? ? 83 C4 ? 84 C0 8D 84 24");
            PatternCheck strings("Resolution string hooks");
            strings.Need(pLocString, "GetLocalizedString call"); strings.Need(pLocWideString, "GetLocalizedWideString call");
            if (strings.Report())
            {
                shGetLocalizedString = safetyhook::create_inline(injector::GetBranchDestination(pLocString.get_first()).as_int(), GetLocalizedString);
                shGetLocalizedWideString = safetyhook::create_inline(injector::GetBranchDestination(pLocWideString.get_first()).as_int(), GetLocalizedWideString);
            }

            // exclusive fullscreen only (a window mode needs a restart to leave; Windowed.ixx hooks the same function for RenderScale)
            if (CIniReader(WSF_INI).ReadInteger("DISPLAY", "WindowedMode", 4) == 0)
            {
                auto pattern = hook::pattern("57 33 C0 B9 0E 00 00 00 BF ? ? ? ? F3 AB A1 ? ? ? ? 33 FF 3B C7 74 23");   // 0x5B9A60 present parameters
                if (pattern.size() == 1 && *pattern.get_first<uint32_t>(9) == 0x86F870)                                    // mov edi, 0x86F870 (written below)
                    shFillPresentParams = safetyhook::create_inline(pattern.get_first(), FillPresentParams);
            }

            onResChange() += [](int Width, int Height)
            {
                if (cFEng::pInstance && *cFEng::pInstance)
                    cFEng::MakeLoadedPackagesDirty(*cFEng::pInstance, 0);
            };
        };
    }
} Resolution;