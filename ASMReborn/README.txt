Amazing Spider-Man Reborn 1.15
==============================

Modern PC fixes and options for The Amazing Spider-Man (2012, Beenox).

All settings are in the game: press F1, or Back + Start on a controller
(Share + Options on PlayStation). The menu works with a controller,
keyboard or mouse. The video and graphics settings are also in the game's
own Settings menu, in new tabs (CONTROLLER, VIDEO and GRAPHICS), in all six
of the game's languages.


NEW IN 1.15
-----------
Picture
- The real sky is back. With Vulkan (the default) the city's fog lay over
  the whole sky as well: the clouds and the sunset were hidden behind flat
  grey. The game's fog shader leaves the sky out with "if not (fog on the
  sky)", and DXVK 3.x reads that without the "not". The mod now hands DXVK
  the same shader written another way. DirectX 9 always had it right.
- DETAIL DISTANCE (GRAPHICS tab): how far away buildings, cars, trees,
  people and street furniture keep their full models. ORIGINAL, AUTO, 150%,
  200%, 300% or 400% of the game's distance. AUTO (the default) goes as far
  as your PC has time for, up to 400%, and comes back when frames get late.
  A wide field of view used to bring the simple models closer (at 120
  degrees almost twice as close). The game's lists for what is in view had
  room for 288, 512 and 128 objects, and it could crash when more was in
  view; they now have room for 32,768.
- SHADOW DISTANCE (GRAPHICS tab): ORIGINAL, HIGH (the default: the sun's
  shadow map is shared out evenly, so shadows from about 25 m on are much
  sharper) or ULTRA (also 1.6 times as far, 1,120 m instead of 700 m). The
  sun's shadows also take both sides of every wall now (F1 > Graphics), so
  light no longer slips through where a wall was only seen from behind.
- TAA is better again. Against a picture made of 64 samples per pixel at
  the same spot it reaches 41.9 dB (SMAA ULTRA 37.3, no anti-aliasing 34.9),
  with the same amount of fine detail as that picture and the same
  colours. 16 sub-pixel places instead of 8, a 16-bit history that counts
  how many frames each pixel has gathered, and a history that fits tighter
  while things move. Where a pixel has no history (something just came into
  view, the screen's edge, a cut), SMAA smooths it for that frame (SMAA IN
  TAA, VIDEO tab). At 4K it takes 0.9 ms of the graphics card's time, 0.7
  ms without SMAA.
- TEMPORAL SMAA was fighting the game's film grain and threw most of its
  history away; fixed (33.1 to 37.8 dB). The film grain is now laid over
  the picture after TAA and Temporal SMAA, so it stays grain instead of
  being smeared.
- New switches: CAMERA SHAKE (VIDEO), FILM GRAIN, COLOR GRADING, FOG
  (GRAPHICS), and LIGHT SHAFTS now has OFF. All on by default, as the game
  is, and all apply at once.
- 7680x4320 is in the resolution list.

Ultrawide (21:9 and 32:9)
- The button hints ("Zoom", "Mark", "Browse hints"...) on the phone and the
  loading screens, and the text and logos of the first screen, were
  stretched sideways. They have their right shape now and sit under the
  phone and the loading screen.
- With the phone open, the city fills the whole screen behind it. The sides
  were black.
- The red tint when Spider-Man is hit reaches the sides of the screen. It
  ended in a hard edge before them.
- The black band behind the title of the pause menu and Settings goes all
  the way across.
- When the game hides the small phone (cutscenes, boss fights, menus), it is
  really gone. A piece of it stayed in view at the right edge.

Main menu
- LOAD GAME: date and time stay on one line from 10:00 to 12:59 as well
  ("12/22/26  11:33 AM").

Controllers
- SDL 3 (3.4.22) in place of SDL 2 for every pad that is not an Xbox one.
- The controller settings are in the game's own CONTROLLER tab, below the
  buttons: CAMERA SPEED X / Y, INVERT CAMERA X / Y, STICK RESPONSE, LEFT and
  RIGHT STICK DEADZONE, VIBRATION and SWAP A / B (NINTENDO).
- Camera speed above 100% really turns the camera faster. It only made the
  stick reach full speed sooner before; now the cameras' own turn speed is
  raised (measured: 94 degrees at 100%, 190 at 200% for the same push).

Speed and timing
- The game no longer runs in slow motion when your PC or your screen gives
  a little less than the FRAME RATE setting. With the setting at 144 on a
  120 Hz screen the whole game ran at 83% of its speed (and would at 100
  FPS with the setting at 120). Measured now with a jump and a run at 30,
  60, 120, 144 and 240 FPS: the same height, time and distance to within a
  few percent.
- Very uneven frames no longer make the world run up to 9% too fast.
- The mod itself takes less than half the processor time it did (28% to
  13% of the render thread, measured while swinging).

Measured at 4K, field of view 120, on the test PC (a Radeon, 120 Hz):
swinging through the city 114 to 120 FPS with DETAIL DISTANCE on AUTO; 72 to
88 FPS with every setting at its highest (detail distance 400%, shadow
distance ULTRA, 8192 shadows). At 8K (render scale 200%) 40 to 50 FPS, and
30 to 42 FPS with everything at its highest.


NEW IN 1.14
-----------
- Smoother movement above 60 FPS, most of all when running and swinging
  through the city. The game runs its logic (Spider-Man's moves, the web
  swing, enemies, what the camera follows) in fixed 1/60 s ticks, so at
  120 FPS it moved on every other frame only: recorded while swinging,
  Spider-Man stood still on 47% of the frames, and the camera stepped
  unevenly with him. The logic now ticks once per frame, at the frame's
  own length (still 60 times a second below 60 FPS). Recorded again: 1%
  of the frames, the camera moves evenly, and the game speed is the same
  (running 7.0 m/s, swinging up to 60 m/s, as before). Setting: F1 >
  Fixes > Game logic at the frame rate (on, applies at once).
- GOD RAYS OFF now turns the god rays off. The game drew them whatever
  the setting said; it also applies at once now (no restart).
- Less work for the graphics card:
    - with depth of field off, the depth of field's blur passes are no
      longer drawn (the game drew them every frame and threw the result
      away): about 0.4 ms of a 4K frame
    - with TAA or Temporal SMAA, the game's own FXAA is no longer drawn
      under them (the game draws it in the city): about 0.35 ms of a 4K
      frame, and TAA works on the picture as it is instead of a blurred
      one
    - with FXAA, the city's picture is no longer smoothed twice
    - ambient occlusion: the game kept it in 64-bit targets though it
      only uses one channel; its passes now go through 32-bit ones, which
      halves their memory traffic (the result is the same to within
      1/255): about 0.5 ms of a 4K frame in free roam
  Measured at 4K in free roam with your settings (depth of field off,
  TAA, ambient occlusion high): the graphics card's work for a frame went
  from 8.7 ms to 7.1 ms on the same view.
