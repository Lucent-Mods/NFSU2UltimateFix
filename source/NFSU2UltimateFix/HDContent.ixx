module;

#include <stdafx.h>
#include <map>
#include <algorithm>

export module HDContent;

import ComVars;
import Diagnostics;

// HD textures for the front end and HUD
// Texture packs that replace a texture with a larger one keep its name. The game draws most of them through
// normalised UVs, so they just look sharper. A few places count in the texture's own pixels instead:
//  1. Font glyphs (glyph quad 0x51BFC0): the glyph rectangles are in pixels of the original font texture
//     and are divided by the texture's width / height (TextureInfo +0x44 / +0x46). ButtonIcons.ixx's glyph hook
//     hands HDFontSize the font and draws with the glyphs' own unit while the glyph is built.
//     Fonts with glyph data made for their own texture (CustomFonts\, CustomFont.ixx) count in that texture's pixels.
//  2. The mouse cursor sprite (sized at 0x50B6A4, drawn by the call at 0x50B77E) is drawn as large as its texture.
//  3. HUD bars (HudElement::SetHorizontalBarValue 0x4C67F0 / SetVerticalBarValue 0x4C66F0) take their length
//     from the texture's width / height.
// The original sizes below were read from the game's own files (GLOBALA.BUN, GLOBALB.BUN, InGame*.BUN and
// LANGUAGES\LanguageTextures.bin). A texture of that size is left alone, so the game without HD textures is unchanged.
//  4. Optional ([GRAPHICS] GlobalNeon / GlobalShadowIG / GlobalShadowFE): all cars use one neon / shadow texture
//     (HD_NEON, HD_SHADOWIG in races, HD_SHADOWFE in the menus, as HD texture packs name them) instead of their own.
//  5. The poly draw (0x5C5020) insets every quad by half a texel (0x5C5288): HD font glyphs use half a texel of their unit.
//  6. Optional ([HUD] WidescreenSplash): full-screen 640 x 480 front-end images are widened to 16:9, for HD splash packs.
// HD films: Movies.ixx (MP4 at their own size, VP6 by the texture's real height).

export constexpr uint32_t TexHash(const char* s) { uint32_t h = 0xFFFFFFFF; while (*s) h = h * 33 + uint8_t(*s++); return h; }   // bStringHash

namespace HD
{
    struct Size { uint32_t hash; int16_t w, h; };
    constexpr Size kOriginal[] = {
        { TexHash("CONDUITMDITC_TT21I"), 256, 256 },           { TexHash("CONDUITMDITC_TT21I_THAILAND"), 256, 256 },
        { TexHash("CONDUITMDITC_TT21I_JAPANESE"), 1024, 512 }, { TexHash("CONDUITMDITC_TT21I_KOREAN"), 1024, 512 },
        { TexHash("CONDUITMDITC_TT21I_CHINESE"), 1024, 1024 },
        { TexHash("CONDUITMDITC_TT14I"), 256, 128 },           { TexHash("CONDUITMDITC_TT14I_THAILAND"), 256, 128 },
        { TexHash("CONDUITMDITC_TT14I_JAPANESE"), 1024, 512 }, { TexHash("CONDUITMDITC_TT14I_KOREAN"), 1024, 512 },
        { TexHash("CONDUITMDITC_TT14I_CHINESE"), 1024, 512 },
        { TexHash("FONT_ARIAL"), 256, 256 }, { TexHash("FONT_CONDUITMDITCTT38BI"), 512, 256 }, { TexHash("FONT_IMPACT36"), 512, 512 },
        { TexHash("LCD_LET48"), 128, 64 },
        { TexHash("PC_CURSOR"), 32, 32 },
        { TexHash("GETAWAY_DISTANCE_BAR"), 256, 16 }, { TexHash("DRAG_HEAT_FILL"), 128, 256 }, { TexHash("DRAG_NOS_FILL"), 128, 256 },
    };
    bool bActive = false;

    // the original size of a texture that is now larger, else nothing
    const Size* Original(const uint8_t* ti)
    {
        if (!bActive || !ti) return nullptr;
        const uint32_t h = *reinterpret_cast<const uint32_t*>(ti + 0x24);
        for (const Size& s : kOriginal)
            if (s.hash == h)
                return (*reinterpret_cast<const int16_t*>(ti + 0x44) != s.w || *reinterpret_cast<const int16_t*>(ti + 0x46) != s.h) ? &s : nullptr;
        return nullptr;
    }

