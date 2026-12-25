module;

#include <stdafx.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <string>
#include <map>
#include <charconv>
#include <system_error>

export module CustomFont;

import ComVars;
import Diagnostics;
import Resolution;

// Custom fonts ([HUD] CustomFonts), after xan1242's NFS_CustomFont (MIT, see licenses/)
//  - Font files in CustomFonts\ replace the game's font of the same name (file name = font name, as in NFS_CustomFont
//    packs). With CustomFonts\Low, \Mid and \High the folder for the screen height comes first, then the smaller ones.
//  - They are loaded through the game's resource loader before LoadGlobalAChunks (call 0x57ED8F).
//  - LoaderFEngFont (bChunk loader slot 0x7FA858): the game's own font of a replaced name is not loaded once the
//    custom one is in. The custom file's chunk is told apart by its size and font header, read from the file itself.
//  - UnloaderFEngFont (slot 0x7FA8E8) looks the font up by name (FindFont call 0x5372A7); here it gets the font made from
//    the very chunk it unloads, so a language file that leaves never takes a custom font with it.
//  - Custom fonts are drawn in their own, larger units and scaled down to the game's size. The scale comes from
//    NFS_CustomFont.ini ([FontScaleLow] / [FontScaleMid] / [FontScaleHigh]) or NFS_CustomFont.txt (folder without
//    Low / Mid / High), else from the height of the game's font it replaces.
//  - The scale goes on the text matrix (cFEngRender::RenderString 0x536FE4), the size calls of the text layout
//    (line width, text height, character width) and the wrap width handed to FEngFont::RenderString (call 0x537085).
// Sites as in NFS_CustomFont for SPEED2.EXE v1.2 US, each one checked. One that differs switches the feature off.

namespace CF
{
    constexpr uintptr_t kFonts = 0x863768;   // FEngFonts list head (+0 next; the head is its own end)
    constexpr uintptr_t kLoadGlobalA = 0x57FB00, kCreateResourceFile = 0x57CEF0, kBeginLoading = 0x57BD70, kServiceLoading = 0x57EF60;
    constexpr uintptr_t kFindFont = 0x51BD70, kRender = 0x51C110, kLineWidth = 0x50BCE0, kTextHeight = 0x50BF40, kCharWidth = 0x50BC10;
    constexpr uint32_t kFontChunk = 0x00030201;   // + 8 name (256), + 264 texture name (256), + 520 RealFont
    constexpr size_t kHead = 0x30;

    struct Custom
    {
        std::string name, path;                // path relative to the game folder, as the game opens its own files
        float scale = 0.0f;                    // from the scale files, 0 = from the game's font
        uint32_t size = 0;                     // the font chunk in the file: size and the start of its font data
        uint8_t head[kHead] = {};
        float gameHeight = 0.0f;               // height of the game's font of that name
        uint8_t* font = nullptr;               // the FEngFont made from it
    };
    std::vector<Custom> customs;

    float Scale(const void* font)
    {
        for (const Custom& c : customs)
            if (c.font == font)
            {
                if (c.scale > 0.0f) return c.scale;
                const float own = *reinterpret_cast<const float*>(c.font + 0x24);
                return c.gameHeight > 0.0f && own > 0.0f ? c.gameHeight / own : 1.0f;
            }
        return 1.0f;
    }

    // ---------------------------------------------------------------- files
    std::string Upper(std::string s) { for (char& ch : s) ch = char(toupper(uint8_t(ch))); return s; }
    std::string Trim(const std::string& s)
    {
        const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }
    // The number at the start of a (trimmed) value, as atof / atoi read it but whatever the locale; 0 without one, as they give.
    template <class T> T Number(const std::string& s)
    {
        const char* b = s.data();
        const char* e = b + s.size();
        if (b != e && *b == '+') ++b;
        T v{};
        return std::from_chars(b, e, v).ec == std::errc() ? v : T{};
    }

