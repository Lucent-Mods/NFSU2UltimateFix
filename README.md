# NFSU2UltimateFix

A fix and modernisation pack for **Need for Speed: Underground 2** on today's PCs. It started as ThirteenAG's NFSU2 WidescreenFix and grew from there: proper high frame rates, a cleaner picture, native controller support with rumble and the DualSense, and a pile of crash fixes for bugs the game has had since 2004.

It is one `.asi` file. The game files stay untouched.

> Made by **Lucent Mods**. Built on the work of ThirteenAG, xan1242, tnecul and others. See [Credits](#credits).

## What it does

**Picture**
- Widescreen and ultrawide: Hor+ field of view, HUD at the screen edges at any aspect ratio, HUD size and safe zone, three-monitor setups with the HUD on the middle screen.
- One key (U by default) hides the whole race HUD for screenshots and videos.
- SMAA anti-aliasing for the edges the game's MSAA misses (fences, palm trees).
- Real anisotropic filtering, plus brightness and gamma that don't wash out the picture.
- Render scale for window modes: render up to 2x and shrink with a filter for smoother edges.
- Full colour range for the game's videos, and optional MP4 replacements for them.
- Built-in support for HD texture packs: sharp HD fonts, cursor and HUD bars at the right size, optional 16:9 splash screens and one shared neon / shadow texture for all cars.
- Built-in support for HD font packs made for xan1242's NFS_CustomFont (the `CustomFonts` folder). NFS_CustomFont.asi is no longer needed.

**Frame rate**
- A fixed 200 Hz simulation: the car drives the same at 60, 144 or 240 FPS, cutscenes run smooth and uncapped.
- A frame limiter with G-Sync / FreeSync support and even frame pacing.
- Everything that broke above 60 FPS works again: rain, light trails, nitrous trail, menu animations, audio timing.

**Display**
- Exclusive fullscreen, borderless fullscreen, borderless window, window or resizable window, switchable in the game's menu.
- Window modes without lost frames with a frame limit, also with render scale (D3D9Ex flip presentation). Switches itself off with DXVK, RTX Remix or another d3d9.dll.
- Pick the monitor in the menu. Window modes switch at once.

**Controls**
- Built-in Xbox pad and keyboard support with rebinding in the game's own controls page, where X / C clears a binding (based on xan1242's NFSU-XtendedInput).
- Rumble from what the car does: crashes, scrapes, landings, nitrous, spinning and locking wheels on the Xbox impulse triggers.
- **DualSense** (PS5) over USB and Bluetooth: adaptive triggers with a pedal-like resistance, trigger vibration, light bar, PlayStation button names, optional gyro steering.
- **DualShock 4** (PS4) over USB, Bluetooth or the wireless adapter: vibration, light bar, PlayStation button names, optional gyro steering.
- PlayStation or Xbox button icons in the menus, in the style of the console versions, picked by the device you use.

**Camera**
- Hood camera fixed to the car instead of floating behind it (after tnecul's NFSU2FixedHoodCam).
- Dynamic FOV and a subtle camera shake per camera, all adjustable.
- Optional mouse / right-stick free look.

**Sound**
- The game's cut quad and 5.1 output, back in the Audio menu.
- Engine sound from the front in the hood view.

**Stability**
- Fixes for crashes in the memory pools, file streaming, track unloading, device resets, cars without a right mirror and very long mod names.
- Safe saving: a crash while saving keeps the old save, and the last three saves are kept as backups.
- Optional crash and hang logs for support.

Most of it can be set in the game's own menus (Options > Display > Advanced, Options > Controller, Options > Audio). Everything is in `NFSU2UltimateFix.ini`, with a short description next to each option.

## Requirements

- Need for Speed: Underground 2, **version 1.2 (US)** `SPEED2.EXE`. Other versions are not supported.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (`dinput8.dll` in the game folder).
- Windows 10 or 11.

## Install

1. Install the Ultimate ASI Loader.
2. Copy the `scripts` folder from the release into the game folder.
3. Remove any older `NFSUnderground2.WidescreenFix.asi`. If one is still there, the mod warns you at start.

**Recommended:** apply a 4 GB patch (Large Address Aware) to `SPEED2.EXE`. Without it the game can use only 2 GB of memory, which is the usual "out of memory" crash with HD texture or car mods. The mod writes a warning to its log when the patch is missing.

Coming from the old WidescreenFix? Leave your `NFSUnderground2.WidescreenFix.ini` where it is for the first start. NFSU2UltimateFix takes your settings and key bindings over into its own files.

**DualSense / DualShock 4 players:** turn Steam Input off for the game, and close DS4Windows or DualSenseX. Otherwise the controller shows up twice.

## Works with / conflicts

- Runs alongside NFSU2 ExtraOptions.
- Do not use it together with another WidescreenFix or a separate high-FPS audio fix. The mod tells you at start if it finds one.
- If NFSU_XtendedInput.asi, NFSU2FixedHoodCam.asi, NFSU2HDContentSupport.asi or NFS_CustomFont.asi is installed, the matching part of this mod stays off and leaves it to them. NFSU2HDContentSupport and NFS_CustomFont are no longer needed.
- Bayview Forever brings its own surround sound. With it installed, the Audio Mode option here stays at mono / stereo.
- Do not install DSOAL. The game doesn't use EAX, and DSOAL mixes down the 5.1 output.

## Building

Visual Studio 2026 with the C++ desktop workload (toolset v145, latest C++ standard with modules). Open `NFSU2UltimateFix.vcxproj` and build **Release | Win32**. The output is `bin/NFSU2UltimateFix.asi`. The default INI and controls file are in `data/scripts`. The button icons are drawn by `tools/build_button_icons.py` (Python with Pillow, rendered by Microsoft Edge), which writes `ButtonIconsData.h`.

## Credits

This mod would not exist without:

- **ThirteenAG** for the WidescreenFixesPack, the base of this mod, and the Ultimate ASI Loader.
- **xan1242** for NFSU-XtendedInput, which the controller support is built on, and NFS_CustomFont, which the custom font support is built on.
- **tnecul** for NFSU2FixedHoodCam and the idea behind the fixed hood camera.
- **cleone12** for the Bayview Forever notes on the game's cut surround sound.
- **Aero_** for NFSHDContentSupport, which showed where HD texture packs need help.
- The authors of SMAA, safetyhook, Zydis, injector, Hooking.Patterns, MinHook, mINI and ModUtils.

The full list with licenses is in [licenses/CREDITS.md](licenses/CREDITS.md).

## License

MIT, see [LICENSE](LICENSE). Third-party code keeps its own license, see the [licenses](licenses) folder.
