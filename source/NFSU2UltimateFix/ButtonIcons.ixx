module;

#include <stdafx.h>
#include <d3d9.h>
#include "ButtonIconsData.h"

export module ButtonIcons;

import ComVars;
import Diagnostics;
import HDContent;

// Button icons in the front-end text
//  - Texts name an icon as a token between backticks, for example "`XB_A` Continue" (names in ButtonIconsData.h).
//  - FEngFont::RenderString 0x51C110 and the width / height helpers swap each token for one character U+E000 + index.
//    The token texts stay plain ASCII, so they pass every 8-bit path (language tables, FEngPrintf).
//  - The glyph search 0x6F45B0 answers those characters with a made-up glyph sized from the font's "A":
//    the layout (width, centring, word wrap) then treats an icon like any other letter.
//  - The glyph quad 0x51BFC0 sends that glyph to the icon atlas: AddPoly 0x519FC0 with atlas UVs, and the
//    quad's own texture (ePoly +0x90, read by FERenderObject::Render 0x51A5D0) set to a copy of the font's
//    TextureInfo (0x7C bytes, same blend) whose platform info (+0x18) holds the atlas.
//  - The icons keep their own colours; only the text's alpha is taken (fades).
// Sites found by pattern (SPEED2.EXE v1.2 US). A missing site switches the icons off; the tokens then show as text.

namespace BI
{
    constexpr int kCount = int(std::size(kButtonIcons));
    constexpr wchar_t kFirst = 0xE000;
    constexpr uintptr_t kAddPoly = 0x519FC0;   // FERenderObject::AddPoly (thiscall, 12 arguments)

    // RealFontOld glyph record (16-byte layout, the 12-byte one ends after kerns)
    struct Glyph
    {
        uint16_t code;
        uint8_t w, h;
        uint16_t x, y;      // made-up glyphs: x = 0xFFFF, y = icon index
        uint8_t unused;
        int8_t xoff, yoff;
        uint8_t kerns;
        uint16_t kernIndex;
        int16_t advance;
    };
    static_assert(sizeof(Glyph) == 16);

    SafetyHookInline shRender, shLineWidth, shTextWidth, shTextHeight, shWrappedLines, shSearch, shQuad;

    // ---------------------------------------------------------------- tokens
    int Find(const wchar_t* s, size_t n)
    {
        for (int i = 0; i < kCount; ++i)
        {
            const char* name = kButtonIcons[i].name;
            size_t k = 0;
            while (k < n && name[k] && name[k] == s[k]) ++k;
            if (k == n && !name[k]) return i;
        }
        return -1;
    }

    // Returns s itself when it has no token, else the text with every known token as one character in out.
    // GetTextHeight cuts every character to its low byte, so it gets a plain 'A' per icon instead.
    const wchar_t* Translate(const wchar_t* s, wchar_t (&out)[1024], bool letter = false)
    {
        if (!s || !wcschr(s, L'`')) return s;
        size_t o = 0;
        while (*s && o + 1 < std::size(out))
        {
            if (*s == L'`')
            {
                const wchar_t* e = s + 1;
                while (*e && *e != L'`' && e - s < 16) ++e;
                const int i = *e == L'`' ? Find(s + 1, e - s - 1) : -1;
                if (i >= 0) { out[o++] = letter ? L'A' : kFirst + wchar_t(i); s = e + 1; continue; }
            }
            out[o++] = *s++;
        }
        out[o] = 0;
        return out;
    }

    void __fastcall RenderString(void* font, void*, void* color, const wchar_t* text, void* str, void* mtx, void* ro, void* info)
    {
        static wchar_t buf[1024];
        shRender.unsafe_thiscall(font, color, Translate(text, buf), str, mtx, ro, info);
    }
    float __fastcall LineWidth(void* font, void*, const wchar_t* text, uint32_t flags, uint32_t maxWidth, bool* wrapped)
    {
        static wchar_t buf[1024];
        return shLineWidth.unsafe_thiscall<float>(font, Translate(text, buf), flags, maxWidth, wrapped);
    }
    float __fastcall TextWidth(void* font, void*, const wchar_t* text, uint32_t flags)
    {
        static wchar_t buf[1024];
        return shTextWidth.unsafe_thiscall<float>(font, Translate(text, buf), flags);
    }
    float __fastcall TextHeight(void* font, void*, const wchar_t* text, uint32_t flags)
    {
        static wchar_t buf[1024];
        return shTextHeight.unsafe_thiscall<float>(font, Translate(text, buf, true), flags);
    }
    int __fastcall WrappedLines(void* font, void*, const wchar_t* text, uint32_t flags, uint32_t maxWidth)
    {
        static wchar_t buf[1024];
        return shWrappedLines.unsafe_thiscall<int>(font, Translate(text, buf), flags, maxWidth);
    }