    // a TextureInfo stand-in for the bars, which read only the size from it
    uint8_t barInfo[0x7C];
    void Bar(SafetyHookContext& regs)
    {
        const uint8_t* ti = reinterpret_cast<const uint8_t*>(regs.eax);
        if (const Size* s = Original(ti))
        {
            memcpy(barInfo, ti, sizeof(barInfo));
            *reinterpret_cast<int16_t*>(barInfo + 0x44) = s->w;
            *reinterpret_cast<int16_t*>(barInfo + 0x46) = s->h;
            regs.eax = reinterpret_cast<uintptr_t>(barInfo);
        }
    }

    // the cursor: its texture's size is set to the original one while the sprite is built and set back after the draw
    uint8_t* cursorInfo = nullptr; uint32_t cursorSize = 0;
    uintptr_t fnCursorDraw = 0;   // 0x5C5020 (cdecl, 3 arguments), called at 0x50B77E
    int __cdecl CursorDraw(int a, int b, int c)
    {
        const int r = reinterpret_cast<int(__cdecl*)(int, int, int)>(fnCursorDraw)(a, b, c);
        if (cursorInfo) { *reinterpret_cast<uint32_t*>(cursorInfo + 0x44) = cursorSize; cursorInfo = nullptr; }
        return r;
    }

    char neon[] = "HD_NEON", shadowIG[] = "HD_SHADOWIG", shadowFE[] = "HD_SHADOWFE";
}

namespace HD
{
    // The unit the glyph rectangles count in: the original texture size, or the grid of the glyph data an HD pack
    // brings along (FONT_ARIAL on a 1024 grid), which need not be the size of its texture.
    // RealFontOld (font +0x0C): +0x0A glyph count, +0x0C flags (0x40000 = 16-byte records, else 12),
    // +0x14 offset of the glyph table; record +4 x, +6 y, +2 width, +3 height.
    struct Units { int16_t w, h; };
    struct FontUnits { uint32_t name; Units u; };
    std::map<const uint8_t*, FontUnits> fontUnits;   // HD font textures and the unit their glyphs are drawn with
    uint8_t* insetInfo = nullptr; uint32_t insetSize = 0;
    Units GlyphUnits(const uint8_t* font, uint32_t name, int16_t w, int16_t h, int16_t tw, int16_t th)
    {
        static std::map<std::pair<const uint8_t*, uint32_t>, Units> extent;   // per font data and texture: the glyphs' right / bottom edge
        const uint8_t* rf = *reinterpret_cast<const uint8_t* const*>(font + 0x0C);
        if (!rf) return { w, h };
        auto [it, fresh] = extent.try_emplace({ rf, name }, Units{ 0, 0 });
        if (fresh)
        {
            const int n = *reinterpret_cast<const uint16_t*>(rf + 0x0A);
            const int stride = (*reinterpret_cast<const uint32_t*>(rf + 0x0C) & 0x40000) ? 16 : 12;
            const uint8_t* g = rf + *reinterpret_cast<const uint32_t*>(rf + 0x14);
            int r = 0, b = 0;
            for (int i = 0; i < n; ++i, g += stride)
            {
                r = std::max(r, *reinterpret_cast<const uint16_t*>(g + 4) + g[2]);
                b = std::max(b, *reinterpret_cast<const uint16_t*>(g + 6) + g[3]);
            }
            it->second = { int16_t(std::min(r, 0x4000)), int16_t(std::min(b, 0x4000)) };
        }
        // Glyph data made for the texture itself fits inside it and fills more than half of it: the texture is the unit.
        // Such fonts need not keep the original's aspect (CONDUITMDITC_TT14I: 256 x 128 -> 1024 x 1024).
        if (it->second.w <= tw + 2 && it->second.h <= th + 2 && (it->second.w * 2 > tw || it->second.h * 2 > th)) return { tw, th };
        // Own glyph data is laid out on the original grid times a power of two, the same factor for width and height
        // (FONT_ARIAL: 256 x 256 -> 1024 x 1024, whatever the texture's own size). Up to two pixels past the edge do not count.
        int k = 1;
        while (k < 16 && (it->second.w > w * k + 2 || it->second.h > h * k + 2)) k *= 2;
        return { int16_t(w * k), int16_t(h * k) };
    }
}

