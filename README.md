# The Amazing Spider-Man Reborn

The Amazing Spider-Man (2012) on modern PCs. Now with 4K and ultrawide, 120 fps and beyond at the right game speed, a FOV slider up to 120, render scale, SMAA, Temporal SMAA and TAA anti-aliasing, saving where you stand, camera options, sharper shadows, up to four times the detail distance, lots of post-processing, new tabs of video, graphics and controller settings inside the game's own Settings menu, support for almost every controller with button prompts to match and buttons you can rearrange, smooth cutscenes, and Vulkan through DXVK.

> [!WARNING]
> Claude Opus 5.5 was used to do a lot of this work.
>
> I just provide files and give it the vision.

The Amazing Spider-Man Reborn is `d3d9.dll`, which sits next to the game, plus the `ASMReborn` folder (DXVK for
Vulkan, the data for the new Settings tabs, the 4GB patcher and the readme). It runs the game at any frame rate
without speeding it up, fixes the issues listed on PCGamingWiki, and puts every setting in the game: press F1, or
Back + Start on a controller.


Installation
-------

1. Download the zip from the latest release on the [Releases](../../releases).
2. Copy `d3d9.dll` and the `ASMReborn` folder to the game directory next to `Game.exe`.
3. Start `Game.exe` (starting `ASMLauncher.exe` or the game from Steam also works: the old launcher is skipped).

On the first start the mod does these one-time jobs on its own, then the game starts normally:

- **The 4GB patch:** `Game.exe` gets the "large address aware" flag so the 32-bit game can use 4 GB of memory
  (fewer random crashes, and needed at 4K). The original is kept as `Game.exe.4gb-backup`.
- **The Settings menu tabs:** the new tabs' data goes into `Data\Common.pkz`. Only its first 0.5 MB changes;
  those original bytes are kept in `ASMReborn\backup`.
- **The pause menu's QUIT GAME row:** its data goes into `Data\BaseGameplay.pkz`. Only its first 2.6 MB changes (the
  rest of the 55 MB package is untouched); those original bytes are kept in `ASMReborn\backup` too.

These can be turned off in the mod's menu (Fixes tab).

To uninstall: in the mod's menu, Fixes tab, turn off "VIDEO, GRAPHICS and CONTROLLER tabs in the game's Settings menu", quit,
and start the game once (`Common.pkz` and `BaseGameplay.pkz` are put back exactly as they were). Then delete `d3d9.dll` and the `ASMReborn`
folder. Optionally delete `Game.exe` and rename `Game.exe.4gb-backup` to `Game.exe`.


Linux and Steam Deck
-------

