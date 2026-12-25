module;

#include <stdafx.h>
#include <d3d9.h>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

export module Frontend;

import ComVars;
import Diagnostics;
import Resolution;

// HUD layout, set from the INI and the Advanced options page.
export int  HudLayoutScale();            // percent, 50..125
export int  HudLayoutSafeZone();         // percent, 0..10
export void HudLayoutSet(int scalePercent, int safeZonePercent);
export bool HudLayoutActive();

std::optional<float> fHudAspectRatioConstraint;
bool bHudConstraintIsRatio = false;   // written as a ratio (16:9, 21/9, 5760x1080), so never treated as a raw offset
float fWidescreenHudOffset = 120.0f;
void (__cdecl* eSetCurrentRenderTarget)(int a1) = nullptr;

namespace FEScale
{
    float fFEScale = 1.0f;
    float fCalcFEScale = 1.0f;
    float fFMVScale = 1.0f;
    float fCalcFMVScale = 1.0f;
    bool bEnabled = false;
    bool bAutoFitFE = false;
    bool bAutoFitFMV = true;
    bool bFMVFillWidth = false;   // FMVFillWidth = 1: on screens wider than 16:9 the movie fills the width (more is cropped top and bottom)
    bool bMovieFlag = false;

    injector::hook_back<void(__cdecl*)(D3DMATRIX*, uint32_t)> hbSetTransformHook;
    void __cdecl SetTransformHook(D3DMATRIX* mat, uint32_t EVIEW_ID)
    {
        D3DMATRIX cMat;
        memcpy(&cMat, mat, sizeof(D3DMATRIX));

        if (bMovieFlag)
        {
            cMat._11 = fCalcFMVScale;
            cMat._22 = fCalcFMVScale;
        }
        else
        {
            cMat._11 *= fCalcFEScale;
            cMat._22 *= fCalcFEScale;
        }

        return hbSetTransformHook.fun(&cMat, EVIEW_ID);
    }

    void Update()
    {
        fCalcFEScale = fFEScale;
        fCalcFMVScale = fFMVScale;
        float fAspectRatio = GetAspectRatio();

        if (bAutoFitFE)
            fCalcFEScale *= fAspectRatio / (4.0f / 3.0f);
        if (bAutoFitFMV)
            fCalcFMVScale *= fAspectRatio / (16.0f / 9.0f);

        if (fCalcFEScale > fFEScale)
            fCalcFEScale = fFEScale;

        if (fCalcFMVScale > fFMVScale && !(bAutoFitFMV && bFMVFillWidth))
            fCalcFMVScale = fFMVScale;
    }

    void SetMovieFlag()
    {
        bMovieFlag = true;
        // execute a draw call for the FE to set the transform (similar to Pro Street)
        eSetCurrentRenderTarget(0);
    }

    void UnsetMovieFlag()
    {
        bMovieFlag = false;
        eSetCurrentRenderTarget(0);
    }
}

// ---------------------------------------------------------------- HUD layout
// The race HUD is drawn on the game's 640x480 canvas, which WidescreenFix widens to the screen's aspect (square pixels, centred).
//  1. Packages: HUD_SingleRace, HUD_Short_Track, HUD_Drag, HUD_Drift and Chyron_IG (EA Trax).
//     The split-screen HUDs are not used on PC.
//  2. Anchors: every root object gets an anchor (left / centre / right, top / middle / bottom) from its package position
//     the first time it is seen. The minimap's runtime entities (blips) take the minimap's anchor.
//  3. Transform: in MakeRenderMatrix (0x51B2EB, root objects only; children follow through their group's matrix) each object
//     - moves with its anchor from the 4:3 edge to the HUD edge (HudAspectRatioConstraint),
//     - scales around its anchor (HUDScale),
//     - and moves inward (HUDSafeZone).
//     Objects that cover the whole canvas (size at FEObjData +0x38) are left out.
//  4. Only the render matrix changes. The game's own coordinates stay untouched, so code that combines positions
//     (blips and map, bars and backing) stays consistent. At 4:3, 100 % and 0 % nothing moves.
//  5. This replaces the old .dat position table, whose 4 hooks matched exact positions and wrote into package data.
namespace HUDL
{
    int nScale = 100, nSafe = 0;
    float hw = 320.0f;                    // half width of the HUD frame in canvas units (320 + the widescreen offset)
    bool bActive = false;
    struct Anchor { const uint8_t* data; int8_t ax, ay; uint32_t name; };
    std::vector<Anchor> anchors;          // the current HUD package's root objects, sorted by data pointer
    const uint8_t* curPkg = nullptr;
    std::vector<const uint8_t*> listData;           // curPkg's FEObjData pointers in list order (to notice a reload)
    bool inHud = false;
    std::unordered_map<uint64_t, int16_t> known;   // (package hash << 32 | object hash) -> anchor, from the first sight