    // ---------------------------------------------------------------- glyphs
    // The icon is 1.45 cap heights tall for a round button (32 units).
    // It is centred between the top of the capitals and the bottom of the descenders ('p'), the room the buttons
    // are drawn around; centred on the capitals alone it sits too high in them.
    const Glyph* MakeGlyph(const uint8_t* table, uint32_t count, uint32_t stride, int i)
    {
        static std::map<std::pair<const uint8_t*, int>, Glyph> glyphs;   // map nodes do not move
        auto [it, fresh] = glyphs.try_emplace({ table, i });
        Glyph& g = it->second;
        if (fresh)
        {
            const auto* a = static_cast<const Glyph*>(shSearch.unsafe_ccall<const void*>(uint32_t('A'), table, count, stride));
            const auto* p = static_cast<const Glyph*>(shSearch.unsafe_ccall<const void*>(uint32_t('p'), table, count, stride));
            const float capH = a ? a->h : 12.0f, top = a ? a->yoff : 0.0f;
            const float bottom = p ? std::max(top + capH, float(p->yoff + p->h)) : top + capH;
            const float k = capH * 1.45f / 32.0f;
            const ButtonIconDef& d = kButtonIcons[i];
            g = {};
            g.code = uint16_t(kFirst + i);
            g.w = uint8_t(std::clamp(lroundf(d.wu * k), 1L, 255L));
            g.h = uint8_t(std::clamp(lroundf(d.hu * k), 1L, 255L));
            g.x = 0xFFFF;
            g.y = uint16_t(i);
            g.yoff = int8_t(std::clamp(lroundf((top + bottom - g.h) * 0.5f), -128L, 127L));
            g.advance = int16_t(g.w + std::max(1L, lroundf(capH * 0.2f)));
        }
        return &g;
    }

    const void* __cdecl Search(uint32_t code, const uint8_t* table, uint32_t count, uint32_t stride)
    {
        const void* g = shSearch.unsafe_ccall<const void*>(code, table, count, stride);
        const uint32_t c = code & 0xFFFF;
        if (g || c < kFirst || c >= uint32_t(kFirst + kCount)) return g;
        return MakeGlyph(table, count, stride, int(c - kFirst));
    }

    // ---------------------------------------------------------------- atlas
    IDirect3DDevice9* dev = nullptr;
    IDirect3DTexture9* atlas = nullptr;
    bool bFailed = false;

