module;

#include <stdafx.h>
#include <string>
#include <vector>
#include <mutex>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#include "DefaultIni.h"

export module Diagnostics;

import ComVars;

export void DiagNote(const char* fmt, ...);
export void IniSetString(const char* section, const char* key, const std::string& num);   // used by the menus: writes one INI value
export void IniSetInt(const char* section, const char* key, int value);
export struct IniValue { std::string section, key, value; };
export void IniSetValues(const std::vector<IniValue>& values);   // several values, one read and one write of the file

// Pattern check for one feature (a block of patches that belong together). On another EXE the feature stays off
// and logs one line instead of crashing on a missing match.
//  - Need: the pattern must match exactly `count` times. The whole image is scanned again, so a pattern that
//    count(), get_first() or find_pattern already looked at is counted in full.
//  - Bytes: the original bytes at an address the feature writes outside its pattern (or at a fixed address).
//  - Report: true when everything matched; otherwise logs "<feature>: OFF - not found: a, b (not the game's v1.2 code)".
export class PatternCheck
{
public:
    explicit PatternCheck(const char* feature) : name(feature) {}

    bool Need(hook::pattern& p, const char* what, size_t count = 1) { p.clear(); return Counted(p, what, count); }
    // As Need, for a pattern already counted in full (size(), empty() or FindCounted): no second scan.
    bool Counted(hook::pattern& p, const char* what, size_t count = 1)
    {
        const size_t n = p.size();
        if (n != count) missing.push_back(n ? std::format("{} ({} matches)", what, n) : std::string(what));
        return n == count;
    }
    bool Bytes(const void* at, std::initializer_list<uint8_t> orig, const char* what)
    {
        const bool same = at && std::equal(orig.begin(), orig.end(), static_cast<const uint8_t*>(at));
        if (!same) missing.emplace_back(what);
        return same;
    }
    void Miss(const char* what) { missing.emplace_back(what); }
    bool Ok() const { return missing.empty(); }
    // every missing item with `before` in front of it ("\n- " gives a list)
    std::string List(const char* before) const { std::string s; for (const auto& m : missing) s += before + m; return s; }
    bool Report() const
    {
        if (Ok()) return true;
        DiagNote("%s: OFF - not found: %s (not the game's v1.2 code)", name, List(", ").c_str() + 2);
        return false;
    }

private:
    const char* name;
    std::vector<std::string> missing;
};

// find_pattern, but the chosen alternative is counted in full, so PatternCheck::Counted needs no second scan.
// The choice is the same: the first alternative that matches at all.
export template <typename... Args> hook::pattern FindCounted(Args... alternatives)
{
    hook::pattern p;
    ((p = hook::pattern(alternatives), !p.empty()) || ...);
    return p;
}

// Diagnostics. See [DIAGNOSTICS] in the INI.
//  1. UpdateIni
//     - Keys missing in the user's NFSU2UltimateFix.ini (an older file after an update) are added
//       from the default INI (DefaultIni.h) with their comments.
//     - Runs at DLL load, before any module reads the file.
//     - The user's values are kept. A missing section is appended at the end.
//     - Options that no longer exist are removed, and comments are refreshed from the default file.
//  2. StartupLog: NFSU2UltimateFix.log
//     - Game EXE (size, build stamp, 4 GB patch), Windows version, CPU cores.
//     - The modules' notes (what they patched, what they found taken or missing) and the other plugins in the process.
//  3. CrashLog / CrashDump
//     - An unhandled exception writes NFSU2UltimateFix.crash.log: code, address as module + offset,
//       registers, the call stack as module + offset, and all modules. Optionally also a minidump.
//  4. ConflictWarning: one message box at start when another plugin does the same job
//     (a second WidescreenFix, a loader with a built-in WidescreenFix, a separate high-fps audio fix).
//  5. HangWatch: see below.

namespace DG
{
    std::mutex mtx;
    std::vector<std::string> notes;
    std::wstring dir;            // folder of the INI (= of this .asi), with a trailing backslash
    bool bStartupLog = true, bCrashLog = true, bCrashDump = false, bConflict = true, bUpdateIni = true;
    bool logWritten = false;     // notes after the startup log are appended to it
    LPTOP_LEVEL_EXCEPTION_FILTER prevFilters[4] = {};   // filters CrashFilter replaced, oldest first
    int prevCount = 0;
    std::string iniUpdate;       // what UpdateIni did (for the log)
    std::string iniTakenOver;    // what TakeOverOldIni did (for the log)

    std::wstring Path(const wchar_t* name) { return dir + name; }
    FILE* Open(const std::wstring& path, const wchar_t* mode) { FILE* f = nullptr; return _wfopen_s(&f, path.c_str(), mode) == 0 ? f : nullptr; }

    // ---------------------------------------------------------------- 1. INI update
    struct Line { std::string text, section, key; };

    std::string Trim(std::string s)
    {
        const char* ws = " \t\r";
        s.erase(0, s.find_first_not_of(ws));
        const auto e = s.find_last_not_of(ws);
        s.erase(e == std::string::npos ? 0 : e + 1);
        return s;
    }
    std::string Lower(std::string s) { for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return s; }

    std::vector<Line> Parse(const std::string& text)
    {
        std::vector<Line> out;
        std::string sec;
        size_t p = 0;
        while (p <= text.size())
        {
            size_t e = text.find('\n', p);
            if (e == std::string::npos) e = text.size();
            std::string ln = text.substr(p, e - p);
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            const std::string t = Trim(ln);
            Line l{ ln, sec, "" };
            const size_t close = t.find(']');                // "[SECTION]", also with a comment after it
            if (t.size() > 1 && t.front() == '[' && close != std::string::npos &&
                (close + 1 == t.size() || t.find_first_not_of(" \t", close + 1) == t.find_first_of(";#", close + 1)))
            { sec = Lower(Trim(t.substr(1, close - 1))); l.section = sec; l.key = "["; }
            else if (!t.empty() && t[0] != ';' && t[0] != '#' && t.find('=') != std::string::npos) l.key = Lower(Trim(t.substr(0, t.find('='))));
            out.push_back(l);
            if (e == text.size()) break;
            p = e + 1;
        }
        return out;
    }

