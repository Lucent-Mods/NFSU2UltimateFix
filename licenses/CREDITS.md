# Credits

NFSU2UltimateFix stands on other people's work. This folder holds the license of every piece of code that ships in it.

## Built on

| Project | Author | What came from it | License |
|---|---|---|---|
| [WidescreenFixesPack](https://github.com/ThirteenAG/WidescreenFixesPack) | ThirteenAG | The NFSU2 WidescreenFix this mod grew out of: widescreen, HUD and FOV fixes, windowed mode, registry/settings wrapper, the plugin framework | MIT, `WidescreenFixesPack-ThirteenAG.txt` |
| [NFSU-XtendedInput](https://github.com/xan1242/NFSU-XtendedInput) | xan1242 (Lovro Pleše) | The built-in pad and keyboard support and its bindings format | MIT, `NFSU-XtendedInput-xan1242.txt` |
| [NFS_CustomFont](https://github.com/xan1242/NFS_CustomFont) | xan1242 (Lovro Pleše) | Loading fonts from the CustomFonts folder and scaling them to the game's size: the method, the game's call sites and the scale files | MIT, `NFS_CustomFont-xan1242.txt` |
| [NFSU2FixedHoodCam](https://github.com/tnecul/NFSU2FixedHoodCam) | tnecul | The idea and method of the hood camera fixed to the car, and the engine sound centring | CC0 1.0 (public domain) |
| [SMAA](https://www.iryoku.com/smaa/) | Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez | The SMAA anti-aliasing shader and its lookup textures | MIT-style, `SMAA.txt` |

## Libraries

| Library | Author | License |
|---|---|---|
| [safetyhook](https://github.com/cursey/safetyhook) | cursey | Boost Software License 1.0, `safetyhook.txt` |
| [Zydis](https://github.com/zyantific/zydis) | Florian Bernd, Joel Höner | MIT, `Zydis.txt` |
| [injector](https://github.com/thelink2012/injector) | LINK/2012 | zlib, `injector-LINK2012.txt` |
| [Hooking.Patterns](https://github.com/ThirteenAG/Hooking.Patterns) | Bas Timmer (NTAuthority) et al. | MIT, `Hooking.Patterns.txt` |
| [MinHook](https://github.com/TsudaKageyu/minhook) | Tsuda Kageyu | BSD 2-Clause, `MinHook.txt` |
| Hacker Disassembler Engine 32 (part of MinHook) | Vyacheslav Patkov | BSD 2-Clause, `HDE32.txt` |
| IniReader | Sergey P. (ThirteenAG) | MIT, `IniReader.txt` |
| [mINI](https://github.com/pulzed/mINI) | Danijel Durakovic | MIT, `mINI.txt` |
| [ModUtils](https://github.com/CookiePLMonster/ModUtils) | Adrian Zdanowicz (Silent) | MIT, `ModUtils-Silent.txt` |
| utility (from kananlib) | praydog | MIT, `utility-praydog.txt` |

## References

No code was taken from these, but they helped:

- [Bayview Forever](https://github.com/cleone12/nfsug2_bayviewforever) by cleone12: its address notes confirmed the game's cut quad / 5.1 sound path and that the game uses neither DirectSound3D nor EAX. The Audio Mode option here is written from scratch.
- [NFSHDContentSupport](https://github.com/AeroWidescreen/NFSHDContentSupport) by Aero_ (AeroWidescreen): showed which places in the game count in a texture's own pixels and so break with HD texture packs, and the texture names HD packs use for a shared neon and shadow. The HD texture support here is written from scratch.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) by ThirteenAG, which loads this mod. It is not included.