- No more hitch when a button prompt first shows: the prompt pictures for
  your pad are made in the background (that took 13 to 22 ms in one
  frame). Until one is ready the prompt shows the last one made.
- Less work on the CPU when the game loads textures (only textures the
  size of the lens flares are checked now).
- Checked in the city for 1.14, with every graphics setting at its
  highest and at its lowest: bloom, motion blur, depth of field,
  particles, ambient occlusion, shadow quality and shadow resolution all
  change what the game draws there. (The chapter 1 boss fight is drawn
  without ambient occlusion whatever the setting; that is the game's own
  choice.)


NEW IN 1.13
-----------
- The CONTROLLER tab is now right below CONTROLS in the Settings menu, so
  the tabs read GAME, AUDIO, CONTROLS, CONTROLLER, VIDEO, GRAPHICS (the
  keyboard and controller go through them in that order too).
- Fixed: after moving the mouse up and down over the Settings tabs, GAME
  could stop lighting up and could not be chosen with the mouse (after
  going from VIDEO, GRAPHICS or CONTROLLER to AUDIO or CONTROLS).
- Fixed: with the mouse pointer resting on a tab's name, the keyboard or
  controller could not move off that tab (going to VIDEO, GRAPHICS or
  CONTROLLER jumped back to the tab under the pointer). The tab under a
  still pointer now only counts while the mouse is the device used last,
  or when you click it, as with the game's own tabs.


NEW IN 1.12
-----------
- CONTROLLER tab: three row names were too long for their row in German,
  Italian and Spanish and ran into the row's left arrow. They are shorter
  now (AUSWEICHEN / AKTION, COLPO / PRESA, DISPARO / ATRAPAR). The tab was
  checked in all six languages.
- Checked for 1.12: a trigger given another button's job, and a button
  given a trigger's job, work in play (with Jump on RT, RT jumped and
  chose menu items; with Web-Swing on A, A web-swung, and the game's own
  Jump prompt showed RT).


NEW IN 1.11
-----------
- Button prompts that match your controller. With a DualShock 4, DualSense
  or other PlayStation pad the prompts show Cross, Circle, Square,
  Triangle, L1/R1, L2/R2, the touchpad and Options; with a Switch Pro
  Controller or Joy-Cons, B, A, Y, X, L/R, ZL/ZR, - and +. They change the
  moment a pad is plugged in or a button is pressed on another one: in
  the menus, on the loading screens and in play. The pictures are drawn
  into the game's own fonts (Game.exe and the game's texts are not
  changed). With Swap A and B the two pictures swap too.
- CONTROLLER, a new tab in the game's Settings menu (below GRAPHICS): give
  any of nine buttons another job. Its rows are JUMP, ATTACK, WEB-SHOOT /
  WEB-GRAB, DODGE / INTERACT, WEB-SWING, WEB-RUSH, WEB-RETREAT, PHOTO MODE
  and CELL PHONE, each showing the button that does it now, in your pad's
  style. Left / right (or a click on the arrows) goes through A, B, X, Y,
  LB, RB, LT, RT and Back. The button you choose gives its old job to the
  button the row had, so every job keeps a button; going on through the
  list puts the buttons passed on the way back where they were. Default
  (Y, or F) puts every button back on its own job.
    - The new layout counts everywhere, menus included: the button with
      JUMP's job also selects in menus, the one with WEB-SHOOT's job goes
      back.
    - The button prompts follow it: a prompt for Jump shows the button that
      jumps now.
    - A trigger given a button's job counts as pressed past about a tenth
      of its travel; a button given a trigger's job presses it fully.
    - Start, the D-pad and the stick clicks keep their jobs.
    - Saved in ASMReborn.ini ([Controller] mapA to mapBack: for each of
      the game's buttons the pad's button that does its job, 0 A, 1 B, 2 X,
      3 Y, 4 LB, 5 RB, 6 LT, 7 RT, 8 Back).
- Keyboard and mouse keys are changed in the game itself: Settings >
  CONTROLS > CONTROLS SCHEME, then Q / E (or LB / RB) for the
  KEYBOARD/MOUSE page. Enter on an action, then press the new key or mouse
  button; F puts every key back. Checked for 1.11: with Jump moved from
  Space to Z, Z jumps and Space does not. The mod's F1 menu (Controller
  tab) now says where both are.
- The Settings menu's tab titles sit a little closer together, so the
  sixth one fits above the bottom of the main menu's frame.