    constexpr uint32_t kHudPackages[] = { 0x0EB1F7E5 /* HUD_SingleRace */, 0xA435E5CC /* HUD_Short_Track */, 0x103A7046 /* HUD_Drag */,
                                          0x7FA78FA1 /* HUD_Drift */, 0x26691D4A /* Chyron_IG */ };
    uint32_t HashUpper(const char* str) { return StringHashUpper(str); }   // the game's FEHashUpper
    std::unordered_set<uint32_t> minimapNames;   // the minimap's entities (MinimapEntityNames 0x7F6828: <NAME>_N)
    void InitNames()
    {
        static const char* kNames[] = { "AIRACERINDICATOR", "STARTLINEINDICATOR", "CRIBINDICATOR", "PLAYERCARINDICATOR", "PAINTSHOPINDICATOR",
            "PARTSSHOPINDICATOR", "ICESHOPINDICATOR", "PERFORMANCESHOPINDICATOR", "CARLOTINDICATOR", "SHOWCASEINDICATOR", "CIRCUITEVENTINDICATOR",
            "DRAGEVENTINDICATOR", "STREETEVENTINDICATOR", "DRIFTEVENTINDICATOR", "SPRINTEVENTINDICATOR", "URLEVENTINDICATOR", "SUVEVENTINDICATOR" };
        char buf[64];
        for (const char* n : kNames)
            for (int i = 0; i < 16; ++i) { snprintf(buf, sizeof(buf), "%s_%d", n, i); minimapNames.insert(HashUpper(buf)); }   // the packages go up to _8 (URLEVENTINDICATOR_8)
        minimapNames.insert(HashUpper("STARTLINEINDICATOR"));   // the start line mark on the minimap
        minimapNames.insert(HashUpper("MINIMAP_NORTH_INDICATOR"));   // the game places it on the map's rim every frame (package y 70, map 142)
    }

    // Elements in the middle band that belong to a neighbour. They scale and move with it.
    std::unordered_map<uint32_t, int16_t> overrides;
    void InitOverrides()
    {
        auto set = [](const char* n, int ax, int ay) { overrides[HashUpper(n)] = static_cast<int16_t>((ax << 8) | (ay & 0xFF)); };
        set("WrongWayImage", -1, 1); set("GPS_Search_Group", -1, 1);                                   // on / at the minimap
        set("BestTimeCounter", 1, -1); set("Leader_bottom", 1, -1);                                    // the leaderboard, top right
        set("Cash_Bank", 1, -1);                                                                        // "Bank Reward: n": its Cash_Animate script plays it at (283, -163), under the bank
        set("SP_Trick_Type", 1, 1); set("SP_Trick_Point", 1, 1); set("SlowMessage", 1, 1);           // texts at the tachometer / N2O
        // The drift HUD's multiplier group (X2 .. X5, "Gain X with") sits at y -66, but its texts are drawn about 85 units higher,
        // between Best and Total in the top left corner. It has no name in the package, only this hash.
        overrides[0x7BE44FAA] = static_cast<int16_t>((-1 << 8) | (-1 & 0xFF));
    }

    // Root objects that belong to another root object take its anchor, so both scale around the same point.
    // The drag HUD's engine heat bar is a separate root object next to the tachometer group #5164D4EA.
    std::unordered_map<uint32_t, uint32_t> follows;
    void InitFollows() { follows[HashUpper("HEAT_Bar")] = 0x5164D4EA; }