    // "NAME = value" per line. With sections only the lines of that section; the .txt has none and also counts "/" and "[" as comments.
    std::map<std::string, std::string> ReadKeys(const std::filesystem::path& file, const char* section)
    {
        std::map<std::string, std::string> keys;
        std::ifstream in(file);
        std::string line, current;
        while (std::getline(in, line))
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';' || (!section && (line[0] == '/' || line[0] == '['))) continue;
            if (line[0] == '[') { current = Upper(Trim(line.substr(1, line.find(']') - 1))); continue; }
            if (section && current != section) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string value = line.substr(eq + 1);
            value = Trim(value.substr(0, value.find_first_of("#;")));
            keys.try_emplace(Upper(Trim(line.substr(0, eq))), value);
        }
        return keys;
    }

    // the font chunks of a file: name, size and the start of the font data
    bool ReadFontChunk(const std::filesystem::path& file, Custom& c)
    {
        std::ifstream in(file, std::ios::binary);
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (size_t o = 0; d.size() - o >= 8;)
        {
            const uint32_t id = *reinterpret_cast<const uint32_t*>(&d[o]), size = *reinterpret_cast<const uint32_t*>(&d[o + 4]);
            if (size > d.size() - o - 8) break;                // runs past the end: the rest of the file is broken
            if (id == kFontChunk && size >= 520 + kHead)
            {
                const char* name = reinterpret_cast<const char*>(&d[o + 8]);
                if (_stricmp(std::string(name, strnlen(name, 256)).c_str(), c.name.c_str()) == 0)
                {
                    c.size = size;
                    memcpy(c.head, &d[o + 520], kHead);
                    return true;
                }
            }
            o += 8 + size_t(size);
        }
        return false;
    }

    // NFS_CustomFont's settings and folder (set at start)
    std::filesystem::path game;
    std::string folder;
    int mid = 960, high = 1200;
    std::vector<std::filesystem::path> IniFiles() { return { game / "scripts" / "NFS_CustomFont.ini", game / "NFS_CustomFont.ini" }; }

    // Runs when the fonts are loaded: only then has the game read the picture size from its settings.
    void Scan()
    {
        // the folder for the screen height first, then the smaller ones, then the folder itself
        const int height = GetChosenRes().second;
        struct Level { const char* sub; const char* section; };
        std::vector<Level> levels;
        if (height > high) levels.push_back({ "High", "FONTSCALEHIGH" });
        if (height > mid) levels.push_back({ "Mid", "FONTSCALEMID" });
        levels.push_back({ "Low", "FONTSCALELOW" });
        levels.push_back({ "", nullptr });

        std::string bad;
        for (const Level& l : levels)
        {
            std::map<std::string, std::string> scales;
            if (l.section) for (const auto& f : IniFiles()) scales.merge(ReadKeys(f, l.section));
            else scales = ReadKeys(game / "scripts" / "NFS_CustomFont.txt", nullptr);
            const std::filesystem::path dir = std::filesystem::path(folder) / l.sub;
            std::error_code ec;
            for (const auto& e : std::filesystem::directory_iterator(game / dir, ec))
            {
                if (!e.is_regular_file()) continue;
                Custom c;
                c.name = Upper(e.path().stem().string());
                if (std::any_of(customs.begin(), customs.end(), [&](const Custom& o) { return o.name == c.name; })) continue;
                c.path = (dir / e.path().filename()).string();
                if (c.path.size() >= 60) { bad += " " + c.path + " (path too long)"; continue; }   // ResourceFile keeps 60 characters
                if (!ReadFontChunk(e.path(), c)) { bad += " " + c.path + " (no font " + c.name + ")"; continue; }
                if (scales.contains(c.name)) c.scale = std::max(0.0f, float(Number<double>(scales[c.name])));
                customs.push_back(std::move(c));
            }
        }
        std::string names;
        for (const Custom& c : customs) names += " " + c.path + (c.scale > 0.0f ? " x" + std::to_string(c.scale) : " (scale from the game's font)");
        DiagNote("CustomFont: %d fonts for %d px:%s%s%s", int(customs.size()), height, names.c_str(), bad.empty() ? "" : ", skipped:", bad.c_str());
    }

    // ---------------------------------------------------------------- loading
    uint32_t(__cdecl* fnLoader)(uint8_t*) = nullptr;
    uint32_t(__cdecl* fnUnloader)(uint8_t*) = nullptr;
    uint8_t* unloadChunk = nullptr;

    uint32_t __cdecl Loader(uint8_t* chunk)
    {
        if (*reinterpret_cast<const uint32_t*>(chunk) != kFontChunk) return fnLoader(chunk);
        const char* name = reinterpret_cast<const char*>(chunk + 8);
        for (Custom& c : customs)
        {
            if (_stricmp(name, c.name.c_str()) != 0) continue;
            const uint8_t* data = chunk + 520;
            if (*reinterpret_cast<const uint32_t*>(chunk + 4) == c.size && memcmp(data, c.head, kHead) == 0)
            {
                const uint32_t r = fnLoader(chunk);
                if (r && !c.font) c.font = *reinterpret_cast<uint8_t**>(kFonts);   // a new font goes in at the head
                return r;
            }
            c.gameHeight = float(*reinterpret_cast<const int32_t*>(data + 0x24));
            if (c.font) return 1;                                     // done for the loader, the custom font stays in its place
            break;
        }
        return fnLoader(chunk);
    }

    uint32_t __cdecl Unloader(uint8_t* chunk)
    {
        unloadChunk = chunk;
        const uint32_t r = fnUnloader(chunk);
        unloadChunk = nullptr;
        return r;
    }
    // The unloader is reached only through its slot (0x7FA8E8), so this always runs inside Unloader with unloadChunk set.
    void* __cdecl FindForUnload(uint32_t)
    {
        for (uint8_t* f = *reinterpret_cast<uint8_t**>(kFonts); f != reinterpret_cast<uint8_t*>(kFonts); f = *reinterpret_cast<uint8_t**>(f))
            if (*reinterpret_cast<uint8_t**>(f + 0x1C) == unloadChunk + 8)
            {
                for (Custom& c : customs) if (c.font == f) c.font = nullptr;
                return f;
            }
        return nullptr;
    }

    void __cdecl LoadGlobalA()
    {
        Scan();
        int queued = 0;
        for (const Custom& c : customs)
        {
            void* file = reinterpret_cast<void*(__cdecl*)(const char*, int, int, int, int)>(kCreateResourceFile)(c.path.c_str(), 1, 0, 0, 0);
            if (!file) continue;
            reinterpret_cast<void(__thiscall*)(void*, void*, void*)>(kBeginLoading)(file, nullptr, nullptr);
            ++queued;
        }
        if (queued) reinterpret_cast<int(__cdecl*)()>(kServiceLoading)();
        reinterpret_cast<void(__cdecl*)()>(kLoadGlobalA)();
    }

    // ---------------------------------------------------------------- scale
    void __fastcall RenderString(void* font, void*, void* color, const wchar_t* text, uint8_t* str, void* mtx, void* ro, void* info)
    {
        auto render = reinterpret_cast<void(__thiscall*)(void*, void*, const wchar_t*, uint8_t*, void*, void*, void*)>(kRender);
        const float s = Scale(font);
        if (s == 1.0f) return render(font, color, text, str, mtx, ro, info);
        // the wrap width (FEString +0x74) is in screen units, the glyphs in the font's: in font units while drawing
        // (very large values mean no wrap and stay)
        uint32_t& wrap = *reinterpret_cast<uint32_t*>(str + 0x74);
        const uint32_t saved = wrap;
        if (wrap < 0x1000000) wrap = uint32_t(float(wrap) / s + 0.5f);
        render(font, color, text, str, mtx, ro, info);
        wrap = saved;
    }
    float __fastcall LineWidth(void* font, void*, const wchar_t* text, uint32_t flags, uint32_t maxWidth, bool* wrapped)
    {
        return reinterpret_cast<float(__thiscall*)(void*, const wchar_t*, uint32_t, uint32_t, bool*)>(kLineWidth)(font, text, flags, maxWidth, wrapped) * Scale(font);
    }
    float __fastcall TextHeight(void* font, void*, const wchar_t* text, uint32_t flags)
    {
        return reinterpret_cast<float(__thiscall*)(void*, const wchar_t*, uint32_t)>(kTextHeight)(font, text, flags) * Scale(font);
    }
    float __fastcall CharWidth(void* font, void*, uint32_t ch, uint32_t prev, uint32_t flags)
    {
        return reinterpret_cast<float(__thiscall*)(void*, uint32_t, uint32_t, uint32_t)>(kCharWidth)(font, ch, prev, flags) * Scale(font);
    }
    // the dialog size picks its layout from the font height
    void* __cdecl FindFontForDialog(uint32_t hash)
    {
        static uint8_t copy[0x30];
        uint8_t* font = reinterpret_cast<uint8_t*(__cdecl*)(uint32_t)>(kFindFont)(hash);
        if (!font) return font;
        const float s = Scale(font);
        if (s == 1.0f) return font;
        memcpy(copy, font, sizeof(copy));
        *reinterpret_cast<float*>(copy + 0x24) *= s;
        return copy;
    }
}