// Called by ButtonIcons.ixx around the original glyph quad: true = the size was swapped (restore with HDFontSizeRestore).
export bool HDFontSize(const uint8_t* font, uint8_t* ti, uint32_t& saved)
{
    if (!HD::bActive || !ti) return false;
    const uint32_t name = *reinterpret_cast<const uint32_t*>(ti + 0x24);
    const HD::Size* s = nullptr;
    for (const HD::Size& k : HD::kOriginal) if (k.hash == name) { s = &k; break; }
    if (!s) return false;                                                    // a font the game does not ship: its glyphs fit its texture
    const int16_t tw = *reinterpret_cast<const int16_t*>(ti + 0x44), th = *reinterpret_cast<const int16_t*>(ti + 0x46);
    if (tw == s->w && th == s->h) return false;                              // the game's own texture: as the game draws it (some glyphs reach a pixel past the edge)
    const HD::Units u = HD::GlyphUnits(font, name, s->w, s->h, tw, th);
    if (u.w == tw && u.h == th) return false;
    HD::fontUnits[ti] = { name, u };                                         // for the half-texel inset when the glyphs are drawn
    saved = *reinterpret_cast<uint32_t*>(ti + 0x44);
    *reinterpret_cast<int16_t*>(ti + 0x44) = u.w;
    *reinterpret_cast<int16_t*>(ti + 0x46) = u.h;
    return true;
}
export void HDFontSizeRestore(uint8_t* ti, uint32_t saved) { *reinterpret_cast<uint32_t*>(ti + 0x44) = saved; }