    // First start as NFSU2UltimateFix: the old NFSUnderground2.WidescreenFix.ini next to it is taken over once.
    // The new file is the default one with each value of the old file, read from the option's old section
    // (the options were sorted into new sections; [CAMERA] Enable became [MOUSELOOK] MouseLook).
    // The old Controls.ini is copied under the new name. The old files stay where they are.
    struct Moved { const char* sec; const char* key; const char* oldSec; const char* oldKey; };
    constexpr Moved kMoved[] = {
        { "general", "language", "language", "language" },
        { "general", "skipintro", "misc", "skipintro" },
        { "general", "noopticaldrivefix", "misc", "noopticaldrivefix" },
        { "display", "windowedmode", "misc", "windowedmode" },
        { "display", "monitor", "misc", "monitor" },
        { "display", "renderscale", "graphics", "renderscale" },
        { "display", "fpslimit", "timebase", "fpslimit" },
        { "display", "framepacing", "timebase", "framepacing" },
        { "display", "vrrcheck", "timebase", "vrrcheck" },
        { "display", "uncappedloading", "timebase", "uncappedloading" },
        { "graphics", "smaa", "graphics", "smaa" },
        { "graphics", "anisotropylevel", "graphics", "anisotropylevel" },
        { "graphics", "brightness", "graphics", "brightness" },
        { "graphics", "gamma", "graphics", "gamma" },
        { "graphics", "fixfov", "main", "fixfov" },
        { "graphics", "fovscaling", "main", "scaling" },
        { "graphics", "raindropletsscale", "misc", "raindropletsscale" },
        { "graphics", "lighttrailblend", "graphics", "lighttrailblend" },
        { "hud", "fixhud", "main", "fixhud" },
        { "hud", "hudaspectratioconstraint", "main", "hudaspectratioconstraint" },
        { "hud", "hudscale", "main", "hudscale" },
        { "hud", "hudsafezone", "main", "hudsafezone" },
        { "hud", "fescale", "main", "fescale" },
        { "hud", "autofitfe", "main", "autofitfe" },
        { "hud", "disablecutsceneborders", "misc", "disablecutsceneborders" },
        { "hud", "hidecursorinrace", "misc", "hidecursorinrace" },
        { "movies", "mp4movies", "movies", "mp4movies" },
        { "movies", "videocolors", "graphics", "videocolors" },
        { "movies", "fmvwidescreenmode", "main", "fmvwidescreenmode" },
        { "movies", "fmvscale", "main", "fmvscale" },
        { "movies", "autofitfmv", "main", "autofitfmv" },
        { "movies", "fmvfillwidth", "main", "fmvfillwidth" },
        { "highfps", "fixedstep", "timebase", "fixedstep" },
        { "highfps", "smoothcutscenecamera", "timebase", "smoothcutscenecamera" },
        { "highfps", "highfpsfixes", "timebase", "highfpsfixes" },
        { "highfps", "highfpsaudiofix", "timebase", "highfpsaudiofix" },
        { "highfps", "highfpsrainfix", "timebase", "highfpsrainfix" },
        { "highfps", "lighttrailfix", "timebase", "lighttrailfix" },
        { "highfps", "fixnostraillength", "nostrail", "fixnostraillength" },
        { "audio", "pauseroadnoisefix", "misc", "pauseroadnoisefix" },
        { "controller", "nativeinput", "controller", "nativeinput" },
        { "controller", "buttonicons", "misc", "buttonicons" },
        { "controller", "leftstickdeadzone", "misc", "leftstickdeadzone" },
        { "controller", "rightstickdeadzone", "misc", "rightstickdeadzone" },
        { "controller", "shiftthreshold", "controller", "shiftthreshold" },
        { "controller", "stickbuttonthreshold", "controller", "stickbuttonthreshold" },
        { "controller", "triggerbuttonthreshold", "controller", "triggerbuttonthreshold" },
        { "controller", "keyboardmode", "controller", "keyboardmode" },
        { "controller", "confinemouse", "controller", "confinemouse" },
        { "controller", "rumble", "controller", "rumble" },
        { "controller", "rumblestrength", "controller", "rumblestrength" },
        { "controller", "triggerrumble", "controller", "triggerrumble" },
        { "controller", "dualsense", "controller", "dualsense" },
        { "controller", "lightbarcolor", "controller", "lightbarcolor" },
        { "controller", "triggerresistance", "controller", "triggerresistance" },
        { "controller", "gyrosteering", "controller", "gyrosteering" },
        { "controller", "gyrorange", "controller", "gyrorange" },
        { "controller", "gyrodeadzone", "controller", "gyrodeadzone" },
        { "camera", "fixedhoodcam", "camera", "fixedhoodcam" },
        { "camera", "hoodhorizonlock", "camera", "hoodhorizonlock" },
        { "camera", "hoodcenterengine", "camera", "hoodcenterengine" },
        { "dynamiccamera", "dynamicfov", "dynamiccamera", "dynamicfov" },
        { "dynamiccamera", "dynamicfovfullspeed", "dynamiccamera", "dynamicfovfullspeed" },
        { "dynamiccamera", "dynamicfovsmoothing", "dynamiccamera", "dynamicfovsmoothing" },
        { "dynamiccamera", "shiftdip", "dynamiccamera", "shiftdip" },
        { "dynamiccamera", "shiftdipstrength", "dynamiccamera", "shiftdipstrength" },
        { "dynamiccamera", "shiftdipin", "dynamiccamera", "shiftdipin" },
        { "dynamiccamera", "shiftdiprecovery", "dynamiccamera", "shiftdiprecovery" },
        { "dynamiccamera", "camerashake", "dynamiccamera", "camerashake" },
        { "dynamiccamera", "camerashakefullspeed", "dynamiccamera", "camerashakefullspeed" },
        { "dynamiccamera", "camerashakefrequency", "dynamiccamera", "camerashakefrequency" },
        { "dynamiccamera", "camerashakeidle", "dynamiccamera", "camerashakeidle" },
        { "dynamiccamera", "farfov", "dynamiccamera", "farfov" },
        { "dynamiccamera", "fardynamicfov", "dynamiccamera", "fardynamicfov" },
        { "dynamiccamera", "fardynamicfovwidening", "dynamiccamera", "fardynamicfovwidening" },
        { "dynamiccamera", "farshake", "dynamiccamera", "farshake" },
        { "dynamiccamera", "farshakestrength", "dynamiccamera", "farshakestrength" },
        { "dynamiccamera", "nearfov", "dynamiccamera", "nearfov" },
        { "dynamiccamera", "neardynamicfov", "dynamiccamera", "neardynamicfov" },
        { "dynamiccamera", "neardynamicfovwidening", "dynamiccamera", "neardynamicfovwidening" },
        { "dynamiccamera", "nearshake", "dynamiccamera", "nearshake" },
        { "dynamiccamera", "nearshakestrength", "dynamiccamera", "nearshakestrength" },
        { "dynamiccamera", "bumperfov", "dynamiccamera", "bumperfov" },
        { "dynamiccamera", "bumperdynamicfov", "dynamiccamera", "bumperdynamicfov" },
        { "dynamiccamera", "bumperdynamicfovwidening", "dynamiccamera", "bumperdynamicfovwidening" },
        { "dynamiccamera", "bumpershake", "dynamiccamera", "bumpershake" },
        { "dynamiccamera", "bumpershakestrength", "dynamiccamera", "bumpershakestrength" },
        { "dynamiccamera", "hoodfov", "dynamiccamera", "hoodfov" },
        { "dynamiccamera", "hooddynamicfov", "dynamiccamera", "hooddynamicfov" },
        { "dynamiccamera", "hooddynamicfovwidening", "dynamiccamera", "hooddynamicfovwidening" },
        { "dynamiccamera", "hoodshake", "dynamiccamera", "hoodshake" },
        { "dynamiccamera", "hoodshakestrength", "dynamiccamera", "hoodshakestrength" },
        { "dynamiccamera", "driftfov", "dynamiccamera", "driftfov" },
        { "dynamiccamera", "driftdynamicfov", "dynamiccamera", "driftdynamicfov" },
        { "dynamiccamera", "driftdynamicfovwidening", "dynamiccamera", "driftdynamicfovwidening" },
        { "dynamiccamera", "driftshake", "dynamiccamera", "driftshake" },
        { "dynamiccamera", "driftshakestrength", "dynamiccamera", "driftshakestrength" },
        { "mouselook", "mouselook", "camera", "enable" },
        { "mouselook", "camerareturntimeout", "camera", "camerareturntimeout" },
        { "mouselook", "camerareturnspeed", "camera", "camerareturnspeed" },
        { "mouselook", "sticklooksensitivity", "camera", "sticklooksensitivity" },
        { "mouselook", "mouselooksensitivity", "camera", "mouselooksensitivity" },
        { "mouselook", "invertlook", "camera", "invertlook" },
        { "mouselook", "onlyallowhorizontalstickmovement", "camera", "onlyallowhorizontalstickmovement" },
        { "saves", "safesave", "misc", "safesave" },
        { "saves", "savebackups", "misc", "savebackups" },
        { "saves", "customuserfilesdirectoryingamedir", "misc", "customuserfilesdirectoryingamedir" },
        { "saves", "writesettingstofile", "misc", "writesettingstofile" },
        { "stability", "poollock", "stability", "poollock" },
        { "stability", "fileguard", "stability", "fileguard" },
        { "stability", "laafix", "stability", "laafix" },
        { "stability", "heapguard", "stability", "heapguard" },
        { "stability", "mirrorcrashfix", "stability", "mirrorcrashfix" },
        { "stability", "resetguard", "stability", "resetguard" },
        { "stability", "nameguard", "stability", "nameguard" },
        { "diagnostics", "startuplog", "diagnostics", "startuplog" },
        { "diagnostics", "crashlog", "diagnostics", "crashlog" },
        { "diagnostics", "crashdump", "diagnostics", "crashdump" },
        { "diagnostics", "hangwatch", "diagnostics", "hangwatch" },
        { "diagnostics", "conflictwarning", "diagnostics", "conflictwarning" },
        { "diagnostics", "updateini", "diagnostics", "updateini" },
        { "diagnostics", "framestats", "diagnostics", "framestats" },
    };