    int16_t Classify(uint32_t name, float x, float y)
    {
        if (minimapNames.count(name)) return (-1 << 8) | (1 & 0xFF);                       // with the minimap: left, bottom
        if (auto o = overrides.find(name); o != overrides.end()) return o->second;
        if (name >= 0x2A37A680 && name <= 0x2A37A685) return (0 << 8) | (1 & 0xFF);       // a text family parked below the screen and placed by code: centre
        const int ax = x < -107.0f ? -1 : x > 107.0f ? 1 : 0;
        const int ay = y < -80.0f ? -1 : y > 80.0f ? 1 : 0;
        return static_cast<int16_t>((ax << 8) | (ay & 0xFF));
    }

    // Called after the package's BeginPackageRendering (0x53673E, edi = FEPackage).
    void BeginPackage(const uint8_t* pkg)
    {
        inHud = false;
        if (!bActive || !pkg) return;
        const uint32_t ph = *reinterpret_cast<const uint32_t*>(pkg + 0x10);
        if (std::find(std::begin(kHudPackages), std::end(kHudPackages), ph) == std::end(kHudPackages)) return;
        inHud = true;
        // FEObjData pointers are stable while the package is loaded. A package loaded again (next race) may land at the
        // same address with new objects, so the object list is compared too.
        if (pkg == curPkg && !anchors.empty())
        {
            size_t i = 0;
            const uint8_t* obj = *reinterpret_cast<uint8_t* const*>(pkg + 0x4C);
            for (; obj && i < listData.size(); obj = *reinterpret_cast<uint8_t* const*>(obj + 4), ++i)
                if (*reinterpret_cast<uint8_t* const*>(obj + 0x2C) != listData[i]) break;
            if (!obj && i == listData.size()) return;
        }
        curPkg = pkg;
        anchors.clear();
        listData.clear();
        for (const uint8_t* obj = *reinterpret_cast<uint8_t* const*>(pkg + 0x4C); obj; obj = *reinterpret_cast<uint8_t* const*>(obj + 4))
            listData.push_back(*reinterpret_cast<uint8_t* const*>(obj + 0x2C));
        for (const uint8_t* obj = *reinterpret_cast<uint8_t* const*>(pkg + 0x4C); obj; obj = *reinterpret_cast<uint8_t* const*>(obj + 4))
        {
            const uint8_t* data = *reinterpret_cast<uint8_t* const*>(obj + 0x2C);
            if (!data) continue;
            const uint32_t name = *reinterpret_cast<const uint32_t*>(obj + 0x10);
            const uint64_t key = (uint64_t(ph) << 32) | name;
            auto it = known.find(key);
            if (it == known.end())
                it = known.emplace(key, Classify(name, *reinterpret_cast<const float*>(data + 0x1C), *reinterpret_cast<const float*>(data + 0x20))).first;
            anchors.push_back({ data, static_cast<int8_t>(it->second >> 8), static_cast<int8_t>(it->second & 0xFF), name });
        }
        for (Anchor& a : anchors)
            if (auto f = follows.find(a.name); f != follows.end())
                for (const Anchor& b : anchors)
                    if (b.name == f->second) { a.ax = b.ax; a.ay = b.ay; break; }
        std::sort(anchors.begin(), anchors.end(), [](const Anchor& a, const Anchor& b) { return a.data < b.data; });
    }

    // MakeRenderMatrix 0x51B2EB: ebx = the object's finished local matrix, esi = FEObjData, [ebp+0x14] = context (0 = root).
    void Transform(float* m, const uint8_t* data)
    {
        auto it = std::lower_bound(anchors.begin(), anchors.end(), data, [](const Anchor& a, const uint8_t* d) { return a.data < d; });
        if (it == anchors.end() || it->data != data) return;
        // A backing over the whole canvas stays as the game draws it, so the darkening at the race end
        // covers the full screen at any HUD size.
        if (*reinterpret_cast<const float*>(data + 0x38) >= 640.0f && *reinterpret_cast<const float*>(data + 0x3C) >= 480.0f) return;
        const float s = nScale / 100.0f, safe = nSafe / 100.0f;
        const float ax = it->ax, ay = it->ay;
        const float edge43 = ax * 320.0f, edgeX = ax * hw, edgeY = ay * 240.0f;
        m[0] *= s; m[1] *= s; m[4] *= s; m[5] *= s; m[8] *= s; m[9] *= s;
        m[12] = edgeX + s * (m[12] - edge43) - ax * safe * hw;
        m[13] = edgeY + s * (m[13] - edgeY) - ay * safe * 240.0f;
    }

