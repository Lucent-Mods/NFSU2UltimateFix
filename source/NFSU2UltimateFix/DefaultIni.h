// The default NFSU2UltimateFix.ini (= dist/scripts/NFSU2UltimateFix.ini). Diagnostics.ixx adds every
// key missing in the user's file from here. Keep both in sync when an option is added.
#pragma once
static const char* kDefaultIni = R"INI([GENERAL]
Language = 
; "English US", "English UK", "French", "German", "Italian", "Spanish", "Swedish", "Danish", "Dutch", "Korean", "Chinese (Traditional)", "English China", "Japanese", "Thai"
SkipIntro = 1                            ; Intro at start: 1 = a button (Enter / Space / A / Start) skips the EA and THX logos | 2 = no intro at all | 0 = it always plays
NoOpticalDriveFix = 1                    ; The game starts without a disc drive. 0 = the game checks for one

[DISPLAY]
WindowedMode = 4                         ; 0 = exclusive fullscreen | 1 = borderless window | 2 = window | 3 = resizable window | 4 = borderless fullscreen. In the game: Options > Display > Advanced (between window modes at once, to or from exclusive fullscreen at the next start)
Monitor = 0                              ; Monitor the game runs on. 0 or 1 = the primary, 2 and up = the others from left to right. In the game: Options > Display > Advanced (shows each monitor by name)
RenderScale = 100                        ; Window modes only: renders larger than the window and shrinks the picture with a filter, for smoother edges. 100 - 200 %, costs GPU time and VRAM. At the next start. In the game: Options > Display > Advanced
FPSLimit = -3                            ; Frame rate limit. 0 = none | -1 = refresh rate | -3 = 3 % below the refresh rate, for G-Sync / FreeSync | 30 - 360 = that many FPS. In the game: Options > Display > Advanced
FramePacing = 1                          ; 0 = low latency (waits before input and simulation) | 1 = smooth (waits just before the picture is shown: even frame times, latency close to 0). In the game: Options > Display > Advanced
VRRCheck = 1                             ; Only with FPSLimit = -3: checks once at start whether G-Sync / FreeSync really runs. If not, the limit goes to the full refresh rate (else a frame would be shown twice now and then). The result is in the log
UncappedLoading = 1                      ; No frame limit on loading screens. The game loads one file per frame, so a limit would only make loading slower
D3D9Ex = 1                               ; Window modes: no lost frames with a frame limit, also with RenderScale. Switches itself off with DXVK, RTX Remix or another d3d9.dll. At the next start