    void TakeOverOldIni(const std::filesystem::path& ini)
    {
        std::error_code ec;
        const std::filesystem::path dirPath = ini.parent_path();
        const std::filesystem::path oldIni = dirPath / L"NFSUnderground2.WidescreenFix.ini";
        const std::filesystem::path oldControls = dirPath / L"NFSUnderground2.WidescreenFix.Controls.ini";
        const std::filesystem::path controls = dirPath / L"NFSU2UltimateFix.Controls.ini";
        if (std::filesystem::exists(oldControls, ec) && !std::filesystem::exists(controls, ec))
            std::filesystem::copy_file(oldControls, controls, ec);
        if (std::filesystem::exists(ini, ec) || !std::filesystem::exists(oldIni, ec)) return;

        FILE* f = Open(oldIni.wstring(), L"rb");
        if (!f) return;
        std::string old;
        { char buf[4096]; size_t n; while ((n = fread(buf, 1, sizeof(buf), f)) > 0) old.append(buf, n); }
        fclose(f);
        const std::vector<Line> o = Parse(old);
        std::vector<Line> d = Parse(kDefaultIni);
        int taken = 0;
        for (Line& dl : d)
        {
            if (dl.key.empty() || dl.key == "[") continue;
            const char* oldSec = dl.section.c_str();
            const char* oldKey = dl.key.c_str();
            for (const Moved& m : kMoved) if (dl.section == m.sec && dl.key == m.key) { oldSec = m.oldSec; oldKey = m.oldKey; break; }
            for (const Line& ol : o)
            {
                if (ol.section != oldSec || ol.key != oldKey) continue;
                const size_t oeq = ol.text.find('='), osc = ol.text.find(';');
                const std::string value = Trim(ol.text.substr(oeq + 1, osc == std::string::npos ? std::string::npos : osc - oeq - 1));
                const size_t deq = dl.text.find('='), dsc = dl.text.find(';');
                std::string line = dl.text.substr(0, deq + 1) + " " + value;
                if (dsc != std::string::npos) line += std::string(line.size() + 1 < dsc ? dsc - line.size() : 1, ' ') + dl.text.substr(dsc);
                dl.text = line;
                ++taken;
                break;
            }
        }
        std::string out;
        for (size_t i = 0; i < d.size(); ++i) { out += d[i].text; if (i + 1 < d.size()) out += "\r\n"; }
        if (FILE* w = Open(ini.wstring(), L"wb")) { fwrite(out.data(), 1, out.size(), w); fclose(w); }
        iniTakenOver = "Settings taken over from NFSUnderground2.WidescreenFix.ini: " + std::to_string(taken) + " options";
    }