    void Dirty() { if (cFEng::MakeLoadedPackagesDirty && cFEng::pInstance && *cFEng::pInstance) cFEng::MakeLoadedPackagesDirty(*cFEng::pInstance, 0); }
}

int  HudLayoutScale() { return HUDL::nScale; }
int  HudLayoutSafeZone() { return HUDL::nSafe; }
bool HudLayoutActive() { return HUDL::bActive; }
void HudLayoutSet(int scalePercent, int safeZonePercent)
{
    HUDL::nScale = std::clamp(scalePercent, 50, 125);
    HUDL::nSafe = std::clamp(safeZonePercent, 0, 10);
    HUDL::Dirty();
}

class Frontend
{
public:
    Frontend()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            bool bFixHUD = iniReader.ReadInteger("HUD", "FixHUD", 1) != 0;
            HUDL::nScale = std::clamp(iniReader.ReadInteger("HUD", "HUDScale", 95) / 5 * 5, 50, 125);
            HUDL::nSafe = std::clamp(iniReader.ReadInteger("HUD", "HUDSafeZone", 0), 0, 10);
            static bool bDisableCutsceneBorders = iniReader.ReadInteger("HUD", "DisableCutsceneBorders", 1) != 0;

            int nFMVWidescreenMode = iniReader.ReadInteger("MOVIES", "FMVWidescreenMode", 1);
            FEScale::fFEScale = iniReader.ReadFloat("HUD", "FEScale", 1.0f);
            FEScale::fCalcFEScale = FEScale::fFEScale;
            FEScale::fFMVScale = iniReader.ReadFloat("MOVIES", "FMVScale", 1.0f);
            FEScale::fCalcFMVScale = FEScale::fFMVScale;
            FEScale::bAutoFitFE = iniReader.ReadInteger("HUD", "AutoFitFE", 0) != 0;
            FEScale::bAutoFitFMV = iniReader.ReadInteger("MOVIES", "AutoFitFMV", 1) != 0;
            FEScale::bFMVFillWidth = iniReader.ReadInteger("MOVIES", "FMVFillWidth", 0) != 0;
            {
                // "1920x1080" is a ratio too. Rewritten to "1920:1080", otherwise the parser reads 1920 as a raw offset.
                auto constraint = iniReader.ReadString("HUD", "HudAspectRatioConstraint", "");
                if (auto x = constraint.find_first_of("xX"); x != std::string::npos && x > 0 && x + 1 < constraint.size() &&
                    std::isdigit(static_cast<unsigned char>(constraint[x - 1])) && std::isdigit(static_cast<unsigned char>(constraint[x + 1])))
                    constraint[x] = ':';
                fHudAspectRatioConstraint = ParseWidescreenHudOffset(constraint);
                bHudConstraintIsRatio = constraint.find_first_of(":/") != std::string::npos;
            }

            auto pRenderTarget = hook::pattern("E8 ? ? ? ? 83 C4 ? E8 ? ? ? ? 84 C0 75 ? BE");   // used by FEScale below