The Amazing Spider-Man Reborn runs on Linux and the Steam Deck through Proton (Steam's Windows compatibility layer),
with the same files as on Windows.

> [!NOTE]
> These steps haven't been tested on Linux or a Steam Deck yet. If something doesn't work, open an
> [issue](../../issues) and attach `ASMReborn/ASMReborn.log`.

1. Install The Amazing Spider-Man in Steam (it is no longer sold, but it still installs if you own it). On a Steam
   Deck, do steps 2 and 3 in Desktop Mode (Steam button > Power > Switch to Desktop).
2. Open the game folder: in Steam, right-click The Amazing Spider-Man > Manage > Browse local files. It is the folder
   with `Game.exe` in it.
3. Download the zip from the latest release on the [Releases](../../releases) and copy `d3d9.dll` and the `ASMReborn`
   folder next to `Game.exe`.
4. In Steam, open the game's Properties > General > Launch Options and put in:
   ```
   WINEDLLOVERRIDES="d3d9=n,b" bash -c 'exec "${@/ASMLauncher.exe/Game.exe}"' -- %command%
   ```
   The first part makes Proton load the mod's `d3d9.dll` instead of its own. The rest starts `Game.exe` straight away,
   where Steam would start the old launcher (`ASMLauncher.exe`).
5. Start the game. On the first start the mod does its two one-time jobs (the 4GB patch and the Settings tabs) and
   restarts the game, as on Windows. On a Linux PC, if Steam doesn't offer Play: Properties > Compatibility > Force
   the use of a specific Steam Play compatibility tool, then pick Proton Experimental or the newest Proton.

To uninstall, do the same as on Windows and clear the launch options.

**On a Steam Deck**

- **The mod's menu:** View + Menu (Back + Start) opens it, so no keyboard is needed.
- **VIDEO tab:** Resolution 1280x800 and a frame rate of 60 (90 on a Steam Deck OLED). FXAA or anti-aliasing off costs less
  than the default TAA, and a Render Scale below 100% gives more frame rate. **GRAPHICS tab:** Shadow Resolution on Automatic rather than 8192.
- The Deck's controls reach the game as an Xbox pad, so the prompts are Xbox buttons, which match the Deck's A, B, X
  and Y.

**Notes for Linux**

- **Vulkan (DXVK):** Proton already draws Direct3D 9 with its own DXVK, so the game runs on Vulkan either way: set to
  Vulkan it uses the mod's DXVK from `ASMReborn/dxvk`, set to DirectX 9 it uses Proton's.
- **Anti-aliasing and post-processing** (SMAA, FXAA, Temporal SMAA, TAA and the looks) are compiled while the game runs, with the shader
  compiler Proton provides. If the F1 menu says *Post-processing error: Shader compile failed*, install Microsoft's
  compiler into the game's Proton prefix with [Protontricks](https://github.com/Matoking/protontricks):
  ```
  protontricks 212580 d3dcompiler_47
  ```
  On a Steam Deck, Protontricks is in the Discover store and runs as
  `flatpak run com.github.Matoking.protontricks 212580 d3dcompiler_47`.


Features
-------

- **Vulkan (DXVK):** on by default, with a switch back to DirectX 9 (and DirectX 9 on its own when there is no Vulkan
  driver). Fixes the game's poor performance on AMD cards. The mod also puts the city's real sky back, which DXVK 3.x
  buries under grey fog.
- **Detail distance:** buildings, cars, trees, people and street furniture keep their full models up to four times as
  far away. Auto (the default) goes as far as your PC has time for. The game's lists of what is in view have room for
  32,768 objects instead of 288, which it could overrun and crash.
- **Resolution and view:** 4K, ultrawide and every other mode your screen offers, with the right aspect ratio. On
  ultrawide, menus, text, loading screens and videos keep their 16:9 shape instead of being stretched, the HUD's side
  pieces sit at the screen's edges (HUD AT SCREEN EDGES switch, on by default), and the Web Rush view (inside
  Spider-Man's mask), the red tint when he is hit and the city behind the open phone fill the screen. Aspect ratio
  setting in the game's VIDEO tab (Auto, 5:4, 4:3, 16:10, 16:9, 21:9, 32:9). Fullscreen at any refresh rate,
  borderless window or windowed.
- **Frame rate:** the 60 fps cap is gone (30 to 500 fps, or your refresh rate). The engine is given the real frame
  time, and its physics and its game logic (Spider-Man, the web swing, the camera) step once per frame instead of in
  fixed 1/60 s steps, so movement is smooth at 120 fps and above and the game speed stays right; checked by recording
  the opening Oscorp sequence at 60 and 120 fps, swinging through the city, and a jump and a run at 30, 60, 120, 144 and
  240 fps.
- **Field of view:** 50 to 120 degrees, applied instantly, also after going back to the main menu. Cutscene FOV lock
  (on by default) keeps the game's own framing in story cutscenes.
- **Camera:** auto-centering (the camera turning back behind Spider-Man as he runs) Off, Slow (half the game's speed,
  the default) or Normal; auto-centering in fights on or off; and Zoom in when standing off keeps the camera at the
  walking and running distance when Spider-Man stands still. Auto-centering and the standing zoom apply at once, also
  when changed in the pause menu.
- **Render scale:** 50 to 200% (8K on a 4K screen).
- **Smooth cutscenes and lip sync:** cutscenes took their timing from the soundtrack in uneven whole-millisecond steps
  and stood still for a frame now and then; they now move evenly. The sound engine reports what it has mixed, which
  reaches the speakers later, so faces ran ahead of their voices: cutscenes are now held behind the soundtrack, 10 ms
  by default (the sound 10 ms ahead), adjustable with the Lip sync setting from -60 to 200 ms.
- **Anti-aliasing:** TAA (the default, below), Temporal SMAA, SMAA (Low, Medium, High, Ultra), FXAA Ultra or FXAA, drawn after the game's
  effects and before the HUD, so edges lose their stair-steps while textures, text and icons stay sharp. SMAA Ultra can
  be paired with 2x or 4x supersampling (render scale 140% or 200%). FXAA Ultra is FXAA's full algorithm set stricter
  than its best preset (lower edge threshold, a 16-step search that follows an edge about 43 pixels each way), then
  contrast-adaptive sharpening everywhere but on the edges it smoothed, so long, nearly flat edges lose their steps and
  textures stay crisp.
- **Temporal SMAA:** SMAA Ultra on two pictures half a pixel apart, each pixel blended with the frame before where that
  is still the same thing (SMAA T2x, reprojected with the scene's depth and the camera's motion), then textures
  sharpened back. Smoother long edges than SMAA Ultra, no trail behind moving characters, about 2.5 ms a frame more
  than SMAA Ultra at 7680x4320.
- **TAA with TAA sharpness:** sixteen sub-pixel offsets, depth reprojection, a colour box around each pixel, a 16-bit
  history that counts the frames each pixel has gathered, and characters marked each frame so they keep their detail
  and leave no trail. Where a pixel has no history yet, SMAA smooths it (SMAA IN TAA). Against a reference of 64 samples
  per pixel it measured 41.9 dB (SMAA Ultra 37.3, no anti-aliasing 34.9) with all of its fine detail, for 0.9 ms of the
  graphics card's time at 4K. Both temporal modes shift the world's draws
  at the Direct3D level (Game.exe is not changed); their shaders are made once in the background and kept in
  `ASMReborn/cache`.
- **LOAD GAME and copies of the autosave:** the main menu reads CONTINUE, LOAD GAME, NEW GAME, SETTINGS, MISC, QUIT
  GAME (EXTRAS and CHALLENGES are under MISC). The mod keeps a copy of the game's save each time it saves: the current
  autosave and the two before it, in `ASMReborn/saves`. LOAD GAME lists them under CURRENT AUTOSAVE and PREVIOUS
  AUTOSAVES with the date and time of each, asks with the game's own YES / NO box, and plays from the one you choose, so
  you can go back if something goes wrong. In the game's own menus and six languages.
- **QUIT GAME in the pause menu:** below QUIT TO MAIN MENU, as in the main menu, with the game's own "Do you want to
  quit?" box. Keys, controller and mouse, in the game's six languages.
- **Shadows:** the sun's shadows stay sharp down the street (Shadow distance: the shadow map is shared out evenly, and
  Ultra reaches 1.6 times as far). Shadow resolution up to 8192 for every light's own shadow (the shadow map is twice that each way, as each
  light has a quarter of it). Sharp character shadows: every shadowed light uses its whole part of the shadow map (the
  game used a quarter or half of it for most lights), so shadows cast onto characters have 2 to 4 times the detail. The shadow bias follows the resolution, so
  faces and clothes don't shadow themselves (characters get the bias the game was tuned for, the level keeps its own), and walls still block the light behind them and at their foot. Lamps no longer leak a thin line
  of light past the edge of a door frame (the BIOLAB doors in Oscorp), and the BioDome lab's light no longer shines
  through the walls into the corridors around the lab (with the robot's shadow moving in it).
- **Graphics options in the game's own menu:** every launcher option, the presets, and beyond: 16x texture filtering,
  sharper textures in the distance, a lens flare switch (the streak lines and star flares on lights). Depth of field off and god
  rays off now really are off (and their passes are not drawn at all), and bloom, depth of field, god rays and heat haze
  switch instantly. Film grain, color grading, fog, light shafts and camera shake each have an off switch too.
- **Post-processing:** looks (Clean, Vivid, Cinematic, Comic Book, Noir, Golden Hour, Night City),
  bloom, exposure, color controls, tone curves, vignette and chromatic aberration (each with an on/off switch), film
  grain, with a before/after split view.
- **Controllers:** Xbox, DualShock 4, DualSense, Switch Pro and most other pads (layouts from SDL_GameControllerDB, and
  the usual DirectInput layout for any pad in no list), with camera speed per axis, response curve, deadzones, invert,
  vibration strength and a Nintendo-style A/B swap, all in the game's CONTROLLER tab. Read with SDL 3. The Settings
  menu, new tabs included, works with a controller. Fixed: non-Xbox pads froze the game on a black screen at start.
- **Button prompts that match the pad:** PlayStation (Cross, Circle, Square, Triangle, L1/R1, L2/R2, touchpad,
  Options) and Nintendo (B, A, Y, X, L/R, ZL/ZR, -, +) prompts with those pads, changing the moment a pad is plugged in
  or used, in menus, loading screens and play.
- **Rearrange the buttons:** the CONTROLLER tab gives any of A, B, X, Y, LB, RB, LT, RT and Back another job (Jump,
  Attack, Web-Shoot / Web-Grab, Dodge / Interact, Web-Swing, Web-Rush, Web-Retreat, Photo mode, Cell phone). The jobs
  swap, so every job keeps a button, and the prompts show the button that does each job now. Keyboard and mouse keys
  are changed in the game itself: Settings > CONTROLS > CONTROLS SCHEME, then Q / E for the KEYBOARD/MOUSE page.
- **Fixes from PCGamingWiki and elsewhere:** start-up movies skipped (option), video memory reported correctly for
  modern cards, a short clean display mode list (fixes start-up crashes and the 800x600 fallback), no "safe mode"
  after an unclean exit, an option to keep the game on fewer CPU threads, the launcher no longer needed.


Where the options are
-------

Settings (main menu or pause menu), or F1 / Back + Start for the mod's own menu.

| Tab | Options |
| --- | --- |
| VIDEO | Resolution, aspect ratio, render scale, display mode, VSync, frame rate, field of view, cutscene FOV lock, camera auto-center (Off, Slow, Normal), auto-center in fights, zoom in when standing, camera shake, lip sync, anti-aliasing (Off, FXAA, FXAA Ultra, SMAA Low to Ultra, Temporal SMAA, TAA, SMAA + SSAA 2x or 4x), TAA sharpness, SMAA in TAA, motion blur, depth of field, bloom, vignette, chromatic aberration |
| GRAPHICS | Quality preset, texture filtering, shadow quality, shadow resolution, character shadows, ambient occlusion, light shafts, god rays, particles, detail distance, shadow distance, texture sharpness, city life density, heat haze, halo glow, lens flare, film grain, color grading, fog, Web Rush overlay, HUD at screen edges |
| CONTROLS (the game's own) | Controls scheme: the keyboard and mouse keys (Q / E for the KEYBOARD/MOUSE page), camera sensitivity, inversion, vibration |
| CONTROLLER (below CONTROLS) | The button for each of Jump, Attack, Web-Shoot / Web-Grab, Dodge / Interact, Web-Swing, Web-Rush, Web-Retreat, Photo mode and Cell phone; camera speed, invert camera, stick response, stick deadzones, vibration, Nintendo A / B swap |
| F1 menu | All of the above, plus post-processing, controller settings and fixes |

The tabs are in all six of the game's languages, and work with a controller, the keyboard and the mouse (point at a
tab's title, then at its rows: no click needed).


Building
-------

See [source/BUILDING.txt](source/BUILDING.txt). In short, with MinGW-w64 (`i686-w64-mingw32-g++`) and CMake (for SDL 3):

```
cd source
./get-deps.sh
./build.sh
```

It writes `out/d3d9.dll` and `out/4GB-Patch.exe`. The data for the Settings tabs is made from the game's own
`Data/Common.pkz` with `tools/menu_data/build_patch.py`, and the pause menu's QUIT GAME row from `Data/BaseGameplay.pkz`
with `tools/menu_data/build_gameplay_patch.py`.


Credits
-------

- [DXVK](https://github.com/doitsujin/dxvk) (zlib licence), [Dear ImGui](https://github.com/ocornut/imgui) (MIT),
  [SDL 3](https://www.libsdl.org/) (zlib licence), [MinHook](https://github.com/TsudaKageyu/minhook)
  (BSD 2-clause), [SMAA](https://github.com/iryoku/smaa) (MIT) and the sharpening of
  [FidelityFX CAS](https://github.com/GPUOpen-Effects/FidelityFX-CAS) (MIT), and the controller layouts of
  [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) (zlib licence). Their licences are in
  `ASMReborn/licenses`.
- PCGamingWiki, for the list of the game's issues.

The Amazing Spider-Man Reborn is released under the MIT licence. The Amazing Spider-Man is © Activision and Marvel.