    void UpdateIni(const std::wstring& path)
    {
        FILE* f = Open(path, L"rb");
        if (!f) { iniUpdate = "INI not found - nothing to update"; return; }
        std::string user;
        { char buf[4096]; size_t n; while ((n = fread(buf, 1, sizeof(buf), f)) > 0) user.append(buf, n); }
        fclose(f);
        const std::string nl = user.find("\r\n") != std::string::npos ? "\r\n" : "\n";
        std::vector<Line> u = Parse(user);
        const std::vector<Line> d = Parse(kDefaultIni);

        int added = 0;
        std::string sectionsAdded;
        // Walk the default file in order. A missing key goes after the user's last key of that section.
        std::string curSec;
        for (size_t i = 0; i < d.size(); ++i)
        {
            const Line& dl = d[i];
            if (dl.key.empty() || dl.key == "[") continue;
            bool have = false;
            for (const Line& ul : u) if (ul.section == dl.section && ul.key == dl.key) { have = true; break; }
            if (have) continue;
            // Insert after the last key line (or the header) of that section in the user's file.
            int at = -1;
            for (int j = 0; j < static_cast<int>(u.size()); ++j)
                if (u[j].section == dl.section && !u[j].key.empty()) at = j;
            if (at < 0)
            {
                // Section missing: append it (header from the default file, original spelling).
                std::string header;
                for (const Line& h : d) if (h.key == "[" && h.section == dl.section) { header = Trim(h.text); break; }
                if (!u.empty() && !Trim(u.back().text).empty()) u.push_back({ "", u.back().section, "" });
                u.push_back({ header, dl.section, "[" });
                at = static_cast<int>(u.size()) - 1;
                sectionsAdded += " " + header;
            }
            u.insert(u.begin() + at + 1, Line{ dl.text, dl.section, dl.key });
            ++added;
        }

        // Options this WidescreenFix no longer has. Their lines are removed, since they have no effect.
        static const char* kRemoved[][2] = { { "main", "scaling" }, { "misc", "improvegamepadsupport" }, { "misc", "fpslimit" }, { "misc", "highfpscutscenes" },
                                             { "misc", "singlecoreaffinity" }, { "graphics", "consolegamma" }, { "nostrail", "customnostraillength" },
                                             { "graphics", "hideaabug" }, { "misc", "savebackup" }, { "stability", "screenguard" },
                                             { "fov", "fov" }, { "fov", "dynamicfov" }, { "fov", "dynamicfovstrength" }, { "fov", "dynamicfovfullspeed" }, { "fov", "dynamicfovsmoothing" } };
        int removed = 0;
        for (size_t j = 0; j < u.size(); )
        {
            bool drop = false;
            for (auto& r : kRemoved) if (u[j].section == r[0] && u[j].key == r[1]) { drop = true; break; }
            if (drop) { u.erase(u.begin() + j); ++removed; } else ++j;
        }

        // Refresh the comment of every known option from the default file, in case its meaning changed.
        // The user's value stays, placed in the default line's value column.
        int refreshed = 0;
        for (Line& ul : u)
        {
            if (ul.key.empty() || ul.key == "[") continue;
            const Line* dl = nullptr;
            for (const Line& x : d) if (x.section == ul.section && x.key == ul.key) { dl = &x; break; }
            if (!dl) continue;
            const size_t dsc = dl->text.find(';'), usc = ul.text.find(';');
            if (dsc == std::string::npos) continue;
            if (usc != std::string::npos && Trim(ul.text.substr(usc)) == Trim(dl->text.substr(dsc))) continue;
            const size_t ueq = ul.text.find('=');
            const std::string value = Trim(ul.text.substr(ueq + 1, usc == std::string::npos ? std::string::npos : usc - ueq - 1));
            const size_t deq = dl->text.find('=');
            std::string line = dl->text.substr(0, deq + 1) + " " + value;
            line += std::string(line.size() + 1 < dsc ? dsc - line.size() : 1, ' ');
            ul.text = line + dl->text.substr(dsc);
            ++refreshed;
        }

        if (!added && !removed && !refreshed) { iniUpdate = "INI up to date"; return; }
        std::string out;
        for (size_t i = 0; i < u.size(); ++i) { out += u[i].text; if (i + 1 < u.size()) out += nl; }
        if (!user.empty() && user.back() == '\n' && (out.empty() || out.back() != '\n')) out += nl;   // keep the final line break
        FILE* w = Open(path, L"wb");
        if (!w) { iniUpdate = "INI is not up to date but could not be written (read-only?)"; return; }
        fwrite(out.data(), 1, out.size(), w);
        fclose(w);
        iniUpdate = "INI updated: " + std::to_string(added) + " missing option(s) added with their defaults" + (sectionsAdded.empty() ? "" : ", new section(s):" + sectionsAdded) +
                    ", " + std::to_string(removed) + " old option(s) removed, " + std::to_string(refreshed) + " comment(s) brought up to date";
    }