[GRAPHICS]
SMAA = 1                                 ; SMAA 1x Ultra anti-aliasing of the 3D picture (HUD and menus stay sharp). Smooths edges MSAA misses, such as fences and palms. Off while the game's own MSAA is on. In the game: Options > Display > Advanced
AnisotropyLevel = 16                     ; Anisotropic filtering level (2, 4, 8, 16; capped at what the graphics card supports), used when Texture Filtering is Anisotropic. In the game: Options > Display > Customize
Brightness = 100                         ; Picture brightness in percent (50 - 150, 100 = unchanged). In the game: Options > Display > Customize
Gamma = 2.2                              ; Picture gamma, separate from Brightness (1.6 - 2.8, 2.2 = unchanged; lower = brighter mid-tones, higher = darker). In the game: Options > Display > Advanced
FixFOV = 1                               ; Hor+ field of view: the same vertical view at every aspect ratio, wider screens see more to the sides. 0 = the game's 4:3 view stretched
FOVScaling = 1                           ; Correct proportions in the race views (round is round). The game's own projection draws the picture about 9 % too wide; this works out the exact correction. Needs FixFOV. 0 = as before
RainDropletsScale = 0.5                  ; Size of the rain drops on the screen (1.0 = the game's size)
LightTrailBlend = 1                      ; 0 = light trails are added onto the picture (game) | 1 = blended so that they never go brighter than white (no blown-out flares)
GlobalNeon = 0                           ; 1 = every car uses the one neon texture HD_NEON of an HD texture pack instead of its own <car>_NEON. Only with such a pack
GlobalShadowIG = 0                       ; 1 = every car uses the race shadow texture HD_SHADOWIG of an HD texture pack instead of its own. Only with such a pack
GlobalShadowFE = 0                       ; 1 = the same in the menus (garage, shops) with HD_SHADOWFE. Only with such a pack

[HUD]
FixHUD = 1                               ; Places the race HUD at the screen edges at any aspect ratio, as far from its edge as at 4:3. Needed for HUDScale and HUDSafeZone
HudAspectRatioConstraint = Auto          ; Area the HUD uses: Auto (the whole width; on three screens side by side the middle one), a ratio such as 16:9 or 21:9, or a resolution such as 1920x1080
HUDScale = 95                            ; Size of the race HUD in percent (50 - 125), each element around its corner or edge. Menus stay as they are. In the game: Options > Display > Advanced
HUDSafeZone = 0                          ; Moves the race HUD inward from the screen edges, in percent (0 - 10), for TVs. In the game: Options > Display > Advanced
FEScale = 1.00                           ; Size of the menus (1.00 = the game's, 0.92 = as on the Xbox)
AutoFitFE = 0                            ; 1 = shrinks the 16:9 menus to fit screens narrower than 16:9
WidescreenSplash = 0                     ; 1 = full-screen menu pictures (640 x 480) are shown 16:9, for HD splash screen packs. The game's own 4:3 pictures would be stretched
CustomFonts = 1                          ; Loads the fonts in the CustomFonts folder (NFS_CustomFont HD font packs) in place of the game's. NFS_CustomFont.asi is not needed. 0 = off
DisableCutsceneBorders = 1               ; Removes the black bars at the top and bottom in cutscenes
HideCursorInRace = 1                     ; Hides the mouse cursor while racing. The menus keep it
HideHUDKey = U                           ; Key that hides / shows the whole race HUD, for screenshots and videos (as in the controls file: U, VK_HOME, ...). Empty = none
HideHUDButton =                          ; Pad button for the same (XINPUT_GAMEPAD_...), e.g. XINPUT_GAMEPAD_RIGHT_THUMB. Empty = none

[MOVIES]
MP4Movies = 1                            ; 1 = a film with an MP4 file next to it (MOVIES\<name>.mp4, H.264 + AAC) plays that MP4. Films without one play as before. 0 = only the game's own films
VideoColors = 2                          ; 1 = full colour range for the game's films (true black and white, BT.601) | 2 = the same with BT.709 colours | 0 = as the game (grey black)
FMVWidescreenMode = 1                    ; 1 = 16:9 films fill a 16:9 screen (cropped at the sides of the 4:3 frame)
FMVScale = 1.00                          ; Size of the films (1.00 = the game's)
AutoFitFMV = 1                           ; 1 = films fit the screen width. Screens narrower than 16:9 get black bars at the top and bottom
FMVFillWidth = 0                         ; Screens wider than 16:9, with AutoFitFMV = 1: 1 = films fill the whole width (cropped at the top and bottom) | 0 = 16:9 with black bars at the sides

[HIGHFPS]
FixedStep = 1                            ; Runs the simulation at a fixed 200 Hz and blends the cars between steps: driving feels the same at every frame rate, cutscenes run smooth and uncapped. 0 = the game's per-frame simulation
SmoothCutsceneCamera = 1                 ; Blends the cutscene camera between simulation steps (with FixedStep = 1)
HighFPSFixes = 1                         ; Menu and HUD animations, animated textures, garage wheels, dyno and orbit camera and tyre smoke run at their 60 FPS speed at any frame rate
HighFPSAudioFix = 1                      ; Above 66 FPS the game's audio ran slow (stretched gear-shift sounds). 1 = correct speed at any frame rate
HighFPSRainFix = 1                       ; Above about 111 FPS the game drew no rain at all. 1 = rain at any frame rate, moving at its 60 FPS speed
LightTrailFix = 1                        ; Light trails look as at 60 FPS instead of piling up into white blobs at high frame rates
FixNOSTrailLength = 1                    ; Keeps the nitrous trail as long as at 60 FPS

[AUDIO]
PauseRoadNoiseFix = 1                    ; Game bug: in the pause menu the road noise of the right wheels kept playing. 1 = both sides are muted

[CONTROLLER]
NativeInput = 1                          ; Built-in pad and keyboard support (based on NFSU-XtendedInput by xan1242). Bindings: NFSU2UltimateFix.Controls.ini or Options > Controller > Bindings. Off while NFSU_XtendedInput.asi is installed
ButtonIcons = 0                          ; Button names in the menus. 0 = the device used last | 1 = Xbox | 2 = PlayStation | 3 = keyboard | 4 = off. In the game: Options > Controller
LeftStickDeadzone = 10.0                 ; Dead zone of the left stick in percent (0 - 90). In the game: Options > Controller
RightStickDeadzone = 10.0                ; Dead zone of the right stick in percent (0 - 90). In the game: Options > Controller
ShiftThreshold = 75                      ; How far a stick must be pushed to shift, when shifting is on a stick (percent)
StickButtonThreshold = 50                ; How far a stick must be pushed to count as a button press, e.g. in menus (percent)
TriggerButtonThreshold = 12              ; How far a trigger must be pulled to count as a button press (percent)
KeyboardMode = 0                         ; 0 = keys read directly (lowest latency) | 1 = keys read once per frame
ConfineMouse = 0                         ; 1 = keeps the mouse cursor inside the game window
Rumble = 1                               ; Vibration from what the car does: crashes, scrapes, landings, nitrous, spinning and locking wheels (triggers on Xbox One / Series and DualSense; DualShock 4: motors only). In the game: Options > Controller
RumbleStrength = 100                     ; Vibration strength in percent (0 - 200). In the game: Options > Controller
TriggerRumble = 100                      ; Trigger vibration strength in percent (0 - 200). In the game: Options > Controller
DualSense = 1                            ; PS5 controller (DualSense / Edge) and PS4 controller (DualShock 4) over USB or Bluetooth: buttons, vibration, light bar, PlayStation button names, on the DualSense also adaptive triggers. While one is connected the Xbox pad is not read: turn Steam Input off for the game
LightbarColor = 0 200 170                ; DualSense / DualShock 4 light bar colour as red green blue (0 - 255 each). 0 200 170 = the game's turquoise
TriggerResistance = 4                    ; DualSense: resistance of R2 and L2 while driving, firmer towards the end of the travel (0 = off, 1 - 8). Where the triggers vibrate, the vibration takes over. In the game: Options > Controller
GyroSteering = 0                         ; DualSense / DualShock 4: steer by turning the controller like a steering wheel. Only while driving. In the game: Options > Controller
GyroRange = 40                           ; Gyro steering: degrees of tilt for full lock (negative = the other direction)
GyroDeadzone = 2                         ; Gyro steering: degrees of tilt around the middle that do nothing

[CAMERA]
FixedHoodCam = 1                         ; Hood camera: 1 = fixed to the car, no sway | 0 = the game's hood camera that sways with the car
HoodHorizonLock = 0                      ; Fixed hood camera: 1 = the horizon stays level | 0 = the camera rolls with the car
HoodCenterEngine = 1                     ; Hood camera: your engine sounds from the front instead of from behind

[DYNAMICCAMERA]
DynamicFOV = 1                           ; The view widens with speed (per camera below; never in replay TV cameras or cutscenes). In the game: Options > Display > Advanced, per camera under "FOV Settings"
DynamicFOVFullSpeed = 220                ; Speed in km/h at which the widening is complete
DynamicFOVSmoothing = 300                ; How smoothly the view follows the speed, in ms (0 = at once)
ShiftDip = 1                             ; An upshift narrows the view for a moment (where the dynamic FOV is on)
ShiftDipStrength = 3                     ; How much narrower at the bottom of the dip, in percent (0 - 20)
ShiftDipIn = 300                         ; How long the view takes to narrow after the upshift, in ms
ShiftDipRecovery = 900                   ; How long it takes to widen again, in ms
CameraShake = 1                          ; The camera shakes slightly, more with speed (per camera below). In the game: Options > Display > Advanced, per camera under "Camera Shake Settings"
CameraShakeFullSpeed = 220               ; Speed in km/h at which the shake is strongest
CameraShakeFrequency = 10                ; Shake frequency in Hz (1 - 30)
CameraShakeIdle = 0                      ; Shake while standing, in percent of the full shake (0 - 100)
FarFOV = 0                               ; Far: base view in degrees (0 = the game's)
FarDynamicFOV = 1                        ; Far: dynamic FOV on (1) / off (0)
FarDynamicFOVWidening = 50               ; Far: how much wider at full speed, in percent (0 - 60)
FarShake = 1                             ; Far: shake on (1) / off (0)
FarShakeStrength = 150                   ; Far: shake strength in percent (0 - 200)
NearFOV = 0                              ; Near: base view in degrees (0 = the game's)
NearDynamicFOV = 1                       ; Near: dynamic FOV on (1) / off (0)
NearDynamicFOVWidening = 50              ; Near: how much wider at full speed, in percent (0 - 60)
NearShake = 1                            ; Near: shake on (1) / off (0)
NearShakeStrength = 150                  ; Near: shake strength in percent (0 - 200)
BumperFOV = 0                            ; Bumper: base view in degrees (0 = the game's)
BumperDynamicFOV = 1                     ; Bumper: dynamic FOV on (1) / off (0)
BumperDynamicFOVWidening = 25            ; Bumper: how much wider at full speed, in percent (0 - 60)
BumperShake = 0                          ; Bumper: shake on (1) / off (0)
BumperShakeStrength = 160                ; Bumper: shake strength in percent (0 - 200)
HoodFOV = 0                              ; Hood: base view in degrees (0 = the game's)
HoodDynamicFOV = 0                       ; Hood: dynamic FOV on (1) / off (0)
HoodDynamicFOVWidening = 10              ; Hood: how much wider at full speed, in percent (0 - 60)
HoodShake = 1                            ; Hood: shake on (1) / off (0)
HoodShakeStrength = 160                  ; Hood: shake strength in percent (0 - 200)
DriftFOV = 0                             ; Drift camera (the high camera of drift races): base view in degrees (0 = the game's)
DriftDynamicFOV = 1                      ; Drift camera (the high camera of drift races): dynamic FOV on (1) / off (0)
DriftDynamicFOVWidening = 20             ; Drift camera (the high camera of drift races): how much wider at full speed, in percent (0 - 60)
DriftShake = 1                           ; Drift camera (the high camera of drift races): shake on (1) / off (0)
DriftShakeStrength = 160                 ; Drift camera (the high camera of drift races): shake strength in percent (0 - 200)

[MOUSELOOK]
MouseLook = 0                            ; Free look around the car with the mouse or the right stick. 0 = off (the rest of this section then does nothing)
CameraReturnTimeout = 3.0                ; Seconds without input before the camera turns back
CameraReturnSpeed = 2.0                  ; How fast the camera turns back
StickLookSensitivity = 1.0               ; Look speed with the right stick (multiplier)
MouseLookSensitivity = 1.0               ; Look speed with the mouse (multiplier)
InvertLook = 0                           ; 1 = inverts up and down
OnlyAllowHorizontalStickMovement = 0     ; 1 = the right stick only looks left and right (when it also shifts gears)

[SAVES]
SafeSave = 1                             ; The profile is written to a new file first and only then replaces the save, so a crash or power loss while saving keeps the old save
SaveBackups = 3                          ; Older saves kept in "NFSU2 Save Backups\<profile>" next to the save folder (<name>.1 = the newest; 0 = none). To go back: with the game closed, copy one over the profile's file and remove the number
CustomUserFilesDirectoryInGameDir = SAVE ; Folder in the game folder for saves and settings (e.g. SAVE). 0 = the game's folder in Documents
WriteSettingsToFile = 1                  ; Settings go to "settings.ini" in the save folder instead of the registry. CD key and language must then be set in that file

[STABILITY]
PoolLock = 1                             ; Game bug: two threads could change the memory pool list at once (the multi-core crash). 1 = locked
FileGuard = 1                            ; Game bug: crash (0x6F6AF9) after quick shop visits. 1 = the file request list is locked
LAAFix = 1                               ; Only with the 4 GB patch: fixes the places that break with memory above 2 GB
HeapGuard = 1                            ; Game bug: crash while a track unloads (a memory block's neighbour is already gone). 1 = caught
MirrorCrashFix = 1                       ; Game bug: crash on cars without a right mirror part. 1 = the car's matrix is used
ResetGuard = 1                           ; Game bug: crash on the next device reset after a failed one. 1 = caught
NameGuard = 1                            ; Game bug: a mod car or part name of 256 characters or more crashes the menus. 1 = caught

[DIAGNOSTICS]
StartupLog = 0                           ; Writes NFSU2UltimateFix.log next to this file: game version, active fixes, other plugins
CrashLog = 0                             ; On a crash writes NFSU2UltimateFix.crash.log: where it crashed, the module, the call stack
CrashDump = 0                            ; On a crash also writes NFSU2UltimateFix.dmp (a minidump for developers, a few MB)
HangWatch = 1                            ; If the game freezes for 3 s while in front, writes NFSU2UltimateFix.hang.log (for support)
ConflictWarning = 1                      ; Warns once at start when another plugin does the same job (e.g. an older WidescreenFix)
UpdateIni = 0                            ; Adds options missing in this file (after an update) with their defaults. Your values stay
FrameStats = 0                           ; For support: in a race NFSU2UltimateFix.frames.log gets a line per second (fps, 1 % / 0.1 % lows) and a line per frame (frame time, waits, steps, car blend). The file grows fast
)INI";