NEW IN 1.10
-----------
- Anti-aliasing, rebuilt (VIDEO tab: ANTI-ALIASING, and the F1 menu,
  Graphics). Choices: OFF, FXAA, FXAA ULTRA (below), SMAA LOW, SMAA
  MEDIUM, SMAA HIGH, SMAA ULTRA, TEMPORAL SMAA and TAA (both below; TAA is
  the new default), and SMAA ULTRA with supersampling: SMAA + SSAA 2X (render scale
  140%) and SMAA + SSAA 4X (render scale 200%; the supersampling ones need
  a restart, the others apply at once). 1.09's TAA, its strength row and
  the shadow smoothing that only worked with it are replaced. SMAA
  (Subpixel Morphological Anti-Aliasing, by Jorge Jimenez and others; its
  reference shaders, MIT license) finds each edge and blends along its
  shape, so the stair-steps go while textures keep their detail: no blur, no
  ghosting, no shimmer from a moving camera. It runs where the game meant to
  smooth edges: after the game's own effects and before the HUD, so text,
  icons and menus are not touched. (The game has an FXAA pass for that
  place, but in testing it never drew it; the mod's anti-aliasing goes there
  instead, and FXAA is the mod's own.) Measured at 7680x4320 in the Oscorp
  corridor: the door and window edges that show steps with anti-aliasing off
  are smooth with SMAA Ultra, which also leaves fewer steps than FXAA.
- FXAA ULTRA, a second, stronger FXAA (VIDEO tab: ANTI-ALIASING, and the
  F1 menu, Graphics); the FXAA choice is unchanged. It is FXAA's full algorithm (FXAA 3.11 quality) set stricter
  than FXAA's best preset: it smooths an edge whose contrast is a sixteenth
  of the local brightness (FXAA's default is a sixth), so faint edges in
  dark rooms are caught too, and follows each edge about 43 pixels each way
  (FXAA's best preset: about 26), so long, nearly flat edges like window
  sills, rooftops and railings lose their steps. Then it sharpens the
  picture everywhere but on the edges it smoothed (contrast-adaptive
  sharpening, after AMD's FidelityFX CAS), so textures keep the crispness
  FXAA's blending takes away. Measured at 7680x4320 in the Oscorp corridor:
  the long window and door edges that keep their steps with FXAA are smooth,
  close to SMAA Ultra, and texture detail is as crisp as with FXAA.
- TEMPORAL SMAA (VIDEO tab: ANTI-ALIASING, and the F1 menu, Graphics): SMAA
  Ultra on two pictures, each drawn half a pixel apart (the world's draws
  are shifted at the Direct3D level; Game.exe is not changed), and each
  pixel blended with the one before it where that is still the same thing
  (SMAA T2x). Edges get twice the samples of SMAA Ultra, so long, thin and
  nearly flat edges (window frames, the dashed lines on the floor) are
  smoother than with SMAA Ultra, and textures are sharpened back after the
  blend. The frame before is found from the scene's depth and the camera's
  motion, and is left out where something moved: Spider-Man and anyone
  else on the move keep their detail and leave no trail. Measured at
  7680x4320 in the Oscorp corridor: the floor's fine detail measured 119
  (SMAA Ultra 112, no anti-aliasing 111), and it costs about 2.5 ms a frame
  more than SMAA Ultra.
- TAA, rebuilt, with TAA SHARPNESS back (VIDEO tab: ANTI-ALIASING and TAA
  SHARPNESS, 0 to 100%, and the F1 menu, Graphics). The world's draws are
  moved through eight sub-pixel places in turn (at the Direct3D level, like
  Temporal SMAA: Game.exe is not changed), and each frame is blended into a
  history that follows the scene's depth and the camera's motion. Each
  pixel is rebuilt from its neighbours weighted by how near their samples
  were to its middle, so the offsets add detail instead of wobble; the
  history is read with a sharp (Catmull-Rom) filter and kept within the
  colours around each pixel; uncovered places start fresh; characters
  (everything drawn with bones) are marked each frame and take half of
  each new frame, so they keep their detail and leave no trail, which
  1.09's TAA smeared. TAA SHARPNESS (default 50%) sharpens the picture
  after TAA (contrast-adaptive sharpening). Measured at 7680x4320 at the
  start of the Oscorp corridor, standing still: the floor's fine detail
  measured 93 (no anti-aliasing: 111; 1.09's TAA: 22) and the picture
  stays still (it moved by 0.03 pixel or less from frame to frame); it
  costs about 2.7 ms a frame more than no anti-aliasing, like Temporal
  SMAA. TAA is the new default anti-aliasing, and settings from an earlier
  version get it too (anyone who chooses another keeps their choice).
- Temporal SMAA's shader takes Windows' shader compiler about 20 seconds
  (TAA's well under one): the first time, it is made in the background
  while the game runs (Temporal SMAA shows SMAA Ultra until it is ready)
  and kept in ASMReborn\cache, so after that it is there at once. Every
  anti-aliasing shader is kept there the same way.
- LOAD GAME and copies of the autosave. The main menu now reads CONTINUE,
  LOAD GAME, NEW GAME, SETTINGS, MISC, QUIT GAME; EXTRAS and CHALLENGES are
  under MISC (with BACK, and the star for new extras on MISC and EXTRAS).
  Each time the game saves (at checkpoints and when you QUIT TO MAIN
  MENU), the mod keeps a copy of that save in ASMReborn\saves: the current
  autosave and the two saves before it. LOAD GAME lists them under CURRENT
  AUTOSAVE and PREVIOUS AUTOSAVES with the date and time each was saved
  (in Windows' date and time format). Choosing one asks "Are you sure you
  want to load the current autosave?" (or "the previous autosave"), in the
  game's own YES / NO box, and YES plays from it; it becomes the game's
  save the next time the game saves, and the copies move down as usual.
  So if something goes wrong in your game, you can go back to the save
  before it, or the one before that. Saves made less than two minutes
  apart count as one (the current copy is updated), so a checkpoint
  followed by QUIT TO MAIN MENU doesn't push out an older copy; the first
  save of each session always makes a new copy. The first time the game
  starts with this version, its save becomes the current copy. Everything
  is in the game's own menus, in its six languages, with keys, controller
  or mouse. LOAD GAME loads over the game's own save, so it needs that
  save to be there: if it is gone, start NEW GAME, and once the game has
  saved, LOAD GAME can bring a copy back. Tested: the current copy and both
  previous copies loaded from the main menu and played from there, twice
  in one session; after QUIT TO MAIN MENU the copies had moved down as
  described; SETTINGS, EXTRAS, CHALLENGES and NEW GAME open and come back
  as before.
- Camera auto-centering (VIDEO tab: CAMERA AUTO-CENTER, and the F1 menu,
  Performance & FOV): on foot the camera turns back behind Spider-Man as
  he runs. SLOW (the new default) turns it at half the game's speed, so it
  takes twice as long; NORMAL is the game's; OFF leaves the camera where
  you point it. Measured: about 95 degrees a second in the game, about 45
  with SLOW, none with OFF.
- Auto-centering in fights (VIDEO tab: AUTO-CENTER IN FIGHTS; on by
  default): in fights the camera keeps turning to follow the action at the
  game's own speed, whatever CAMERA AUTO-CENTER is set to. OFF leaves it
  where you point it in fights too.
- Zoom in when standing (VIDEO tab: ZOOM IN WHEN STANDING; ON by default,
  as in the game): the game moves the camera in close when Spider-Man
  stops and back out when he walks or runs. OFF keeps it at the walking
  and running distance all the time, so standing still looks the same as
  moving. CAMERA AUTO-CENTER and ZOOM IN WHEN STANDING apply at once:
  changed in the pause menu, the camera moves in or out as soon as the
  game goes on (the camera in use keeps its own copy of these values, and
  the mod changes that copy too, about a third of a second after the
  change). AUTO-CENTER IN FIGHTS applies from the next fight. They are
  camCenter, camCombatCenter and camStandZoom in ASMReborn.ini.
- Field of view after the main menu: after "Quit to main menu" and
  Continue, the game's camera kept a flag the mod took for a menu camera,
  so the field of view setting stopped applying until the game was
  restarted. The world camera is now also known by a flag only it has.
- HUD at the screen's edges on ultrawide (GRAPHICS tab: HUD AT SCREEN
  EDGES, and the F1 menu; on by default), as in Iron Brigade Reborn. On a
  screen wider than 16:9 the HUD's side pieces, such as the tutorial boxes,
  move out to the screen's edges, each piece whole (its box, icon and
  text). Pieces in the middle (button prompts) stay where they are. Menus,
  Settings and loading screens stay in the middle 16:9. Off keeps the whole
  HUD in the middle 16:9. On 16:9 and narrower screens nothing changes.
  Checked in a 3440x1440 window: the tutorial box and the phone move to the
  right edge, the prompt stays, and Settings is unchanged.
- Web Rush view with a wider field of view or on an ultrawide screen:
  holding Web Rush shows the world from inside Spider-Man's mask, a tint
  with two eye holes and hex-patterned lenses. The game keeps that view
  about 1.9 m in front of the camera, made for its own field of view on a
  16:9 screen. With a wider field of view (the FOV setting goes up to 120)
  or on an ultrawide screen its edges showed: hard edges, light strips
  along the sides and the bottom, and the lenses shrunk into the middle of
  the picture. The mod now draws it as the game would at its own field of
  view, stretched across the width on screens wider than 16:9. Checked at
  4K (16:9) with a field of view of 120 and in a 3440x1440 window. On by
  default; "Fit the Web Rush overlay to the screen" in the F1 menu
  (Graphics) or screenFxFit=0 in ASMReborn.ini turns it off.
- Web Rush overlay switch (GRAPHICS tab: WEB RUSH OVERLAY, and the F1
  menu): turns that mask view off. Web Rush then shows the world as it is,
  with the game's Web Rush colours, the slow motion and the target markers.
  webRushOverlay=0 in ASMReborn.ini.
- Aspect ratio in the game's own Settings (VIDEO tab: ASPECT RATIO): AUTO,
  5:4, 4:3, 16:10, 16:9, 21:9 and 32:9. AUTO follows the resolution, so
  21:9, 32:9 and every other shape come out right; it is the choice for
  nearly every screen. The others tell the game the screen has that shape
  whatever the resolution (21:9 is 64:27, as 2560x1080): on a screen of
  another shape the picture looks squeezed or stretched. Applies the next
  time the game starts. The F1 menu (Display) has the same choices.
- Light through walls in Oscorp: the lab lights showed through the walls
  around the BioDome lab, so the robot's shadow appeared on the corridor
  floor and walls outside the lab glass, and teal light lit the corridor
  walls and door frames where the Rhino is led past. The cause was 1.07's
  shadow bias fix: it scaled both parts of the game's shadow bias with the
  shadow map size, but only the slope part depends on the map size (it is
  counted in shadow-map pixels); the other part is a fixed depth offset,
  and with 1.09's 16384 map it became 8 to 32 times the game's, enough to
  reach through a wall. That part is now the game's own. Checked in the
  same scenes against the game run without the mod, and on faces, which
  still show none of the marks 1.07 fixed.
- Lab light under the walls in Oscorp: walking past the BioDome lab (the
  robot's lab), the lab's teal light got under the corridor walls and lit a
  thin bright line along their foot (under the lab windows, and along the
  walls of the corridor beyond). The cause was 1.07's shadow bias fix: the
  slope part of the bias was made as large as the game's at a 2048 shadow
  map for everything in the light's shadow, and walls seen almost edge-on
  from the lab's light moved back far enough to let it through at the
  bottom. Now only characters (faces, hair, clothes) get that amount, which
  is what keeps the marks 1.07 fixed away; the level gets the amount the
  game itself gives it at the shadow resolution you chose. Checked in the
  lab, the lab corridor and the Rhino corridor, and on Gwen's face and hair.
- Lab light through the corridor walls in Oscorp (chapter 1): the BioDome
  lab's big teal light reached 25 m from its lamp, through the walls into
  the corridors around the lab. Where the Rhino is led past it lit the
  pillar and the floor along the right-hand wall, with the robot's shadow
  moving in it. The game does this without the mod too: that light's
  shadows come from the lab's own props (the robot, desks, people), and the
  walls around the lab are left out of them. The mod now fades that one
  light out between 8 and 13 m from its lamp: the lab itself (about 10.5 m
  from the lamp at its windows) keeps its light, and the corridors are lit
  by their own lamps only. Checked in the Rhino corridor (the pillar and
  floor are as with that light off) and looking into the lab through its
  big window (the robot and the lab look the same; the lab's far wall is a
  little dimmer, and the room you look in from loses the teal wash it got
  through its walls). On by default; "Keep the lab light in the lab" in the
  F1 menu (Graphics) or lightLeakFix=0 in ASMReborn.ini turns it off.
- Thin line of light on the BIOLAB doors in Oscorp (chapter 1, where the man
  in the suit comes out of a doorway towards Gwen): a diagonal line of light
  ran across the left door. The game draws it without the mod too. The lamp
  in that doorway's room sees the world through a square, and the door
  frame above the doorway runs along the square's top edge but not quite
  parallel to it, so a sliver at the very edge had nothing in it and the
  lamp's light got through as a line. The mod now draws these lamps'
  shadows with one more check: in the outermost 3% of a lamp's square, a
  point is also in shadow when something much nearer the lamp (a door
  frame) is just inside the edge. Elsewhere the shadows are the game's own.
  On by default; "Lamp shadow edge fix" in the F1 menu (Graphics) or
  shadowEdgeFix=0 in ASMReborn.ini turns it off.
- QUIT GAME in the pause menu, below QUIT TO MAIN MENU, as in the main
  menu: it shows the game's own "Do you want to quit?" box, and YES closes
  the game. It looks and works like the rows above it with keys, a
  controller or the mouse (the selection goes round from QUIT GAME to
  RESUME and back), in the game's six languages. The row is a copy of
  QUIT TO MAIN MENU's, added to Data\BaseGameplay.pkz the first time the
  game starts with this version (see INSTALL); without it, the pause menu
  stays the game's own.
- LIP SYNC's default is now 10 ms (the sound 10 ms ahead of the pictures;
  1.09's was 100 ms), and 10 MS is a new choice on the row, which still
  goes from -60 to 200 ms. Settings from 1.09 still at 100 ms get 10 ms; any
  other value you chose stays.

NEW IN 1.09
-----------
- Settings menu with the mouse: point at a tab's title (GRAPHICS, say), then
  move onto its rows and change them, with no click on the tab. Pointing at
  another tab's title from inside a tab goes back to the tab list. A title
  has to be pointed at for a moment (0.12 s) to count, so passing over other
  titles on the way to a row keeps the tab you chose, and after Esc or B
  with the pointer resting on a row the tab is not entered again until the
  mouse moves. This is for the mouse only and only in the Settings screen:
  with a controller or the keyboard you still choose a tab with A or Enter,
  wherever the pointer is (the mod checks which was used last, from the
  game's own controller, keyboard and mouse reads). When you switch from a
  controller back to the mouse, the game hides its pointer until you click
  once. menuHoverTabs=0 in ASMReborn.ini turns this off.
- Lens flare switch (GRAPHICS tab: LENS FLARE, and the F1 menu): turns off
  the blue streak lines and star flares on lights indoors and the lens
  flares in the city. They are particles with their own textures (found in
  the game's packages: VFXFlareBlue_DA, VFXGlowFlare_DA, VFXLensFlareHalo_D,
  VFXGlowFlare2_D), recognised by those textures when the game loads them.
  The soft glow around lamps stays.
- Every shadow at the shadow resolution you choose: each shadowed light (and
  each part of the sun's shadow) has a quarter of the shadow map, so with an
  8192 map each light had 4096. With CHARACTER SHADOWS on Sharp the map is
  now twice the chosen size each way, so every light's shadow is the size
  you chose (8192: a 16384 x 16384 map, 1 GB of video memory; 4096: an 8192
  map, as 1.08's 8192). This costs frame rate at 8192: in Oscorp at 4K the
  test PC (120 FPS cap) showed about 100 to 120 FPS. If you would rather have the
  frame rate, choose 4096, or set shadowPerLight=0 in ASMReborn.ini for
  1.08's behaviour.
- Flickering shadow under a chin (the man in the suit after the Rhino is led
  past): 1.08's shadow smoothing moved the shadow lookups through 64
  positions in a slowly drifting order, and on moving characters, where TAA
  keeps less of the past, that drift could show as flicker. The positions
  now come in mirrored pairs (8 in all), so every two frames cancel out, and
  with every light's shadow at twice the detail (above) the steps it smooths
  are half the size. That shot was not compared frame by frame before and
  after; if it still flickers, SHADOW SMOOTHING Off shows the game's own
  edges without it.
- Image sharpening is gone; TAA sharpness (VIDEO tab) is the one sharpening
  setting. Measured on captured frames: at 0% the picture is TAA's own, at
  50% (default) it has 1.6 times the fine detail, at 100% 2.2 times. Without
  TAA nothing is sharpened.
- Lip sync (VIDEO tab: LIP SYNC, and the F1 menu): cutscenes follow the play
  position Wwise (the game's sound engine) reports, but that is the sound it
  has mixed, which reaches the speakers later: it goes through a DirectSound
  buffer of about four 21 ms audio frames and then Windows' own mixing, so
  faces ran ahead of their voices by roughly 0.1 s (worked out from the
  sound engine's buffer, not measured at the speakers). Cutscene pictures
  are now held 100 ms behind the soundtrack; the row goes from -60 to 200 ms (F1
  menu: -100 to 300 ms) in case your sound device adds more or less. Needs
  Smooth cutscenes (on by default).
- Controllers: the mod now ships the community list of controller layouts
  (SDL_GameControllerDB, 874 Windows entries), so most DirectInput pads,
  8BitDo pads and adapters work with the right buttons. A pad that is in no
  list gets the usual DirectInput layout instead of being ignored, pads
  plugged in while the game runs are picked up, and an Xbox-style pad that
  XInput does not see (some third-party pads) works through SDL.

NEW IN 1.08
-----------
- Sharp shadows on characters: shadows cast onto characters (a collar onto a
  lab coat, hair onto a face) were coarse whatever the shadow resolution.
  Each shadowed light has a quarter of the shadow map, but the game drew most
  lights into only a quarter or half of that space (in an 8192 map, 1024 or
  2048 pixels per light). Every light now uses its whole quarter, so these
  shadows have 2 to 4 times the detail. Done in the graphics calls, without
  changing the game's code. GRAPHICS tab: CHARACTER SHADOWS (Original/Sharp).
- Characters' shadow filter: the game sends characters' shaders a shadow map
  size of 0, so three of their four filter taps missed and their shadows
  showed hard steps. The size is filled in; the shadows stay as dark as
  before.
- Shadow smoothing (anti-aliased shadow edges): with TAA on, the shadow
  lookups move a fraction of a shadow-map texel each frame and TAA blends the
  stair-steps into a smooth edge. GRAPHICS tab: SHADOW SMOOTHING
  (Off/Normal/High).
- TAA strength (VIDEO tab): Normal (as in 1.06), Strong (new default) or Very
  strong. Stronger keeps more of the past frames, which calms the grain of
  cut-out hair, also while a character talks or turns (the check that keeps
  trails off fast-moving characters now acts more gently there).
- Lock FOV in cutscenes is now on by default.
- The red note at start-up now just says "The Amazing Spider-Man Reborn" and
  the version (F1 or Back + Start still opens the mod's menu).
- 1.07's shadow bias fix only worked with the debug options on; it now always
  works.

NEW IN 1.07
-----------
- Shadows on faces and clothes: with shadow resolution above 2048 (4096 or
  8192), faces and clothes shadowed themselves where the sun only grazes
  them: small hard-edged marks on cheeks and beside the nose, and thin dark
  streaks along sleeves (Gwen at the start of the first chapter, the man in
  the dark suit after the Rhino is led past). The game's shadow bias is
  counted in shadow-map pixels, so a bigger map made it 2 to 4 times
  smaller. It now grows with the map, which gives back the amount the game
  was tuned for: the marks are gone and the shadows keep their sharpness.
  On by default; "Shadow bias follows resolution" in the F1 menu (Graphics)
  or shadowBiasFix=0 in ASMReborn.ini turns it off.

NEW IN 1.06
-----------
- Controllers in Settings: the VIDEO and GRAPHICS tabs (and every other tab)
  work with a controller, and holding a direction keeps moving or changing.
  PlayStation, Switch and other non-Xbox pads no longer freeze the game on a
  black screen at start.
- Smooth cutscenes: cutscenes took their timing from their soundtrack in
  uneven whole-millisecond steps and stood still for a frame now and then;
  they now move evenly and stay in step with the voices.
- Render scale (50 to 200%) in VIDEO and in the F1 menu.
- Depth of field: the setting now really turns the blur off.
- Skip start-up movies renames the five movies, so nothing plays at all;
  turning it off puts them back.
- Ultrawide: the sides of the screen no longer flicker during loading.
- TAA: fast-moving characters (punches, swings) leave less of a trail.

INSTALL
-------
1. Copy d3d9.dll and the ASMReborn folder next to Game.exe.
2. Start Game.exe. Starting ASMLauncher.exe or the game from Steam also works:
   the old launcher is skipped (hold Shift while starting to see it).

On the first start the mod does two one-time jobs on its own, then the game
starts normally:
  - the 4GB patch: Game.exe gets the "large address aware" flag so the
    32-bit game can use 4 GB of memory (fewer random crashes). The original
    is kept as Game.exe.4gb-backup, and the game restarts once into the
    patched copy. (ASMReborn\4GB-Patch.exe still does the same by hand.)
  - the Settings menu tabs and the main menu's new words (LOAD GAME,
    MISC): their data goes into Data\Common.pkz. Only its first 0.5 MB
    changes; those original bytes are kept in ASMReborn\backup. With this
    turned off, the main menu stays the game's own (the autosave copies
    are still kept).
  - the pause menu's QUIT GAME row: its data goes into
    Data\BaseGameplay.pkz. Only its first 2.6 MB changes (the rest of the
    package, about 50 MB, is not touched); those original bytes are kept
    in ASMReborn\backup too. With this turned off, the pause menu stays
    the game's own.
Both can be turned off in the mod's menu (Fixes tab).

UNINSTALL
  1. In the mod's menu, Fixes tab, turn off "VIDEO, GRAPHICS and CONTROLLER
     tabs in the game's Settings menu", quit, and start the game once: Common.pkz and
     BaseGameplay.pkz are put back exactly as they were. (Or set nativeRows=0 in ASMReborn\ASMReborn.ini
     and start once.)
  2. Delete d3d9.dll and the ASMReborn folder.
  3. Optional: delete Game.exe and rename Game.exe.4gb-backup to Game.exe.


WHAT IT DOES
------------
Renderer
  - Vulkan through DXVK by default, with a switch back to DirectX 9
  - Falls back to DirectX 9 on its own when no Vulkan driver is found

Display
  - Any resolution, including 4K and ultrawide, with the correct aspect
    ratio and field of view instead of a stretched picture
  - Aspect ratio setting (VIDEO tab and F1): AUTO, 5:4, 4:3, 16:10, 16:9,
    21:9 or 32:9
  - Ultrawide and other non-16:9 screens: menus, text, the HUD, loading
    screens and videos keep their 16:9 shape, centred, instead of being
    stretched to the screen's width (the game took its screen shape from
    the window it first opened, not from the picture)
  - Ultrawide (21:9, 32:9): the HUD's side pieces sit at the screen's
    edges (HUD AT SCREEN EDGES, GRAPHICS tab; off keeps them in the middle
    16:9), menus and loading screens stay in the middle, the 3D picture
    shows more at the sides instead of being stretched, and the Web Rush
    view fills the whole width
  - Fullscreen at any refresh rate, borderless window, or windowed
  - Render scale, 50 to 200%: the game draws at that share of the screen's
    resolution and the picture is scaled to the screen (above 100% sharper
    and smoother, below faster). A scale other than 100% runs as a
    borderless window. The mouse is mapped to match
  - Ultrawide and other non-16:9 screens: loading screens cover only the
    16:9 middle while the game already draws the level behind them, so the
    sides used to flicker with pieces of the level; they now stay black
    while a loading screen is up
  - The launcher is no longer needed: no greyed-out Launch button, no 2 GB
    video memory bar, no 800x600 fallback

Frame rate and camera
  - 60 FPS cap removed: 30 to 500 FPS, or match your refresh rate. The mod
    switches on the engine's own "frameTime" option and gives it the real
    frame time, so the game speed stays right at any frame rate
  - Checked by recording the game: the opening Oscorp sequence played at
    120 FPS and at 60 FPS stays within one frame of each other over more
    than three minutes (no speed-up or slow-down), and the engine runs
    exactly one update per frame shown, each given the same frame time
  - Precise frame pacing instead of the engine's 1 ms Sleep steps. With VSync
    on at the display's refresh rate (the default), VSync alone paces the
    frames: measured at 120 Hz, every frame the game makes is shown exactly
    once
  - Steady frame time: when frames are shown at a steady rate (VSync or the
    frame limiter), the game is given exactly the frame period instead of
    a measurement that wobbles by a few tenths of a millisecond, so the
    camera, Spider-Man and animations advance the same amount every frame.
    Measured differences are paid back slowly, so the game never drifts
    from real time
  - Physics at the frame rate: the game steps its physics in fixed 1/60 s
    steps without smoothing between them, so above 60 FPS physics objects
    moved only on some frames. The physics now steps once per frame (and
    still at 60 Hz when the frame rate drops below 60)
  - Game logic at the frame rate (1.14): the game ticks its logic in fixed
    1/60 s steps too, so above 60 FPS Spider-Man and the camera moved only
    on some frames. The logic now ticks once per frame, at the frame's own
    length (and at 60 Hz below 60 FPS)
  - Field of view from 50 to 120 degrees (horizontal), applied instantly.
    It widens the world and cutscene camera only: menus, loading screens
    and the HUD, which the game draws as small 3D scenes, keep their size
  - Cutscene FOV lock (on by default): story cutscenes keep the game's own
    framing, and your field of view comes back when gameplay resumes
  - Smooth cutscenes (on by default): cutscenes and scripted scenes with a
    soundtrack take their time from the soundtrack's play position, which
    the game reads in whole milliseconds. Recorded at 120 FPS in the Oscorp
    lab, the scene moved 0 to 14 ms in frames of 8.3 ms (about 4 frames in
    100 stood still). The scene now moves by the frame time and is steered
    gently toward the soundtrack: its steps vary by about 0.1 ms and it stays
    on the soundtrack's own clock (on average within half a millisecond),
    so lip sync is kept as the game intended

The game's own Settings menu
  - Settings has three new tabs below CONTROLS, in the game's own style:
      VIDEO     resolution, aspect ratio, render scale, display mode,
                VSync, frame rate, field of view, cutscene FOV lock,
                camera auto-center, auto-center in fights, zoom in when
                standing, camera shake, lip sync, anti-aliasing (off, FXAA, FXAA ultra,
                SMAA low to ultra, temporal SMAA, TAA, SMAA with 2x or 4x
                supersampling), TAA sharpness, SMAA in TAA, motion blur,
                depth of field, bloom, vignette, chromatic aberration
      GRAPHICS  quality preset, texture filtering, shadow quality, shadow
                resolution, character shadows, ambient occlusion, light
                shafts, god rays, particles, detail distance, shadow
                distance, texture sharpness, city life density, heat
                haze, halo glow, lens flare, film grain, color grading,
                fog, Web Rush overlay, HUD at screen edges
      CONTROLLER  the button for each of JUMP, ATTACK, WEB-SHOOT /
                WEB-GRAB, DODGE / INTERACT, WEB-SWING, WEB-RUSH,
                WEB-RETREAT, PHOTO MODE and CELL PHONE (1.11), then
                camera speed, inversion, stick response, deadzones,
                vibration and Nintendo A / B swap (1.15)
    Each tab shows six rows at a time and scrolls. They work like the game's
    own tabs with a controller, the keyboard and the mouse, in the main menu
    and the pause menu, in English, French, German, Italian, Spanish and
    Russian:
      keyboard    Up/Down move the highlight (the list scrolls when it
                  reaches the top or bottom), Left/Right change the
                  highlighted row. Enter does not change a value
      mouse       pointing at a tab's title shows the tab, pointing at
                  its rows then highlights them (no click needed),
                  clicking a row's arrows changes it, the wheel scrolls
                  the list
      controller  as the game's own tabs
    F (or the controller's Default button) puts a tab's settings back to
    default.
    Settings that need a restart say so at the bottom of the screen.
  - FIELD OF VIEW and FRAME RATE moved from the GAME tab to VIDEO; GAME is
    back to the game's own five rows.
  - The Settings panel no longer runs into the button prompts at the bottom.

Graphics
  - Every launcher option that the game uses (shadows, SSAO, light shafts,
    god rays, particles, city life, DOF, motion blur, bloom, heat haze,
    halo, ...) plus the presets, now in the game. Every row reaches the
    highest value the game has, and beyond it where the mod adds more
    (shadow resolution, texture filtering, level of detail)
  - Detail distance (1.15): where the game changes to simpler models, 100
    to 400% of its own distance or automatic. The launcher's own draw
    distance setting is not offered: the PC game never reads it
  - Shadow distance (1.15): the sun's shadow map shared out evenly over its
    four ranges, and up to 1.6 times as far
  - The game's film grain, color grading and fog can be switched off (1.15)
  - Bloom, depth of field and heat haze switch on and off instantly (the
    game reads them every frame; before, they needed a restart)
  - Depth of field off now really is off (PCGamingWiki: "the setting does
    nothing"). The game has two depth of field effects: the launcher's
    setting only switches the old one, which the game never uses, while the
    bokeh blur it does use ran every frame regardless. With depth of field
    off, the final picture is now put together without the bokeh blur (god
    rays and everything else stay as they were)
  - Shadow resolution up to 8192 per light (with Sharp character shadows
    the map is twice that each way, see 1.09). The game's own sizes are
    1024 (low, medium), 2048 (high) and 4096 (very high) for the whole map.
    Above 2048 the shadow bias grows with the map so faces and clothes
    don't shadow themselves
  - Sharp character shadows: every shadowed light uses its whole quarter of
    the shadow map (the game used a quarter or half of it for most lights),
    and characters' shadow filter gets its four taps
  - Lens flare on/off
  - Texture sharpness: sharper textures in the distance (texture LOD bias,
    Vulkan)
  - Forced 16x texture filtering (Vulkan)

Anti-aliasing
  - TAA (default, with TAA sharpness), SMAA (Subpixel Morphological
    Anti-Aliasing) at SMAA's four quality presets, low to ultra, Temporal
    SMAA, FXAA Ultra, or FXAA, or none. It is drawn
    after the game's own effects and before the HUD, so text and icons stay
    sharp, and changing it applies at once
  - With supersampling on top: SMAA + SSAA 2X and 4X set the render scale
    to 140% and 200% (Display); any render scale works with any choice
  - SMAA's shaders and look-up tables are its reference ones
    (https://github.com/iryoku/smaa, MIT license, in licenses\)
  - FXAA Ultra: FXAA 3.11's quality algorithm with a lower edge threshold
    (1/16 of the local brightness, at least 1/48) and a 16-step edge search,
    then contrast-adaptive sharpening (after AMD FidelityFX CAS, MIT
    license, in licenses\) everywhere but on and next to the edges it
    blended
  - Temporal SMAA: SMAA Ultra with two sub-pixel offsets in turn and the
    frame before blended in where it is still the same thing (SMAA T2x,
    reprojected with the scene's depth), then sharpening off the edges
  - TAA: sixteen sub-pixel offsets in turn, depth reprojection, a colour
    box around each pixel (its mean and spread), a 16-bit history that
    counts the frames each pixel has gathered, characters marked each
    frame, SMAA where there is no history, then TAA sharpness (0 to 100%)
  - Both shift the world's draws at the Direct3D level; Game.exe is not
    changed. Their shaders are made once in the background and kept in
    ASMReborn\cache

Saves
  - LOAD GAME in the main menu: the current autosave and the two saves
    before it, with the date and time of each (copies kept in
    ASMReborn\saves); EXTRAS and CHALLENGES are under MISC

Post-processing (instant, with a before/after split view)
  - Looks: Clean, Vivid, Cinematic, Comic Book, Noir, Golden Hour, Night City
  - Soft bloom, exposure, brightness,
    contrast, saturation, vibrance, gamma, temperature, tint, shadows,
    midtones, highlights, filmic tone curves, vignette, chromatic
    aberration, film grain, dithering
  - Vignette and chromatic aberration each have an on/off switch

Controller
  - Xbox controllers as before, plus DualShock 4, DualSense, Switch Pro and
    most other pads, with button prompts in the pad's own style (1.11). Layouts for
    other pads come from ASMReborn\gamecontrollerdb.txt (SDL_GameControllerDB);
    a pad in no list gets the usual DirectInput layout
  - Camera speed per axis, response curve, deadzones, invert X/Y,
    vibration strength, Nintendo-style A/B swap
  - Any of nine buttons can do another one's job: Settings, CONTROLLER tab
    (1.11)
  - Works without the old DirectX runtime's xinput1_3.dll
  - The game's Settings menu, the mod's tabs included, works with
    a controller: D-pad or left stick up/down to move, left/right to change,
    A to enter a tab, B to go back. Holding a direction repeats (the game
    itself moved one step per press)
  - Fixed: with a PlayStation, Switch or other pad that the mod presents to
    the game as an Xbox pad, the game froze on a black screen at start. The
    game also asks Windows for each pad's button presses as keystrokes
    (XInputGetKeystroke), and for a pad that Windows does not know as an Xbox
    pad that call never came back; the mod now answers it itself

Fixes from PCGamingWiki and elsewhere
  - Start-up movies skipped (option), as PCGamingWiki suggests: the five
    movies in Video\LogosIntros (Activision, Beenox, Columbia, Marvel and
    the Oscorp intro) get ".asmr-off" added to their names at start, so the
    game finds none and goes straight to the menu (also no intro when the
    menu sits idle). Turning the option off renames them back on the next
    start
  - Video memory reported below 2 GB: the engine overflows with modern cards
  - Short, clean display mode list: fixes start-up crashes and the 800x600
    fallback on monitors and laptops with many refresh rates
  - Option to keep the game on the first 4 to 16 CPU threads, for PCs where
    it crashes at random on a CPU with many threads (off by default)
  - No "safe mode" fallback after an unclean exit
  - Poor AMD performance: fixed by Vulkan
  - The game is told it runs on a GeForce card (Vulkan, option, on by
    default), as PCGamingWiki's community fix does: the game has its own
    code for AMD cards (depth formats and shadow sampling) and was tuned on
    GeForce cards. Your own GPU still does all the work
  - Street-level audio cutting out: set City life density to Low if it
    happens on your PC (Graphics tab)


FILES
-----
d3d9.dll                     the mod
ASMReborn\ASMReborn.ini      your settings (created on first start)
ASMReborn\ASMReborn.log      log of the last start, useful for bug reports
ASMReborn\dxvk\d3d9.dll      DXVK 3.2.1, built from source
ASMReborn\dxvk.conf          written on every start from your settings
ASMReborn\4GB-Patch.exe      large-address-aware patcher for Game.exe
ASMReborn\data\Common.asmrpatch
                             data for the Settings menu tabs
ASMReborn\data\BaseGameplay.asmrpatch
                             data for the pause menu's QUIT GAME row
ASMReborn\backup\Common.pkz.head
ASMReborn\backup\BaseGameplay.pkz.head
                             the original bytes of Data\Common.pkz and
                             Data\BaseGameplay.pkz that the new rows replace
                             (written on the first start)


NOTES
-----
- Game.exe has Steam DRM that checks the program while it runs. The mod
  therefore changes nothing in Game.exe's memory until the game has finished
  starting, and then only what each feature needs:
    frame rate   two values in the game's own settings object (no code)
    controller,  hooks inside the XInput and DirectInput DLLs, not Game.exe
    keyboard
    start-up     nothing: the movie files are renamed on disk (a file hook
    movies       is used only if renaming is not possible)
    cutscene     the 4-byte targets of the two calls that read the
    clock        soundtrack's step now point to the mod (which calls the
                 game's own code and then smooths the step)
    depth of     nothing in Game.exe: one shader switch is turned off for the
    field        draw that puts the final picture together
    field of     two 8-byte instructions, only while a custom FOV is on;
    view         with the default FOV, Game.exe's code is never touched
    camera       two numbers in each of three camera parameter blocks the
    options      game loaded, and the same two in the camera in use when a
                 setting changes (no code)
    shadow       three numbers in two places, only when a shadow resolution
    resolution   is chosen, before the shadow map is made
    bloom, DOF,  one value in the renderer's settings (no code)
    heat haze
    screen       three numbers: the screen shape in the renderer's settings
    shape        and the cameras' shared aspect table (no code)
    physics      the four 4-byte addresses in the physics step's
                 instructions that read its 1/60 s step now read the mod's
                 step (no code is added)
  On disk, Game.exe only gets the 4GB flag (option, with a backup).
- The Settings menu tabs: the game's Settings screen is hard-wired for three
  tabs and its GAME tab for five rows, so it takes three parts. The new
  titles are copies of the game's CONTROLS title; the extra row and options
  are copies of its IN-WORLD MARKERS row; they and their words go into
  Data\Common.pkz without moving any of the package's other data (the room
  for the words comes from text only the console versions show, such as
  PlayStation Eye calibration, Xbox 360 storage and Wii memory messages).
  In GameLogic.dll, VIDEO, GRAPHICS and CONTROLLER are pages shown on the GAME tab's
  panel: tab switching, the rows' text, selection, highlight, left/right,
  mouse and scrolling are extended for them.
- Memory: at 4K with every setting at its highest and 8192 shadows the
  game uses about 2.4 GB (2.5 GB with 1.09's 16384 shadow map, which lives
  in video memory) of its address space in Oscorp (also at a render
  scale of 150%, measured at 2.45 GB; about 80 FPS there on the test PC). Without the 4GB
  patch the limit is 2 GB, so the patch is needed at 4K. 4 GB is the most a
  32-bit program can ever have, so there is no "higher" patch; the log
  (ASMReborn.log, "Memory:" lines) shows how much is in use.
- Changing resolution, render scale, display mode, renderer or graphics quality needs a
  restart. The mod's menu offers a "Restart now" button.

NOT YET DONE
- Ultrawide: checked in 3440x1440 and 3840x1080 windows on a 16:9 screen,
  in the main menu, the city, the first cutscene and boss fight, Web Rush
  and the phone; not on an ultrawide monitor, and not in the rest of the
  story. A HUD piece whose text is drawn before its box can stay in the
  middle while its box moves; HUD AT SCREEN EDGES off puts the whole HUD
  back in the middle.
- Button prompts and the CONTROLLER tab were tested with the mod's test
  pads (a DualSense, a Switch Pro and an Xbox-style pad made in SDL, the
  library the mod reads pads with), not with real PlayStation or Nintendo
  pads. The GAME PAD page of CONTROLS SCHEME is a picture of an Xbox pad
  with the game's own layout: it does not follow the pad or the CONTROLLER
  tab.
- Camera: AUTO-CENTER IN FIGHTS off was only tried outside fights (the same
  setting turned off on foot stops the camera turning, as measured); in a
  fight it was not tried. The camera options cover the on-foot cameras
  (CameraGround, CameraGroundHunter) and the fight camera (CameraCombat);
  web-swinging, wall-running and boss fights keep the game's own cameras.
  AUTO-CENTER IN FIGHTS changed during a fight was not tried (it applies
  from the next fight).
- What the engine does not have: screen-space reflections, lens dirt and
  exposure adaptation. There is nothing to switch on or off (the F1 menu's
  exposure is the mod's own and stays where you put it).
- How far detailed Manhattan is loaded around you is set in the level data;
  beyond it is the game's simple Manhattan model. DETAIL DISTANCE changes
  the models inside the loaded part.
- TAA knows how the camera moves, not how each character moves: the engine
  has no such data. Characters are marked instead and keep little history,
  so they are smoothed less than the city while they move.
- 144 and 240 FPS were tested on a 120 Hz screen, by running the game that
  fast and showing only some of the frames; no faster screen was there to
  try.
- DirectX 9 mode works with all of this, but stutters more than Vulkan while
  swinging (frames over 30 ms now and then on the test PC).
- With the keyboard and a controller used in turn, "Mark" on the phone's map
  can keep the mouse picture.
- Dark marks around hair and ears: tested at 4K by switching each part of
  the lighting off in turn (sun shadows, all shadows, ambient occlusion).
  The dark edges along the hair come from the hair itself (hair cards with
  dark, cut-out edges, and the scalp showing between strands), not from
  shadows; a higher cut-out only made the hair thinner, so it was left as
  the game draws it. The small hard-edged marks on faces and the streaks on
  clothes were the sun's shadow map instead, not ambient occlusion, and are
  fixed in 1.07 (see above).
- Lip sync: cutscene pictures are held 10 ms behind the soundtrack's
  reported position by default (1.10; 1.09 held them 100 ms, the sound
  engine's own buffering). Your
  sound device and display add their own delay, which cannot be measured
  from inside the game: if mouths still move before the words, raise LIP
  SYNC; if after, lower it. Only cutscenes and scripted scenes that run on
  a soundtrack are moved by it.
- The FOV slider is matched to the game's standard camera (45 degrees
  vertical, from the game's camera data). Web-swinging and zoomed shots
  keep their own widening and zoom on top of your setting.
- If the game ever closes by itself, ASMReborn\ASMReborn.log says what
  happened. Please include it in a bug report.


CREDITS
-------
DXVK (zlib license)          https://github.com/doitsujin/dxvk
SDL 3 (zlib license)         https://github.com/libsdl-org/SDL
SDL_GameControllerDB (zlib)  https://github.com/mdqinc/SDL_GameControllerDB
Dear ImGui (MIT license)     https://github.com/ocornut/imgui
MinHook (BSD 2-clause)       https://github.com/TsudaKageyu/minhook
SMAA (MIT license)           https://github.com/iryoku/smaa
FidelityFX CAS (MIT license) https://github.com/GPUOpen-Effects/FidelityFX-CAS
FXAA (algorithm by Timothy Lottes, NVIDIA; the mod's shaders are its own)
License texts are in the licenses folder.