    // ---------------------------------------------------------------- modules in the process
    struct Mod { std::wstring path, name; uintptr_t base, size; };
    std::vector<Mod> Modules()
    {
        std::vector<Mod> out;
        HMODULE mods[1024]; DWORD need = 0;
        if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) return out;
        for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 1024; ++i)
        {
            wchar_t p[MAX_PATH] = {};
            GetModuleFileNameW(mods[i], p, MAX_PATH);
            MODULEINFO mi = {};
            GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi));
            std::wstring path = p, name = path.substr(path.find_last_of(L"\\/") + 1);
            out.push_back({ path, name, reinterpret_cast<uintptr_t>(mi.lpBaseOfDll), mi.SizeOfImage });
        }
        return out;
    }
    std::string Narrow(const std::wstring& w) { std::string s; for (wchar_t c : w) s += (c < 128) ? static_cast<char>(c) : '?'; return s; }
    std::wstring LowerW(std::wstring s) { for (auto& c : s) c = static_cast<wchar_t>(towlower(c)); return s; }

    // Address -> "module+0xOFFSET".
    std::string Where(uintptr_t a, const std::vector<Mod>& mods)
    {
        char b[160];
        for (const Mod& m : mods)
            if (a >= m.base && a < m.base + m.size) { snprintf(b, sizeof(b), "%s+0x%X", Narrow(m.name).c_str(), static_cast<unsigned>(a - m.base)); return b; }
        snprintf(b, sizeof(b), "0x%08X", static_cast<unsigned>(a));
        return b;
    }
    bool InModule(uintptr_t a, const std::vector<Mod>& mods) { for (const Mod& m : mods) if (a >= m.base && a < m.base + m.size) return true; return false; }

    // ---------------------------------------------------------------- 3. crash log
    const char* CodeName(DWORD c)
    {
        switch (c)
        {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_BREAKPOINT: return "breakpoint (int3)";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        case 0xC0000409: return "stack buffer overrun / fail fast";
        default: return "exception";
        }
    }

    // The dump is written by a thread made at start, not by the crashing thread: MiniDumpWriteDump on the crashing thread
    // can deadlock in the loader and gives that thread a broken stack. dbghelp is loaded at start for the same reason.
    typedef BOOL(WINAPI* Dump_t)(HANDLE, DWORD, HANDLE, int, void*, void*, void*);
    Dump_t pDump = nullptr;
    HANDLE dumpGo = nullptr, dumpDone = nullptr;
    EXCEPTION_POINTERS* dumpEp = nullptr;
    DWORD dumpTid = 0;
    std::wstring dumpPath;                     // built at start: the crash may have broken the heap

    DWORD WINAPI DumpThread(void*)
    {
        WaitForSingleObject(dumpGo, INFINITE);
        HANDLE h = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            struct { DWORD tid; EXCEPTION_POINTERS* ep; BOOL client; } info = { dumpTid, dumpEp, FALSE };
            pDump(GetCurrentProcess(), GetCurrentProcessId(), h, 0x00000000 | 0x00000004 /* Normal | WithHandleData */, &info, nullptr, nullptr);
            CloseHandle(h);
        }
        SetEvent(dumpDone);
        return 0;
    }

    void PrepareDump()   // in the init event (not in DllMain: LoadLibrary there runs under the loader lock)
    {
        if (pDump) return;
        if (HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll"))
            pDump = reinterpret_cast<Dump_t>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
        if (!pDump) return;
        dumpPath = Path(L"NFSU2UltimateFix.dmp");
        dumpGo = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        dumpDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (dumpGo && dumpDone) CreateThreadAutoClose(nullptr, 0, DumpThread, nullptr, 0, nullptr);
        else pDump = nullptr;
    }

    void WriteDump(EXCEPTION_POINTERS* ep)
    {
        if (!pDump) return;
        dumpEp = ep;
        dumpTid = GetCurrentThreadId();
        SetEvent(dumpGo);
        WaitForSingleObject(dumpDone, 20000);
    }

    bool ReadWord(const uintptr_t* p, uintptr_t& v) { __try { v = *p; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }

    // The crash log's module list and names, in fixed buffers: the crash may have broken the heap.
    // Same text as Modules / Where / Narrow give.
    std::wstring crashPath;                    // built at start, like dumpPath
    HMODULE crashMods[1024];
    MODULEINFO crashInfo[1024];
    DWORD crashModCount = 0;
    void CrashModules()
    {
        DWORD need = 0;
        crashModCount = 0;
        if (!EnumProcessModules(GetCurrentProcess(), crashMods, sizeof(crashMods), &need)) return;
        crashModCount = std::min<DWORD>(need / sizeof(HMODULE), 1024);
        for (DWORD i = 0; i < crashModCount; ++i)
            if (!GetModuleInformation(GetCurrentProcess(), crashMods[i], &crashInfo[i], sizeof(MODULEINFO))) crashInfo[i] = {};
    }
    // full path, or only the file name; characters above 127 become '?'
    void CrashModName(DWORD i, char* out, size_t n, bool full)
    {
        wchar_t p[MAX_PATH] = {};
        GetModuleFileNameW(crashMods[i], p, MAX_PATH);
        const wchar_t* s = p;
        if (!full) for (const wchar_t* c = p; *c; ++c) if (*c == L'\\' || *c == L'/') s = c + 1;
        size_t k = 0;
        for (; s[k] && k + 1 < n; ++k) out[k] = s[k] < 128 ? static_cast<char>(s[k]) : '?';
        out[k] = 0;
    }
    const char* CrashWhere(uintptr_t a, char (&b)[160])
    {
        for (DWORD i = 0; i < crashModCount; ++i)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(crashInfo[i].lpBaseOfDll);
            if (a >= base && a < base + crashInfo[i].SizeOfImage)
            {
                char name[MAX_PATH];
                CrashModName(i, name, sizeof(name), false);
                snprintf(b, sizeof(b), "%s+0x%X", name, static_cast<unsigned>(a - base));
                return b;
            }
        }
        snprintf(b, sizeof(b), "0x%08X", static_cast<unsigned>(a));
        return b;
    }
    bool CrashInModule(uintptr_t a)
    {
        for (DWORD i = 0; i < crashModCount; ++i)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(crashInfo[i].lpBaseOfDll);
            if (a >= base && a < base + crashInfo[i].SizeOfImage) return true;
        }
        return false;
    }

    // Hands the crash on to the replaced filters, newest first.
    LONG PassOn(EXCEPTION_POINTERS* ep)
    {
        for (int i = prevCount - 1; i >= 0; --i)
            if (const LONG r = prevFilters[i](ep); r != EXCEPTION_CONTINUE_SEARCH) return r;
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // A plugin that set its filter in between keeps CrashFilter as its own "previous" filter and calls it back.
    // That call returns at once (inside), so the chain cannot loop, and the filter before that plugin is still called.
    LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep)
    {
        static thread_local bool inside = false;
        if (inside) return EXCEPTION_CONTINUE_SEARCH;
        inside = true;
        static volatile LONG once = 0;
        const bool first = InterlockedExchange(&once, 1) == 0 && ep && ep->ExceptionRecord && ep->ContextRecord;
        if (first && bCrashLog && !crashPath.empty())
        {
            CrashModules();
            char wb[160];
            const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
            const CONTEXT& c = *ep->ContextRecord;
            FILE* f = nullptr;
            if (_wfopen_s(&f, crashPath.c_str(), L"w") != 0) f = nullptr;
            if (f)
            {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "NFSU2UltimateFix crash log, %04d-%02d-%02d %02d:%02d:%02d\n\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
                fprintf(f, "Exception 0x%08X (%s) at %s (thread %u)\n", static_cast<unsigned>(r.ExceptionCode), CodeName(r.ExceptionCode),
                        CrashWhere(reinterpret_cast<uintptr_t>(r.ExceptionAddress), wb), static_cast<unsigned>(GetCurrentThreadId()));
                if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
                    fprintf(f, "  %s address 0x%08X\n", r.ExceptionInformation[0] == 0 ? "reading" : r.ExceptionInformation[0] == 1 ? "writing" : "executing",
                            static_cast<unsigned>(r.ExceptionInformation[1]));
                fprintf(f, "\nRegisters\n  EAX %08X  EBX %08X  ECX %08X  EDX %08X\n  ESI %08X  EDI %08X  EBP %08X  ESP %08X\n  EIP %08X  EFLAGS %08X\n",
                        c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp, c.Eip, c.EFlags);
                // Call stack: return addresses on the stack that point into a module. A plain scan, so it may list a few stale ones.
                fprintf(f, "\nCall stack (return addresses found on the stack, newest first)\n  %s\n", CrashWhere(c.Eip, wb));
                const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(c.Esp);
                int listed = 0;
                for (int i = 0; i < 2048 && listed < 40; ++i)
                {
                    uintptr_t v = 0;
                    if (!ReadWord(sp + i, v)) break;
                    if (v > 0x10000 && CrashInModule(v)) { fprintf(f, "  %s\n", CrashWhere(v, wb)); ++listed; }
                }
                fprintf(f, "\nModules\n");
                for (DWORD i = 0; i < crashModCount; ++i)
                {
                    char path[MAX_PATH];
                    CrashModName(i, path, sizeof(path), true);
                    fprintf(f, "  %08X %08X  %s\n", static_cast<unsigned>(reinterpret_cast<uintptr_t>(crashInfo[i].lpBaseOfDll)),
                            static_cast<unsigned>(crashInfo[i].SizeOfImage), path);
                }
                fprintf(f, "\nNFSU2UltimateFix notes\n");
                // try_lock: a crash inside DiagNote on this thread holds the lock already, and waiting would hang the crash
                if (mtx.try_lock())
                {
                    for (const auto& n : notes) fprintf(f, "  %s\n", n.c_str());
                    mtx.unlock();
                }
                else fprintf(f, "  (not readable: the crash happened while a note was being written)\n");
                fclose(f);
            }
        }
        if (first && bCrashDump) WriteDump(ep);   // also with CrashLog = 0
        const LONG r = PassOn(ep);
        inside = false;
        return r;
    }

    // Set at load, at init and on the first frame: the game or another plugin may have put its own filter in between.
    void InstallFilter()
    {
        const LPTOP_LEVEL_EXCEPTION_FILTER old = SetUnhandledExceptionFilter(CrashFilter);
        if (!old || old == CrashFilter) return;
        for (int i = 0; i < prevCount; ++i) if (prevFilters[i] == old) return;
        if (prevCount < static_cast<int>(std::size(prevFilters))) prevFilters[prevCount++] = old;
    }

    // ---------------------------------------------------------------- 5. hang watch ([DIAGNOSTICS] HangWatch)
    // A separate watchdog thread watches a counter that every game frame raises.
    // If it stands still for 3 s while the game window is in front (minimised or in the background the game waits on purpose),
    // the main thread is sampled five times, 300 ms apart: EIP, registers and the return addresses on its stack.
    // The replay / game state is logged too. Output: NFSU2UltimateFix.hang.log, once per hang.
    bool bHangWatch = true;
    volatile LONG frameCounter = 0;
    DWORD mainTid = 0;
    HWND gameWnd = nullptr;

    void HangSample(FILE* f, HANDLE th, const std::vector<Mod>& mods, int n)
    {
        CONTEXT c = {};
        c.ContextFlags = CONTEXT_FULL;
        if (SuspendThread(th) == DWORD(-1)) return;
        const bool ok = GetThreadContext(th, &c) != 0;
        uintptr_t stack[1024] = {};
        int words = 0;
        if (ok)
            for (; words < 1024; ++words)
                if (!ReadWord(reinterpret_cast<const uintptr_t*>(c.Esp) + words, stack[words])) break;
        ResumeThread(th);
        if (!ok) { fprintf(f, "  sample %d: no context\n", n); return; }
        fprintf(f, "\nSample %d: EIP %s\n  EAX %08X  EBX %08X  ECX %08X  EDX %08X  ESI %08X  EDI %08X  EBP %08X  ESP %08X\n  stack:\n",
                n, Where(c.Eip, mods).c_str(), c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp);
        int listed = 0;
        for (int i = 0; i < words && listed < 30; ++i)
            if (stack[i] > 0x10000 && InModule(stack[i], mods)) { fprintf(f, "    +%03X %s\n", i * 4, Where(stack[i], mods).c_str()); ++listed; }
    }

    DWORD WINAPI HangWatchThread(void*)
    {
        LONG last = -1;
        DWORD since = GetTickCount();
        bool reported = false;
        for (;;)
        {
            Sleep(250);
            const LONG now = frameCounter;
            if (now != last) { last = now; since = GetTickCount(); reported = false; continue; }
            if (reported || !mainTid || GetTickCount() - since < 3000) continue;
            if (!gameWnd || GetForegroundWindow() != gameWnd || IsIconic(gameWnd)) { since = GetTickCount(); continue; }   // waiting on purpose
            reported = true;
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, mainTid);
            if (!th) continue;
            const auto mods = Modules();
            if (FILE* f = Open(Path(L"NFSU2UltimateFix.hang.log"), L"a"))
            {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "==== hang %04d-%02d-%02d %02d:%02d:%02d - no frame for 3 s (frame %ld) ====\n", st.wYear, st.wMonth, st.wDay,
                        st.wHour, st.wMinute, st.wSecond, static_cast<long>(now));
                uintptr_t rm = 0, gameFlow = 0;
                ReadWord(reinterpret_cast<const uintptr_t*>(0x8650B8), rm);
                if (Game::pGameFlowState) ReadWord(reinterpret_cast<const uintptr_t*>(Game::pGameFlowState), gameFlow);
                fprintf(f, "GameFlow %u, ReplayManager %08X", static_cast<unsigned>(gameFlow), static_cast<unsigned>(rm));
                if (rm)
                {
                    static const int offs[] = { 0x00, 0x04, 0x14, 0x18, 0x1C, 0x24, 0x80 };
                    for (int o : offs) { uintptr_t v = 0; ReadWord(reinterpret_cast<const uintptr_t*>(rm + o), v); fprintf(f, "  +%02X %08X", o, static_cast<unsigned>(v)); }
                }
                fprintf(f, "\n");
                for (int n = 1; n <= 5; ++n) { HangSample(f, th, mods, n); fflush(f); Sleep(300); }
                fprintf(f, "\n");
                fclose(f);
            }
            CloseHandle(th);
        }
    }

    // ---------------------------------------------------------------- 2. startup log + 4. conflicts
    void Startup()
    {
        const auto mods = Modules();
        // 4. conflicts
        std::wstring self;
        { wchar_t p[MAX_PATH] = {}; HMODULE hm = nullptr;
          GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&Startup), &hm);
          GetModuleFileNameW(hm, p, MAX_PATH); self = LowerW(p); }
        std::string conflicts;
        for (const Mod& m : mods)
        {
            const std::wstring n = LowerW(m.name), p = LowerW(m.path);
            if (p == self) continue;
            if (n.find(L"widescreenfix") != std::wstring::npos)
                conflicts += "\n- " + Narrow(m.name) + ": a WidescreenFix (older or upstream). NFSU2UltimateFix replaces it: remove that file.";
            else if (n == L"nfsu2_shaderloader.asi")
                conflicts += "\n- " + Narrow(m.name) + ": the NFSU2 remaster loader has these fixes built in. Remove NFSU2UltimateFix.asi.";
            else if (n.find(L"eaxsound_deltatimefix") != std::wstring::npos || n.find(L"highfpsaudiofix") != std::wstring::npos)
                conflicts += "\n- " + Narrow(m.name) + ": a separate high-FPS audio fix. NFSU2UltimateFix has one too ([HIGHFPS] HighFPSAudioFix): keep only one of them.";
        }
        if (!conflicts.empty())
        {
            DiagNote("conflicts:%s", conflicts.c_str());
            if (bConflict)
                MessageBoxA(nullptr, ("Another plugin does the same job as NFSU2UltimateFix:" + conflicts +
                    "\n\nRunning both can crash the game or undo fixes. (Turn this warning off with [DIAGNOSTICS] ConflictWarning = 0.)").c_str(),
                    "NFSU2UltimateFix - plugin conflict", MB_ICONWARNING | MB_OK | MB_TOPMOST);
        }
        if (!bStartupLog) return;
        FILE* f = Open(Path(L"NFSU2UltimateFix.log"), L"w");
        if (!f) return;
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(f, "NFSU2UltimateFix startup log, %04d-%02d-%02d %02d:%02d:%02d\n\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        const uint8_t* img = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew);
        wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        WIN32_FILE_ATTRIBUTE_DATA fa = {}; GetFileAttributesExW(exe, GetFileExInfoStandard, &fa);
        fprintf(f, "Game: %s\n  size %u bytes, build stamp 0x%08X, 4 GB patch (LARGE_ADDRESS_AWARE): %s\n", Narrow(exe).c_str(), static_cast<unsigned>(fa.nFileSizeLow),
                static_cast<unsigned>(nt->FileHeader.TimeDateStamp), (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) ? "yes" : "no");
        // The real Windows version comes from KUSER_SHARED_DATA (0x7FFE0000), which is never shimmed.
        // GetVersion / RtlGetVersion report what a compatibility mode pretends (e.g. Windows XP SP3: 5.1 build 2600).
        const volatile uint8_t* kuser = reinterpret_cast<const volatile uint8_t*>(0x7FFE0000);
        const unsigned major = *reinterpret_cast<const volatile uint32_t*>(kuser + 0x26C), minor = *reinterpret_cast<const volatile uint32_t*>(kuser + 0x270);
        const unsigned build = major >= 10 ? *reinterpret_cast<const volatile uint32_t*>(kuser + 0x260) : 0;
        SYSTEM_INFO si = {}; GetNativeSystemInfo(&si);
        fprintf(f, "Windows %u.%u", major, minor);
        if (build) fprintf(f, " build %u", build);
        fprintf(f, ", %u CPU cores (logical)\n", static_cast<unsigned>(si.dwNumberOfProcessors));
        // What the game is told. It differs when a compatibility layer applies, either from the file's properties or from
        // a shim database installed for SPEED2.EXE (AppCompatFlags\Custom; some fix packs install one with WinXPSp2).
        typedef LONG(WINAPI* RtlGetVersion_t)(OSVERSIONINFOW*);
        OSVERSIONINFOW ov = { sizeof(ov) };
        if (auto rgv = reinterpret_cast<RtlGetVersion_t>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) rgv(&ov);
        if (ov.dwMajorVersion != major || ov.dwMinorVersion != minor)
            fprintf(f, "  Windows reports %u.%u build %u to the game: a compatibility layer is active (file properties, or a shim database installed for SPEED2.EXE)\n",
                    static_cast<unsigned>(ov.dwMajorVersion), static_cast<unsigned>(ov.dwMinorVersion), static_cast<unsigned>(ov.dwBuildNumber));
        char layer[512] = {};
        if (GetEnvironmentVariableA("__COMPAT_LAYER", layer, sizeof(layer)) && layer[0])
            fprintf(f, "  Compatibility flags: %s\n", layer);
        if (!iniTakenOver.empty()) fprintf(f, "%s\n", iniTakenOver.c_str());
        fprintf(f, "%s\n\nNFSU2UltimateFix\n", iniUpdate.c_str());
        {
            std::lock_guard<std::mutex> lk(mtx);
            for (const auto& n : notes) fprintf(f, "  %s\n", n.c_str());
        }
        fprintf(f, "\nOther plugins and modules in the game folder\n");
        wchar_t gameDir[MAX_PATH] = {}; wcscpy_s(gameDir, exe);
        if (wchar_t* sl = wcsrchr(gameDir, L'\\')) sl[1] = 0;
        const std::wstring gd = LowerW(gameDir);
        for (const Mod& m : mods)
        {
            const std::wstring p = LowerW(m.path);
            if (p.compare(0, gd.size(), gd) == 0 && p != self && p != LowerW(exe)) fprintf(f, "  %s\n", Narrow(m.path.substr(gd.size())).c_str());
        }
        fprintf(f, "\nLater\n");
        fclose(f);
        logWritten = true;
    }
}