class CustomFont
{
public:
    CustomFont()
    {
        WFP::onInitEvent() += []()
        {
            using namespace CF;
            CIniReader iniReader(WSF_INI);
            if (iniReader.ReadInteger("HUD", "CustomFonts", 1) == 0) { DiagNote("CustomFont: off (INI)"); return; }
            if (GetModuleHandleA("NFS_CustomFont.asi"))
            {
                DiagNote("CustomFont: OFF - NFS_CustomFont.asi is loaded and loads the fonts itself (remove it, this replaces it)");
                return;
            }

            // NFS_CustomFont's own settings, in scripts\ or the game folder
            game = GetExeModulePath<std::filesystem::path>();
            std::map<std::string, std::string> main;
            for (const auto& f : IniFiles()) main.merge(ReadKeys(f, "MAIN"));
            folder = main.contains("FONTFOLDER") && !main["FONTFOLDER"].empty() ? main["FONTFOLDER"] : "CustomFonts";
            mid = main.contains("THRESHOLDMID") ? Number<int>(main["THRESHOLDMID"]) : 960;
            high = main.contains("THRESHOLDHIGH") ? Number<int>(main["THRESHOLDHIGH"]) : 1200;
            if (!std::filesystem::is_directory(game / folder)) return;

            // every site must still be the game's code
            auto callTo = [](uintptr_t at, uintptr_t target) { return *reinterpret_cast<const uint8_t*>(at) == 0xE8 && injector::GetBranchDestination(at).as_int() == target; };
            const uintptr_t lineSites[] = { 0x4B5198, 0x4BDB3D, 0x4BDBB4, 0x50BECF, 0x50BF09, 0x540BAA };
            const uintptr_t heightSites[] = { 0x51D0F7, 0x51D230, 0x51D429, 0x51D55E, 0x51D699, 0x51D7A1, 0x51D944 };
            const uintptr_t charSites[] = { 0x49F9AA, 0x5201C3 };
            bool ok = callTo(0x57ED8F, kLoadGlobalA) && callTo(0x537085, kRender) && callTo(0x526CCA, kFindFont) && callTo(0x5372A7, kFindFont) &&
                      *reinterpret_cast<const uint32_t*>(0x7FA858) == 0x52CD00 && *reinterpret_cast<const uint32_t*>(0x7FA8E8) == 0x537290 &&
                      memcmp(reinterpret_cast<const void*>(0x536FC2), "\xC7\x44\x24\x14\x00\x00\x80\x3F", 8) == 0 &&
                      memcmp(reinterpret_cast<const void*>(0x536FE4), "\x8B\x5E\x2C\x8D\x44\x24\x30", 7) == 0;
            for (uintptr_t a : lineSites) ok = ok && callTo(a, kLineWidth);
            for (uintptr_t a : heightSites) ok = ok && callTo(a, kTextHeight);
            for (uintptr_t a : charSites) ok = ok && callTo(a, kCharWidth);
            if (!ok) { DiagNote("CustomFont: NOT FOUND (the game's font code is not as expected)"); return; }

            injector::MakeCALL(0x57ED8F, LoadGlobalA, true);
            fnLoader = reinterpret_cast<uint32_t(__cdecl*)(uint8_t*)>(0x52CD00);
            fnUnloader = reinterpret_cast<uint32_t(__cdecl*)(uint8_t*)>(0x537290);
            injector::WriteMemory<void*>(0x7FA858, reinterpret_cast<void*>(Loader), true);
            injector::WriteMemory<void*>(0x7FA8E8, reinterpret_cast<void*>(Unloader), true);
            injector::MakeCALL(0x5372A7, FindForUnload, true);

            injector::MakeCALL(0x537085, RenderString, true);
            injector::MakeCALL(0x526CCA, FindFontForDialog, true);
            for (uintptr_t a : lineSites) injector::MakeCALL(a, LineWidth, true);
            for (uintptr_t a : heightSites) injector::MakeCALL(a, TextHeight, true);
            for (uintptr_t a : charSites) injector::MakeCALL(a, CharWidth, true);
            // the text matrix: the string's scale (1, or the Japanese / Korean one) times the font's
            static auto Matrix = safetyhook::create_mid(0x536FE4, [](SafetyHookContext& regs)
            {
                *reinterpret_cast<float*>(regs.esp + 0x14) *= Scale(*reinterpret_cast<void**>(regs.esp + 0x1C));
            });
        };
    }
} CustomFont;