class HDContent
{
public:
    HDContent()
    {
        WFP::onInitEvent() += []()
        {
            using namespace HD;
            CIniReader iniReader(WSF_INI);
            if (GetModuleHandleA("NFSU2HDContentSupport.asi"))
            {
                DiagNote("HDContent: OFF - NFSU2HDContentSupport.asi is loaded and patches the same places (remove it, this replaces it)");
                return;
            }
            bActive = true;

            auto cursor = hook::pattern("0F BF 56 44 03 D0 89 54 24 20 DB 44 24 20 D9 5C 24 78");   // 0x50B6A4
            auto bars = hook::pattern("E8 ? ? ? ? 0F BF 48 44 89 4C 24 30");                  // 0x4C67F4 (horizontal)
            auto barsV = hook::pattern("E8 ? ? ? ? 0F BF 48 46 89 4C 24 30");                 // 0x4C6704 (vertical)
            if (cursor.size() == 1 && *cursor.get_first<uint8_t>(0xDA) == 0xE8 && *cursor.get_first<uint32_t>(0xDF) == 0x5F0CC483)   // 0x50B77E call, then add esp, 0Ch; pop edi
            {
                fnCursorDraw = injector::GetBranchDestination(cursor.get_first(0xDA)).as_int();
                injector::MakeCALL(cursor.get_first(0xDA), CursorDraw, true);                    // sets the size back after the draw
                static auto CursorBegin = safetyhook::create_mid(cursor.get_first(), [](SafetyHookContext& regs)
                {
                    uint8_t* ti = reinterpret_cast<uint8_t*>(regs.esi);
                    if (const Size* s = Original(ti))
                    {
                        cursorInfo = ti; cursorSize = *reinterpret_cast<uint32_t*>(ti + 0x44);
                        *reinterpret_cast<int16_t*>(ti + 0x44) = s->w;
                        *reinterpret_cast<int16_t*>(ti + 0x46) = s->h;
                    }
                });
            }
            // the poly draw (0x5C5020) insets every quad's UVs by half a texel of its texture (0x5C5288 .. 0x5C5308):
            // for HD font glyphs half a texel of their unit, as with the game's own font, else the glyphs reach into their neighbours
            auto insetBegin = hook::pattern("0F BF 51 44 89 54 24 1C 0F BF 41 46 DB 44 24 1C");    // 0x5C5288, ecx = TextureInfo
            if (insetBegin.size() == 1 && *insetBegin.get_first<uint16_t>(0x82) == 0xE851)        // 0x5C530A: push ecx; call (bind the texture)
            {
                static auto InsetBegin = safetyhook::create_mid(insetBegin.get_first(), [](SafetyHookContext& regs)
                {
                    uint8_t* ti = reinterpret_cast<uint8_t*>(regs.ecx);
                    auto it = fontUnits.find(ti);
                    if (it == fontUnits.end() || *reinterpret_cast<const uint32_t*>(ti + 0x24) != it->second.name) return;
                    insetInfo = ti; insetSize = *reinterpret_cast<uint32_t*>(ti + 0x44);
                    *reinterpret_cast<int16_t*>(ti + 0x44) = it->second.u.w;
                    *reinterpret_cast<int16_t*>(ti + 0x46) = it->second.u.h;
                });
                static auto InsetEnd = safetyhook::create_mid(insetBegin.get_first(0x82), [](SafetyHookContext&)
                {
                    if (insetInfo) { *reinterpret_cast<uint32_t*>(insetInfo + 0x44) = insetSize; insetInfo = nullptr; }
                });
            }
            if (bars.size() == 1 && barsV.size() == 1)
            {
                static auto BarH = safetyhook::create_mid(bars.get_first(5), Bar);
                static auto BarV = safetyhook::create_mid(barsV.get_first(5), Bar);
            }

            // 16:9 splash screens: a full-screen front-end image (640 x 480 at depth 0) is widened to 16:9.
            // MakeRenderMatrix 0x51B10A, esi = FEObjData (+0x38 width, +0x3C height, +0x40 / +0x44 0).
            const bool splash = iniReader.ReadInteger("HUD", "WidescreenSplash", 0) != 0;
            auto splashAt = hook::pattern("8B 46 38 B9 00 00 80 3F 3B C1 75 22 39 4E 3C");    // 0x51B107
            if (splash && splashAt.size() == 1)
            {
                static auto Splash = safetyhook::create_mid(splashAt.get_first(3), [](SafetyHookContext& regs)
                {
                    float* d = reinterpret_cast<float*>(regs.esi + 0x38);
                    if (d[0] == 640.0f && d[1] == 480.0f && d[2] == 0.0f && d[3] == 0.0f) d[0] = 480.0f * 16.0f / 9.0f;
                });
            }

            // one neon / shadow texture for all cars: the pushed name formats (bSPrintf, then bStringHash)
            struct Push { uintptr_t at; const char* original; char* replacement; bool on; };
            const bool globalNeon = iniReader.ReadInteger("GRAPHICS", "GlobalNeon", 0) != 0;
            const bool globalShadowIG = iniReader.ReadInteger("GRAPHICS", "GlobalShadowIG", 0) != 0;
            const bool globalShadowFE = iniReader.ReadInteger("GRAPHICS", "GlobalShadowFE", 0) != 0;
            const Push pushes[] = { { 0x6329B0, "%s_NEON", neon, globalNeon }, { 0x63883D, "%s_NEON", neon, globalNeon },
                                    { 0x6387EB, "%s_SHADOWIG", shadowIG, globalShadowIG }, { 0x63880C, "%s_SHADOWFE", shadowFE, globalShadowFE } };
            for (const Push& p : pushes)
            {
                const auto* at = reinterpret_cast<const uint8_t*>(p.at);
                if (p.on && at[0] == 0x68 && strcmp(*reinterpret_cast<const char* const*>(at + 1), p.original) == 0)
                    injector::WriteMemory<char*>(p.at + 1, p.replacement, true);
            }

            DiagNote("HDContent: HD fonts on (inset %s), cursor %s, HUD bars %s, 16:9 splash %s, global neon %s, global shadow in race %s, in the menus %s",
                     insetBegin.size() == 1 ? "on" : "NOT FOUND", cursor.size() == 1 ? "on" : "NOT FOUND", bars.size() == 1 && barsV.size() == 1 ? "on" : "NOT FOUND",
                     splash ? (splashAt.size() == 1 ? "on" : "NOT FOUND") : "off", globalNeon ? "on" : "off", globalShadowIG ? "on" : "off", globalShadowFE ? "on" : "off");
        };
    }
} HDContent;