export void DiagNote(const char* fmt, ...)
{
    char b[1024];
    va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
    std::lock_guard<std::mutex> lk(DG::mtx);
    DG::notes.emplace_back(b);
    if (DG::logWritten)
        if (FILE* f = DG::Open(DG::Path(L"NFSU2UltimateFix.log"), L"a")) { fprintf(f, "  %s\n", b); fclose(f); }
}

class Diagnostics
{
public:
    Diagnostics()
    {
        using namespace DG;
        // At DLL load (under the loader lock): only the paths and the crash filter, which needs the two crash settings.
        // Taking over / updating the INI is file work and runs at the start of Init (DiagnosticsIniSetup), before any
        // module reads the INI.
        CIniReader iniReader(WSF_INI);
        dir = iniReader.GetIniPath().parent_path().wstring() + L"\\";
        crashPath = Path(L"NFSU2UltimateFix.crash.log");
        bCrashLog = iniReader.ReadInteger("DIAGNOSTICS", "CrashLog", 0) != 0;
        bCrashDump = iniReader.ReadInteger("DIAGNOSTICS", "CrashDump", 0) != 0;
        if (bCrashLog || bCrashDump) InstallFilter();

        WFP::onInitEvent() += []() { if (DG::bCrashLog || DG::bCrashDump) DG::InstallFilter(); if (DG::bCrashDump) DG::PrepareDump(); };
        // On the first game frame every async init has finished (onGameInitEvent waits for them).
        WFP::onGameProcessEvent() += []()
        {
            InterlockedIncrement(&DG::frameCounter);   // the hang watch's heartbeat (once per game frame)
            static bool done = false;
            if (done) return;
            done = true;
            if (DG::bHangWatch)
            {
                DG::mainTid = GetCurrentThreadId();
                DG::gameWnd = hWnd;
                if (HANDLE t = CreateThread(nullptr, 0, DG::HangWatchThread, nullptr, 0, nullptr)) CloseHandle(t);
            }
            if (DG::bCrashLog || DG::bCrashDump) DG::InstallFilter();   // the game / another plugin may have replaced it
            DG::Startup();
        };
    }
} Diagnostics;