            //HUD
            // Every site first. The right mirror edge (pattern - 12) lies before the pattern: its instruction is compared.
            auto pHudScaleX = hook::pattern("D9 05 ? ? ? ? 89 7C 24 28 C7 44 24 2C 00 00 00 3F D8 C9 C7 44 24 30 00 00 00 3F");
            hook::pattern pHudPos[] = {
                hook::pattern("C7 84 24 A0 00 00 00 00 00 A0 43 C7 84 24 A4 00 00 00 00 00 70 43 C7 84 24 A8 00 00 00 00 00 00 00 0F B7 48 20"),
                hook::pattern("C7 44 24 74 00 00 A0 43 C7 44 24 78 00 00 70 43 C7 44 24 7C 00 00 00 00 E8 ? ? ? ? 8D 4C 24 70"),
                hook::pattern("C7 84 24 84 00 00 00 00 00 A0 43 C7 84 24 88 00 00 00 00 00 70 43 C7 84 24 8C 00 00 00 00 00 00 00 E8 ? ? ? ? 8D 8C 24 80 00 00 00"),
                hook::pattern("C7 84 24 94 00 00 00 00 00 A0 43 C7 84 24 98 00 00 00 00 00 70 43 C7 84 24 9C 00 00 00 00 00 00 00 E8 ? ? ? ? 8D 8C 24 90 00 00 00"),
                hook::pattern("C7 44 24 74 00 00 A0 43 C7 44 24 78 00 00 70 43 C7 44 24 7C 00 00 00 00 E8 ? ? ? ? 8D 54 24 70 52"),
                hook::pattern("C7 05 ? ? ? ? 00 00 A0 43 C7 05 ? ? ? ? 00 00 00 00 C7 05 ? ? ? ? 00 00 00 00 C6 05 ? ? ? ? 82"),
                hook::pattern("C7 84 24 A0 01 00 00 00 00 A0 43 C7 84 24 A4 01 00 00 00 00 70 43 C7 84 24 A8 01 00 00 00 00 00 00 E8 ? ? ? ? 8D 8C 24 30 01 00 00 51 8B F0"),
            };
            constexpr int kHudPosAt[] = { 7, 4, 7, 7, 4, 6, 7 };
            auto pHudPos8 = hook::pattern("D8 25 ? ? ? ? 8B 4C 24 28 6A 00 8D 54 24 48 D9 5C 24 48 89 4C 24 50 D9 44 24 28 8B 0B");
            auto pHudPosX2 = hook::pattern("D8 0D ? ? ? ? D9 5C 24 ? D9 44 24 ? D8 74 24");
            auto pMirror = hook::pattern("C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? 33 D2");
            auto pBorders1 = hook::pattern("C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? E8 ? ? ? ? 83 C4 ? 5F");
            auto pBorders2 = hook::pattern("C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? E8 ? ? ? ? BA");
            auto pRadarMask = hook::pattern("C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? C7 44 24 ? ? ? ? ? 7D");
            auto pDyno = hook::pattern("6A ? 68 ? ? ? ? 68 ? ? ? ? 8B C8 E8 ? ? ? ? EB ? 33 C0 8B CF");
            auto pControlsShot = hook::pattern("DA 0D ? ? ? ? 55 56 8B F0 A1 ? ? ? ? 99"); //5C30AC
            PatternCheck hud("Frontend HUD fix");
            if (bFixHUD)
            {
                hud.Need(pHudScaleX, "HUD scale");
                for (auto& p : pHudPos) hud.Need(p, "HUD position");
                hud.Need(pHudPos8, "HUD position"); hud.Need(pHudPosX2, "HUD position x2");
                if (hud.Need(pMirror, "rear-view mirror"))
                    hud.Bytes(pMirror.get_first(-16), { 0xC7, 0x44, 0x24, 0x30, 0x00, 0x00, 0xDC, 0x43 }, "rear-view mirror right edge");   // mov [esp+30h], 440.0
                hud.Need(pBorders1, "cutscene borders"); hud.Need(pBorders2, "cutscene borders"); hud.Need(pRadarMask, "radar mask");
                hud.Need(pDyno, "dyno result"); hud.Need(pControlsShot, "controls screenshot");
            }
            if (bFixHUD && hud.Report())
            {
                static ProtectedGameRef<float> fHudScaleX;
                fHudScaleX.SetAddress(*pHudScaleX.count(1).get(0).get<float*>(2));

                static std::vector<ProtectedGameRef<float>> fHudPosXArray;

                auto setHudPosRef = [&](hook::pattern pat, int offset)
                {
                    ProtectedGameRef<float> ref;
                    ref.SetAddress(pat.count(1).get(0).get<float>(offset));
                    fHudPosXArray.push_back(std::move(ref));
                };

                for (size_t i = 0; i < std::size(pHudPos); ++i)
                    setHudPosRef(pHudPos[i], kHudPosAt[i]);

                ProtectedGameRef<float> temp_ref;
                temp_ref.SetAddress(*pHudPos8.count(1).get(0).get<float*>(2));
                fHudPosXArray.push_back(std::move(temp_ref));

                static ProtectedGameRef<float> fHudPosX_x2;
                fHudPosX_x2.SetAddress(*pHudPosX2.count(1).get(0).get<float*>(2));

                auto pattern = pMirror;

                static ProtectedGameRef<float> fRearviewMirrorLeftX1;
                fRearviewMirrorLeftX1.SetAddress(pattern.get_first<float>(4));

                static ProtectedGameRef<float> fRearviewMirrorLeftX2;
                fRearviewMirrorLeftX2.SetAddress(pattern.get_first<float>(4 + 16));

                static ProtectedGameRef<float> fRearviewMirrorRightX1;
                fRearviewMirrorRightX1.SetAddress(pattern.get_first<float>(4 - 16));

                static ProtectedGameRef<float> fRearviewMirrorRightX2;
                fRearviewMirrorRightX2.SetAddress(pattern.get_first<float>(4 + 32));

                pattern = pBorders1;

                static ProtectedGameRef<float> fCutsceneBordersWidth1;
                fCutsceneBordersWidth1.SetAddress(pattern.get_first<float>(4));

                static ProtectedGameRef<float> fCutsceneBordersWidth2;
                fCutsceneBordersWidth2.SetAddress(pattern.get_first<float>(4 + 16));

                pattern = pBorders2;

                static ProtectedGameRef<float> fCutsceneBordersWidth3;
                fCutsceneBordersWidth3.SetAddress(pattern.get_first<float>(4));

                static ProtectedGameRef<float> fCutsceneBordersWidth4;
                fCutsceneBordersWidth4.SetAddress(pattern.get_first<float>(4 + 24));

                pattern = pRadarMask;

                static ProtectedGameRef<float> fRadarMaskWidth1;
                fRadarMaskWidth1.SetAddress(pattern.get_first<float>(4));

                static ProtectedGameRef<float> fRadarMaskWidth2;
                fRadarMaskWidth2.SetAddress(pattern.get_first<float>(4 + 16));

                static ProtectedGameRef<float> fRadarMaskHeight1;
                fRadarMaskHeight1.SetAddress(pattern.get_first<float>(4 + 24));

                static ProtectedGameRef<float> fRadarMaskHeight2;
                fRadarMaskHeight2.SetAddress(pattern.get_first<float>(4 + 40));

                //graph of the dyno result issue #366 / #462
                pattern = pDyno;

                static ProtectedGameRef<std::array<float, 2>> fDynoResultOffset;
                fDynoResultOffset.SetAddress(*pattern.get_first<std::array<float, 2>*>(8));

                //controls screenshot aspect ratio issue #462
                static auto Width43 = 0;
                pattern = pControlsShot;
                injector::WriteMemory(pattern.get_first(2), &Width43, true);

                onResChange() += [](int Width, int Height)
                {
                    fHudScaleX = (1.0f / static_cast<float>(Width) * (static_cast<float>(Height) / 480.0f)) * 2.0f;

                    float fHudPosX = 640.0f / (640.0f * fHudScaleX);

                    for (auto& pos : fHudPosXArray)
                    {
                        pos = fHudPosX;
                    }

                    fHudPosX_x2 = fHudPosX * 2.0f;


                    fRearviewMirrorLeftX1 = (fHudPosX - 320.0f) + 200.0f;
                    fRearviewMirrorLeftX2 = (fHudPosX - 320.0f) + 200.0f;
                    fRearviewMirrorRightX1 = (fHudPosX - 320.0f) + 440.0f;
                    fRearviewMirrorRightX2 = (fHudPosX - 320.0f) + 440.0f;

                    fCutsceneBordersWidth1 = bDisableCutsceneBorders ? 0.0f : static_cast<float>(Width);
                    fCutsceneBordersWidth2 = bDisableCutsceneBorders ? 0.0f : static_cast<float>(Width);
                    fCutsceneBordersWidth3 = bDisableCutsceneBorders ? 0.0f : static_cast<float>(Width);
                    fCutsceneBordersWidth4 = bDisableCutsceneBorders ? 0.0f : static_cast<float>(Width);

                    fRadarMaskWidth1 = static_cast<float>(Width) * 2.0f;
                    fRadarMaskWidth2 = static_cast<float>(Width) * 2.0f;
                    fRadarMaskHeight1 = static_cast<float>(Height) * 2.0f;
                    fRadarMaskHeight2 = static_cast<float>(Height) * 2.0f;


                    Width43 = static_cast<uint32_t>(static_cast<float>(Height) * (4.0f / 3.0f));

                    // HUD area:
                    //  - Auto: the whole width. On three screens side by side (from 4.5:1, e.g. 3 x 16:9 = 48:9) the middle one.
                    //  - A ratio: that area, centred, clamped to 4:3 .. the screen.
                    //  - A plain number above 32:9 or below 0: a raw offset.
                    const float screen = static_cast<float>(Width) / static_cast<float>(Height);
                    fWidescreenHudOffset = -CalculateWidescreenOffset(static_cast<float>(Width), static_cast<float>(Height), 640.0f, 480.0f);
                    std::optional<float> ratio;
                    if (!fHudAspectRatioConstraint.has_value()) { if (screen >= 4.5f) ratio = screen / 3.0f; }
                    else if (bHudConstraintIsRatio || (*fHudAspectRatioConstraint >= 0.0f && *fHudAspectRatioConstraint <= 32.0f / 9.0f)) ratio = *fHudAspectRatioConstraint;
                    else fWidescreenHudOffset = *fHudAspectRatioConstraint;
                    if (ratio)
                    {
                        const float value = ClampHudAspectRatio(*ratio, screen, 4.0f / 3.0f, screen);
                        fWidescreenHudOffset = -CalculateWidescreenOffset(static_cast<float>(Height) * value, static_cast<float>(Height), 640.0f, 480.0f);
                    }
                    HUDL::hw = 320.0f + fWidescreenHudOffset;
                    fDynoResultOffset = { 79.0f + fWidescreenHudOffset, 60.0f };   // the dyno result at the HUD's left edge
                };

                // HUD layout at render time (instead of the .dat position table hooks at 0x51B190, 0x51D64E, 0x4C66B3, 0x5050FB).
                HUDL::InitNames();
                HUDL::InitOverrides();
                HUDL::InitFollows();
                auto pBegin = hook::pattern("6A 01 57 FF 52 20 89 5D 00 8B 5F 4C 85 DB");                                   // 0x536735 (BeginPackageRendering call)
                auto pEnd = hook::pattern("8B 11 57 FF 52 24 57 E8");                                                        // 0x536798 (EndPackageRendering call)
                auto pMatrix = hook::pattern("8B 4D 14 33 C0 85 C9 74 ? 8B 44 24 1C 69 C9 D0 00 00 00");                    // 0x51B2EB (MakeRenderMatrix)
                if (pBegin.size() == 1 && pEnd.size() == 1 && pMatrix.size() == 1)
                {
                    static auto BeginHook = safetyhook::create_mid(pBegin.get_first<uint8_t>(9), [](SafetyHookContext& regs)    // 0x53673E, edi = FEPackage
                    {
                        HUDL::BeginPackage(reinterpret_cast<const uint8_t*>(regs.edi));
                    });
                    static auto EndHook = safetyhook::create_mid(pEnd.get_first<uint8_t>(6), [](SafetyHookContext&)           // 0x53679E, after EndPackageRendering
                    {
                        HUDL::inHud = false;
                    });
                    static auto MatrixHook = safetyhook::create_mid(pMatrix.get_first(), [](SafetyHookContext& regs)            // 0x51B2EB
                    {
                        if (HUDL::inHud && *reinterpret_cast<int*>(regs.ebp + 0x14) == 0)
                            HUDL::Transform(reinterpret_cast<float*>(regs.ebx), reinterpret_cast<const uint8_t*>(regs.esi));
                    });
                    HUDL::bActive = true;
                }
            }

