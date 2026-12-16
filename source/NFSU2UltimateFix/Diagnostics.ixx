module;

#include <stdafx.h>
#include <string>
#include <vector>
#include <mutex>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#include "DefaultIni.h"

export module Diagnostics;

import ComVars;

export void DiagNote(const char* fmt, ...);
export void IniSetString(const char* section, const char* key, const std::string& num);   // used by the menus: writes one INI value
export void IniSetInt(const char* section, const char* key, int value);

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
    LPTOP_LEVEL_EXCEPTION_FILTER prevFilter = nullptr;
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
            if (t.size() > 1 && t.front() == '[' && t.back() == ']') { sec = Lower(t.substr(1, t.size() - 2)); l.section = sec; l.key = "["; }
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

    LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep)
    {
        static volatile LONG once = 0;
        if (InterlockedExchange(&once, 1) != 0 || !ep || !ep->ExceptionRecord || !ep->ContextRecord)
            return prevFilter ? prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
        if (bCrashLog)
        {
            const auto mods = Modules();
            const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
            const CONTEXT& c = *ep->ContextRecord;
            FILE* f = Open(Path(L"NFSU2UltimateFix.crash.log"), L"w");
            if (f)
            {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "NFSU2UltimateFix crash log, %04d-%02d-%02d %02d:%02d:%02d\n\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
                fprintf(f, "Exception 0x%08X (%s) at %s (thread %u)\n", static_cast<unsigned>(r.ExceptionCode), CodeName(r.ExceptionCode),
                        Where(reinterpret_cast<uintptr_t>(r.ExceptionAddress), mods).c_str(), static_cast<unsigned>(GetCurrentThreadId()));
                if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
                    fprintf(f, "  %s address 0x%08X\n", r.ExceptionInformation[0] == 0 ? "reading" : r.ExceptionInformation[0] == 1 ? "writing" : "executing",
                            static_cast<unsigned>(r.ExceptionInformation[1]));
                fprintf(f, "\nRegisters\n  EAX %08X  EBX %08X  ECX %08X  EDX %08X\n  ESI %08X  EDI %08X  EBP %08X  ESP %08X\n  EIP %08X  EFLAGS %08X\n",
                        c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp, c.Eip, c.EFlags);
                // Call stack: return addresses on the stack that point into a module. A plain scan, so it may list a few stale ones.
                fprintf(f, "\nCall stack (return addresses found on the stack, newest first)\n  %s\n", Where(c.Eip, mods).c_str());
                const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(c.Esp);
                int listed = 0;
                for (int i = 0; i < 2048 && listed < 40; ++i)
                {
                    uintptr_t v = 0;
                    if (!ReadWord(sp + i, v)) break;
                    if (v > 0x10000 && InModule(v, mods)) { fprintf(f, "  %s\n", Where(v, mods).c_str()); ++listed; }
                }
                fprintf(f, "\nModules\n");
                for (const Mod& m : mods) fprintf(f, "  %08X %08X  %s\n", static_cast<unsigned>(m.base), static_cast<unsigned>(m.size), Narrow(m.path).c_str());
                std::lock_guard<std::mutex> lk(mtx);
                fprintf(f, "\nNFSU2UltimateFix notes\n");
                for (const auto& n : notes) fprintf(f, "  %s\n", n.c_str());
                fclose(f);
            }
        }
        if (bCrashDump) WriteDump(ep);   // also with CrashLog = 0
        return prevFilter ? prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
    }

    void InstallFilter()
    {
        LPTOP_LEVEL_EXCEPTION_FILTER old = SetUnhandledExceptionFilter(CrashFilter);
        if (old != CrashFilter) prevFilter = old;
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
                ReadWord(reinterpret_cast<const uintptr_t*>(0x8654A4), gameFlow);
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
        // At DLL load: find the INI path (as CIniReader builds it) and update the file before any module reads it.
        CIniReader probe(WSF_INI);
        const std::filesystem::path ini = probe.GetIniPath();
        dir = ini.parent_path().wstring() + L"\\";
        TakeOverOldIni(ini);
        {
            CIniReader iniReader(WSF_INI);
            bUpdateIni = iniReader.ReadInteger("DIAGNOSTICS", "UpdateIni", 0) != 0;
        }
        if (bUpdateIni) UpdateIni(ini.wstring());
        CIniReader iniReader(WSF_INI);
        bStartupLog = iniReader.ReadInteger("DIAGNOSTICS", "StartupLog", 0) != 0;
        bCrashLog = iniReader.ReadInteger("DIAGNOSTICS", "CrashLog", 0) != 0;
        bCrashDump = iniReader.ReadInteger("DIAGNOSTICS", "CrashDump", 0) != 0;
        bConflict = iniReader.ReadInteger("DIAGNOSTICS", "ConflictWarning", 1) != 0;
        bHangWatch = iniReader.ReadInteger("DIAGNOSTICS", "HangWatch", 1) != 0;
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
                DG::gameWnd = *reinterpret_cast<HWND*>(0x870990);
                if (HANDLE t = CreateThread(nullptr, 0, DG::HangWatchThread, nullptr, 0, nullptr)) CloseHandle(t);
            }
            if (DG::bCrashLog || DG::bCrashDump) DG::InstallFilter();   // the game / another plugin may have replaced it
            DG::Startup();
        };
    }
} Diagnostics;

// ---------------------------------------------------------------- INI writer: replaces one value, keeps the rest of the line
export void IniSetString(const char* section, const char* key, const std::string& num)
{
    CIniReader probe(WSF_INI);
    const std::filesystem::path path = probe.GetIniPath();
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::stringstream ss; ss << in.rdbuf(); in.close();
    std::string text = ss.str();
    const std::string head = std::string("[") + section + "]";
    size_t pos = text.find(head);
    if (pos == std::string::npos) return;
    const size_t end = text.find("\n[", pos + head.size());
    for (size_t line = text.find('\n', pos); line != std::string::npos && line < end; line = text.find('\n', line + 1))
    {
        size_t k = line + 1;
        while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
        if (text.compare(k, strlen(key), key) != 0) continue;
        size_t eq = k + strlen(key);
        while (eq < text.size() && (text[eq] == ' ' || text[eq] == '\t')) ++eq;
        if (eq >= text.size() || text[eq] != '=') continue;
        size_t v = eq + 1;
        while (v < text.size() && text[v] == ' ') ++v;
        size_t ve = v;
        while (ve < text.size() && text[ve] != ' ' && text[ve] != '\t' && text[ve] != ';' && text[ve] != '\r' && text[ve] != '\n') ++ve;
        // Keep the comment's column: pad if the value got shorter, drop spaces if it got longer.
        size_t pad = ve;
        while (pad < text.size() && text[pad] == ' ') ++pad;
        const size_t spaces = pad - ve;
        const size_t oldLen = ve - v;
        std::string repl = num;
        if (text[pad] == ';') repl += std::string(std::max<ptrdiff_t>(1, ptrdiff_t(spaces + oldLen) - ptrdiff_t(num.size())), ' ');
        text.replace(v, pad - v, repl);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        return;
    }
}

export void IniSetInt(const char* section, const char* key, int value) { IniSetString(section, key, std::to_string(value)); }