// Start of Init (wsf_main.cpp), before ResolveGameData and the init event: the INI is taken over / brought up to date,
// then the diagnostics settings are read from it. Every other INI reader runs in the init event or later.
export void DiagnosticsIniSetup()
{
    using namespace DG;
    const std::filesystem::path ini = CIniReader(WSF_INI).GetIniPath();
    TakeOverOldIni(ini);
    bUpdateIni = CIniReader(WSF_INI).ReadInteger("DIAGNOSTICS", "UpdateIni", 0) != 0;
    if (bUpdateIni) UpdateIni(ini.wstring());
    CIniReader iniReader(WSF_INI);
    bStartupLog = iniReader.ReadInteger("DIAGNOSTICS", "StartupLog", 0) != 0;
    bCrashLog = iniReader.ReadInteger("DIAGNOSTICS", "CrashLog", 0) != 0;
    bCrashDump = iniReader.ReadInteger("DIAGNOSTICS", "CrashDump", 0) != 0;
    bConflict = iniReader.ReadInteger("DIAGNOSTICS", "ConflictWarning", 1) != 0;
    bHangWatch = iniReader.ReadInteger("DIAGNOSTICS", "HangWatch", 1) != 0;
}

// ---------------------------------------------------------------- INI writer: sets one value, keeps the rest of the line
//  - Section and key are matched without regard to case, like the reader does.
//  - A key missing in the file (an older INI with UpdateIni = 0) is added with the default line's comment,
//    after the last key of its section. A missing section is appended.
//  - Written to a temporary file that then replaces the INI, so a crash while writing cannot leave half a file.
//  - Several values: applied one after the other to the same lines, as single calls would, but read and written once.
namespace DG
{
    void SetLine(std::vector<Line>& u, const char* section, const char* key, const std::string& num)
    {
        const std::string sec = Lower(section), k = Lower(key);

        // The value goes after "key =" up to the comment, which keeps its column while there is room.
        auto setValue = [&](std::string& line)
        {
            const size_t eq = line.find('='), sc = line.find(';', eq);
            const size_t v = line.find_first_not_of(" \t", eq + 1);
            std::string head = (v == std::string::npos || v >= sc) ? line.substr(0, eq + 1) + " " + num : line.substr(0, v) + num;
            if (sc != std::string::npos) head += std::string(head.size() + 1 < sc ? sc - head.size() : 1, ' ') + line.substr(sc);
            line = head;
        };

        int at = -1, found = -1;
        for (int i = 0; i < static_cast<int>(u.size()); ++i)
        {
            if (u[i].section != sec || u[i].key.empty()) continue;
            if (u[i].key == k) found = i;                  // the last copy, as the reader takes it
            else if (found < 0) at = i;
        }
        if (found >= 0) setValue(u[found].text);
        else
        {
            const std::vector<Line> d = Parse(kDefaultIni);
            Line add{ std::string(key) + " =", sec, k };
            std::string header = std::string("[") + section + "]";
            for (const Line& dl : d)
            {
                if (dl.section != sec) continue;
                if (dl.key == "[") header = Trim(dl.text);
                else if (dl.key == k) add.text = dl.text;
            }
            setValue(add.text);
            if (at < 0)
            {
                while (!u.empty() && Trim(u.back().text).empty()) u.pop_back();
                u.push_back({ "", "", "" });
                u.push_back({ header, sec, "[" });
                at = static_cast<int>(u.size()) - 1;
            }
            u.insert(u.begin() + at + 1, add);
        }
    }
}