            auto pFMV = hook::pattern("68 00 00 00 3F 68 00 00 00 3F 68 00 00 00 BF 68 00 00 00 BF 8B CB E8 ? ? ? ? 8B 44 24 18 8B CB");
            PatternCheck fmv("Frontend FMV widescreen");
            if (nFMVWidescreenMode) fmv.Need(pFMV, "movie quad");
            if (nFMVWidescreenMode && fmv.Report())
            {
                uint32_t* dword_536A1F = pFMV.count(1).get(0).get<uint32_t>(1);
                uint32_t  dword_536A24 = (uint32_t)dword_536A1F + 5;
                uint32_t  dword_536A29 = (uint32_t)dword_536A1F + 10;
                uint32_t  dword_536A2E = (uint32_t)dword_536A1F + 15;
                injector::WriteMemory<float>(dword_536A1F, (0.5f / ((4.0f / 3.0f) / (16.0f / 9.0f))), true); // Height (Bottom)
                injector::WriteMemory<float>(dword_536A24, (0.5f / ((4.0f / 3.0f) / (16.0f / 9.0f))), true); // Width (Right)
                injector::WriteMemory<float>(dword_536A29, -(0.5f / ((4.0f / 3.0f) / (16.0f / 9.0f))), true); // Height (Top)
                injector::WriteMemory<float>(dword_536A2E, -(0.5f / ((4.0f / 3.0f) / (16.0f / 9.0f))), true); // Width (Left)
            }