    // Full mip chain, A8R8G8B8. Colour comes from the icon, alpha from the mask; smaller levels average the colour by alpha.
    IDirect3DTexture9* BuildAtlas()
    {
        const int W = kIconAtlasW, H = kIconAtlasH;
        std::vector<uint8_t> mask(size_t(W) * H);
        for (size_t i = 0, o = 0; i < std::size(kIconAtlasRle) && o < mask.size(); ++i)
        {
            if (kIconAtlasRle[i]) mask[o++] = kIconAtlasRle[i];
            else o += kIconAtlasRle[++i];
        }
        // every pixel around an icon takes its colour, so filtering never pulls in black
        std::vector<uint32_t> rgb(size_t(W) * H, 0);
        for (const auto& d : kButtonIcons)
            for (int y = std::max(0, d.y - 3); y < std::min(H, d.y + d.h + 3); ++y)
                for (int x = std::max(0, d.x - 3); x < std::min(W, d.x + d.w + 3); ++x)
                    rgb[size_t(y) * W + x] = d.colour;

        IDirect3DTexture9* t = nullptr;
        if (FAILED(dev->CreateTexture(W, H, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) return nullptr;
        std::vector<float> a(mask.size()), r(mask.size()), g(mask.size()), b(mask.size());   // colour premultiplied by alpha
        for (size_t i = 0; i < mask.size(); ++i)
        {
            a[i] = mask[i] / 255.0f;
            r[i] = ((rgb[i] >> 16) & 0xFF) * a[i]; g[i] = ((rgb[i] >> 8) & 0xFF) * a[i]; b[i] = (rgb[i] & 0xFF) * a[i];
        }
        int w = W, h = H;
        for (DWORD level = 0; level < t->GetLevelCount(); ++level)
        {
            D3DLOCKED_RECT lr;
            if (FAILED(t->LockRect(level, &lr, nullptr, 0))) { t->Release(); return nullptr; }
            for (int y = 0; y < h; ++y)
            {
                uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch);
                for (int x = 0; x < w; ++x)
                {
                    const size_t i = size_t(y) * w + x;
                    // level 0 keeps the icon colour under alpha 0 too
                    const uint32_t c = level == 0 ? (rgb[i] & 0xFFFFFF) : a[i] > 0.0f
                        ? (uint32_t(std::min(255.0f, r[i] / a[i] + 0.5f)) << 16) | (uint32_t(std::min(255.0f, g[i] / a[i] + 0.5f)) << 8) | uint32_t(std::min(255.0f, b[i] / a[i] + 0.5f))
                        : 0;
                    row[x] = (uint32_t(a[i] * 255.0f + 0.5f) << 24) | c;
                }
            }
            t->UnlockRect(level);
            if (w == 1 && h == 1) break;
            const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x)
                {
                    float sa = 0, sr = 0, sg = 0, sb = 0;
                    for (int j = 0; j < 2; ++j)
                        for (int k = 0; k < 2; ++k)
                        {
                            const size_t s = size_t(std::min(h - 1, y * 2 + j)) * w + std::min(w - 1, x * 2 + k);
                            sa += a[s]; sr += r[s]; sg += g[s]; sb += b[s];
                        }
                    const size_t d = size_t(y) * nw + x;
                    a[d] = sa * 0.25f; r[d] = sr * 0.25f; g[d] = sg * 0.25f; b[d] = sb * 0.25f;
                }
            w = nw; h = nh;
        }
        return t;
    }

    // A copy of the font atlas' TextureInfo that points at the icon atlas.
    struct FakeTexture { uint8_t info[0x7C]; uint8_t plat[0x20]; };

    void* AtlasTexture(const uint8_t* fontInfo)
    {
        IDirect3DDevice9* d = Direct3DDevice;
        if (!fontInfo || !d || bFailed) return nullptr;
        if (d != dev)
        {
            if (atlas) atlas->Release();
            atlas = nullptr;
            dev = d;
            *reinterpret_cast<void**>(0x870940) = nullptr;   // 0x5BCC30's last TextureInfo: bind again even at the same address
        }
        if (!atlas && !(atlas = BuildAtlas()))
        {
            bFailed = true;
            DiagNote("ButtonIcons: the icon atlas could not be created");
            return nullptr;
        }
        static std::map<const uint8_t*, FakeTexture> copies;
        auto [it, fresh] = copies.try_emplace(fontInfo);
        FakeTexture& f = it->second;
        if (fresh)
        {
            memcpy(f.info, fontInfo, sizeof(f.info));
            memset(f.plat, 0, sizeof(f.plat));
            *reinterpret_cast<uint8_t**>(f.info) = f.plat;
            *reinterpret_cast<uint32_t*>(f.info + 0x24) = TexHash("ULTIMATEFIX_BUTTONICONS");   // own name: code that checks the font's name (HD font size) leaves the icons alone
            *reinterpret_cast<int16_t*>(f.info + 0x44) = int16_t(kIconAtlasW);
            *reinterpret_cast<int16_t*>(f.info + 0x46) = int16_t(kIconAtlasH);
        }
        *reinterpret_cast<IDirect3DTexture9**>(f.plat + 0x18) = atlas;
        return f.info;
    }