export void IniSetValues(const std::vector<IniValue>& values)
{
    using namespace DG;
    if (values.empty()) return;
    CIniReader probe(WSF_INI);
    const std::wstring path = probe.GetIniPath().wstring();
    std::string text;
    FILE* f = Open(path, L"rb");
    if (!f) return;
    { char buf[4096]; size_t n; while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n); }
    fclose(f);
    const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::vector<Line> u = Parse(text);
    for (const IniValue& v : values) SetLine(u, v.section.c_str(), v.key.c_str(), v.value);

    std::string out;
    for (size_t i = 0; i < u.size(); ++i) { out += u[i].text; if (i + 1 < u.size()) out += nl; }
    if (!text.empty() && text.back() == '\n' && (out.empty() || out.back() != '\n')) out += nl;
    const std::wstring tmp = path + L".tmp";
    FILE* w = Open(tmp, L"wb");
    if (!w) return;
    const bool ok = fwrite(out.data(), 1, out.size(), w) == out.size();
    if (fclose(w) == 0 && ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
    DeleteFileW(tmp.c_str());
}

export void IniSetString(const char* section, const char* key, const std::string& num) { IniSetValues({ { section, key, num } }); }
export void IniSetInt(const char* section, const char* key, int value) { IniSetString(section, key, std::to_string(value)); }