            if ((FEScale::fFEScale != 1.0f) || (FEScale::fFMVScale != 1.0f) || (FEScale::bAutoFitFE) || (FEScale::bAutoFitFMV))
            {
                auto pSetMovie = hook::pattern("C7 05 ? ? ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? E8 ? ? ? ? 68 ? ? ? ? E8");
                auto pUnset1 = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? 85 C0 C7 05 ? ? ? ? ? ? ? ? 8B E8");
                auto pUnset2 = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? 85 C0 C7 05 ? ? ? ? ? ? ? ? 8B D8");
                auto pTransform = hook::pattern("E8 ? ? ? ? A1 ? ? ? ? ? ? 83 C4 ? 6A ? 6A ? 50 FF 91");
                auto pMovieStart = hook::pattern("A1 ? ? ? ? 8A 48 ? 84 C9 DE F9");
                PatternCheck fe("Frontend FE / FMV scale");
                fe.Need(pRenderTarget, "eSetCurrentRenderTarget"); fe.Need(pSetMovie, "movie start"); fe.Need(pUnset1, "movie end");
                fe.Need(pUnset2, "movie end"); fe.Need(pTransform, "FE transform"); fe.Need(pMovieStart, "movie start crash fix");
                if (!fe.Report()) return;
                eSetCurrentRenderTarget = (decltype(eSetCurrentRenderTarget))injector::GetBranchDestination(pRenderTarget.get_first()).as_int();
                FEScale::bEnabled = true;

                auto pattern = pSetMovie;
                static auto SetMovieFlag = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
                {
                    FEScale::SetMovieFlag();
                });

                pattern = pUnset1;
                static auto UnsetMovieFlag1 = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
                {
                    FEScale::UnsetMovieFlag();
                });

                pattern = pUnset2;
                static auto UnsetMovieFlag2 = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
                {
                    FEScale::UnsetMovieFlag();
                });

                pattern = pTransform;
                FEScale::hbSetTransformHook.fun = injector::MakeCALL(pattern.get_first(), FEScale::SetTransformHook).get();

                pattern = pMovieStart;
                static auto loc_5369CC = pattern.get_first(14);
                static auto MovieStartHookCrashFix = safetyhook::create_mid(pattern.get_first(5), [](SafetyHookContext& regs)
                {
                    if (!regs.eax)
                        *(void**)(regs.esp - 4) = loc_5369CC;
                });

                WFP::onGameProcessEvent() += []()
                {
                    if (FEScale::bEnabled)
                        FEScale::Update();
                };
            }
        };
    }
} Frontend;