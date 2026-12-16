# The Amazing Spider-Man Reborn

The Amazing Spider-Man (2012) on modern PCs. Now with 4K and ultrawide, 120 fps and beyond at the right game speed, a FOV slider up to 120, render scale, TAA, sharper shadows, lots of post-processing, two new tabs of video and graphics settings inside the game's own Settings menu, support for almost every controller, smooth cutscenes, and Vulkan through DXVK.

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

On the first start the mod does two one-time jobs on its own, then the game starts normally:

- **The 4GB patch:** `Game.exe` gets the "large address aware" flag so the 32-bit game can use 4 GB of memory
  (fewer random crashes, and needed at 4K). The original is kept as `Game.exe.4gb-backup`.
- **The Settings menu tabs:** the new tabs' data goes into `Data\Common.pkz`. Only its first 0.5 MB changes;
  those original bytes are kept in `ASMReborn\backup`.

Both can be turned off in the mod's menu (Fixes tab).

To uninstall: in the mod's menu, Fixes tab, turn off "VIDEO and GRAPHICS tabs in the game's Settings menu", quit,
and start the game once (`Common.pkz` is put back exactly as it was). Then delete `d3d9.dll` and the `ASMReborn`
folder. Optionally delete `Game.exe` and rename `Game.exe.4gb-backup` to `Game.exe`.


Features
-------

- **Vulkan (DXVK):** on by default, with a switch back to DirectX 9. Fixes the game's poor performance on AMD cards.
- **Resolution and view:** 4K, ultrawide and every other mode your screen offers, with the right aspect ratio. On
  ultrawide, menus, text, the HUD, loading screens and videos keep their 16:9 shape instead of being stretched.
  Fullscreen at any refresh rate, borderless window or windowed.
- **Frame rate:** the 60 fps cap is gone (30 to 500 fps, or your refresh rate). The engine is given the real frame
  time and its physics steps once per frame, so the game speed stays right; checked by recording the opening Oscorp
  sequence at 60 and 120 fps.
- **Field of view:** 50 to 120 degrees, applied instantly. Cutscene FOV lock (on by default) keeps the game's own
  framing in story cutscenes.
- **Render scale:** 50 to 200%.
- **Smooth cutscenes and lip sync:** cutscenes took their timing from the soundtrack in uneven whole-millisecond steps
  and stood still for a frame now and then; they now move evenly. The sound engine reports what it has mixed, which
  reaches the speakers about 0.1 s later, so faces ran ahead of their voices: cutscenes are now held 100 ms behind
  the soundtrack, adjustable with the Lip sync setting.
- **TAA:** smooths the jagged and shimmering edges FXAA leaves, follows moving characters without trails, with TAA
  sharpness and TAA strength (Normal, Strong, Very strong) settings.
- **Shadows:** shadow resolution up to 8192 for every light's own shadow (the shadow map is twice that each way, as each
  light has a quarter of it). Sharp character shadows: every shadowed light uses its whole part of the shadow map (the
  game used a quarter or half of it for most lights), so shadows cast onto characters have 2 to 4 times the detail. Shadow smoothing: anti-aliased shadow edges with TAA. The shadow bias follows the resolution, so
  faces and clothes don't shadow themselves, and walls still block the light behind them.
- **Graphics options in the game's own menu:** every launcher option, the presets, and beyond: 16x texture filtering,
  sharper level of detail, a lens flare switch (the streak lines and star flares on lights). Depth of field off now
  really is off, and bloom, depth of field and heat haze switch instantly.
- **Post-processing:** looks (Clean, Vivid, Cinematic, Comic Book, Noir, Golden Hour, Night City), FXAA,
  bloom, exposure, color controls, tone curves, vignette and chromatic aberration (each with an on/off switch), film
  grain, with a before/after split view.
- **Controllers:** Xbox, DualShock 4, DualSense, Switch Pro and most other pads (layouts from SDL_GameControllerDB, and
  the usual DirectInput layout for any pad in no list), with camera speed per axis, response curve, deadzones, invert,
  vibration strength and a Nintendo-style A/B swap. The Settings menu, new tabs included,
  works with a controller. Fixed: non-Xbox pads froze the game on a black screen at start.
- **Fixes from PCGamingWiki and elsewhere:** start-up movies skipped (option), video memory reported correctly for
  modern cards, a short clean display mode list (fixes start-up crashes and the 800x600 fallback), no "safe mode"
  after an unclean exit, an option to keep the game on fewer CPU threads, the launcher no longer needed.


Where the options are
-------

Settings (main menu or pause menu), or F1 / Back + Start for the mod's own menu.

| Tab | Options |
| --- | --- |
| VIDEO | Resolution, render scale, display mode, VSync, frame rate, field of view, cutscene FOV lock, lip sync, anti-aliasing (Off, FXAA, TAA), TAA sharpness, TAA strength, motion blur, depth of field, bloom, vignette, chromatic aberration |
| GRAPHICS | Quality preset, texture filtering, shadow quality, shadow resolution, character shadows, shadow smoothing, ambient occlusion, light shafts, god rays, particles, level of detail, city life density, heat haze, halo glow, lens flare |
| F1 menu | All of the above, plus post-processing, controller settings and fixes |

The tabs are in all six of the game's languages, and work with a controller, the keyboard and the mouse (point at a
tab's title, then at its rows: no click needed).


Building
-------

See [source/BUILDING.txt](source/BUILDING.txt). In short, with MinGW-w64 (`i686-w64-mingw32-g++`):

```
cd source
./get-deps.sh
./build.sh
```

It writes `out/d3d9.dll` and `out/4GB-Patch.exe`. The data for the Settings tabs is made from the game's own
`Data/Common.pkz` with `tools/menu_data/build_patch.py`.


Credits
-------

- [DXVK](https://github.com/doitsujin/dxvk) (zlib licence), [Dear ImGui](https://github.com/ocornut/imgui) (MIT),
  [SDL2](https://www.libsdl.org/) (zlib licence) and [MinHook](https://github.com/TsudaKageyu/minhook)
  (BSD 2-clause), and the controller layouts of [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB)
  (zlib licence). Their licences are in `ASMReborn/licenses`.
- PCGamingWiki, for the list of the game's issues.

The Amazing Spider-Man Reborn is released under the MIT licence. The Amazing Spider-Man is © Activision and Marvel.