    // 0x51BFC0 (thiscall on the FEngFont): one glyph quad at pen x / line y
    int __fastcall Quad(uint8_t* font, void*, const Glyph* glyph, float x, float y, const uint32_t* colors, uint8_t* ro, int a7, int depth)
    {
        if (glyph->x != 0xFFFF || glyph->y >= kCount || glyph->code != kFirst + glyph->y)
        {
            // an HD font texture: the glyph is measured against the original texture size (HDContent.ixx)
            uint8_t* ti = *reinterpret_cast<uint8_t**>(font + 8);
            uint32_t saved = 0;
            const bool hd = HDFontSize(font, ti, saved);
            const int poly = shQuad.unsafe_thiscall<int>(font, glyph, x, y, colors, ro, a7, depth);
            if (hd) HDFontSizeRestore(ti, saved);
            return poly;
        }
        void* tex = AtlasTexture(*reinterpret_cast<const uint8_t**>(font + 8));
        if (!tex) return 0;
        const ButtonIconDef& d = kButtonIcons[glyph->y];
        const float x0 = glyph->xoff + x, y0 = glyph->yoff + *reinterpret_cast<const float*>(font + 0x28) + y;
        uint32_t z = 0;   // the game's glyph depth (only with flag 0x100)
        if (depth & 0xFF) z = *reinterpret_cast<const uint32_t*>(*reinterpret_cast<const uint8_t* const*>(*reinterpret_cast<const uint8_t* const*>(ro + 8) + 0x2C) + 0x24);
        // RGB 0x80 is 1.0 in the FE shader (it doubles the vertex colour); the text's alpha stays
        uint32_t white[4];
        for (int i = 0; i < 4; ++i) white[i] = (colors[i] & 0xFF000000) | 0x808080;
        const float u0 = float(d.x) / kIconAtlasW, v0 = float(d.y) / kIconAtlasH;
        const float u1 = float(d.x + d.w) / kIconAtlasW, v1 = float(d.y + d.h) / kIconAtlasH;
        auto* poly = reinterpret_cast<uint8_t*(__thiscall*)(uint8_t*, float, float, float, float, uint32_t, float, float, float, float, uint32_t*, int, int)>(kAddPoly)(
            ro, x0, y0, x0 + glyph->w, y0 + glyph->h, z, u0, v0, u1, v1, white, a7, depth);
        if (poly) *reinterpret_cast<void**>(poly + 0x90) = tex;
        return int(reinterpret_cast<uintptr_t>(poly));
    }
}

class ButtonIcons
{
public:
    ButtonIcons()
    {
        WFP::onInitEvent() += []()
        {
            using namespace BI;
            auto render = hook::pattern("83 EC 38 53 55 56 8B 74 24 50 DB 46 70 8B 5E 6C 57 8B F9 D8 4F 2C");   // 0x51C110
            auto quad = hook::pattern("83 EC 1C 8B 54 24 20 0F B7 42 04 56 8B 71 08 57");                      // 0x51BFC0 (ends before +0x10, which HD font plugins patch)
            auto search = hook::pattern("55 8B EC 8B 55 10 85 D2 53 56 57 74 29 8B 7D 14");                    // 0x6F45B0
            auto lineW = hook::pattern("83 EC 14 57 8B 7C 24 1C 85 FF 89 4C 24 04 75 0D");                     // 0x50BCE0
            auto textW = hook::pattern("56 8B 74 24 08 57 6A 00 6A 00 6A 00 56 8B F9 E8");                     // 0x50BEC0
            auto textH = hook::pattern("51 53 8B 5C 24 0C 85 DB 55 8B E9 75 0C");                              // 0x50BF40
            auto lines = hook::pattern("83 EC 10 56 8B 74 24 18 85 F6 89 4C 24 0C 75 09");                     // 0x50C080
            static const uint8_t kLastTexture[] = { 0x8B, 0x0D, 0x40, 0x09, 0x87, 0x00 };   // 0x5BCC39 mov ecx, [0x870940] (cleared by AtlasTexture)
            if (render.size() != 1 || quad.size() != 1 || search.size() != 1 || lineW.size() != 1 || textW.size() != 1 ||
                textH.size() != 1 || lines.size() != 1 || memcmp(reinterpret_cast<const void*>(0x5BCC39), kLastTexture, sizeof(kLastTexture)) != 0)
            {
                DiagNote("ButtonIcons: NOT FOUND");
                return;
            }
            shSearch = safetyhook::create_inline(search.get_first(), Search);
            shQuad = safetyhook::create_inline(quad.get_first(), Quad);
            shRender = safetyhook::create_inline(render.get_first(), RenderString);
            shLineWidth = safetyhook::create_inline(lineW.get_first(), LineWidth);
            shTextWidth = safetyhook::create_inline(textW.get_first(), TextWidth);
            shTextHeight = safetyhook::create_inline(textH.get_first(), TextHeight);
            shWrappedLines = safetyhook::create_inline(lines.get_first(), WrappedLines);
            DiagNote("ButtonIcons: %d icons", kCount);
        };
    }
} ButtonIcons;
