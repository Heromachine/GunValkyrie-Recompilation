Gun Valkyrie Recompilation 0.1.0 for Windows
============================================

A native PC build of Gun Valkyrie (Xbox, Smilebit / Sega, 2002),
recompiled from your own copy of the game. No game data is included: the
first time you start it, it asks for your Gun Valkyrie (USA) disc image
and builds the game from it, on your computer.

This is an early release. Expect problems, including ones that can block
progress. Save often, and keep more than one save.

What you need
-------------
- Windows 10 or 11, 64-bit
- A graphics card with Direct3D 11
- Your own Gun Valkyrie (USA) Xbox disc image (.iso)
- About 2 GB of free disk space for the one-time build (the finished
  game keeps about 1 GB)
- An Xbox-style controller is recommended

Starting
--------
Keep the whole folder together (GunValkyrie.exe needs the tools folder
beside it). It runs from anywhere, but the one-time build is faster on a
local disk than on a network share.

1. Run GunValkyrie.exe.
   (Windows may warn that it is from an unknown publisher: choose
   "More info", then "Run anyway".)
2. First time only, three choices:
   - Your disc image: the Gun Valkyrie (USA) .iso.
   - Game folder: where the recompiled game is built and kept. The
     default is fine; choose another drive if that one is short of space.
   - Saved games folder: your saves and the Mods settings. Somewhere you
     back up is a good place.
   Then press "Build the game". This takes a few minutes and happens
   once; the launcher starts again by itself when it is done.
3. Press Play Game.

Later launches go straight to the menu. Updating to a new release
rebuilds the game once, the same way.

The menu
--------
- Play Game
- Mods: the game's own mods (below). Changes here apply when you press
  Play.
- Options:
  - Full screen: fills the screen, with black bars at the sides so the
    picture keeps its shape. F11 or Alt+Enter switches at any time, in
    the game as well.
  - Disc image, Game folder, Saved games folder: change them here. A new
    disc image builds the game again ("Build now"). A new game folder is
    used as it is if it already has the game, and built otherwise; the
    old one is left as it was, so delete it yourself to free the space.
    A new saved games folder does not take your saves with it: copy them
    across yourself. "Open folder" shows the current one.
    Once built, the game no longer needs the disc image.
- About: credits and licenses.

On a laptop with two graphics chips, the launcher asks Windows for the
faster one.

Mods
----
The same settings are in the game: MODS on the title screen, or Mods in
the pause menu. Both places change the same settings, and they are kept
for next time.

- Controls
  - Movement: Original (the game's own: left and right turn you on the
    spot), Turn and Run, Aim and Run, or Strafe. Every style but
    Original moves the camera with the right stick.
  - Free Camera: the right stick moves the camera with the original
    controls too.
  - Look Up/Down: Normal (push up to look up) or Inverted (the game's).
  - Bumper Flips: the bumpers flip left and right, both together flip
    back; the map and the timer move to the D-pad.
- Display
  - Frame Rate: 60, or 30 (every other frame shown; the game runs at the
    same speed).
  - Aspect: 4:3, or 16:9 (more to the sides, not a stretch; the window
    takes the 16:9 shape).
  - Field of View: the game's own, or 60 to 100 degrees.
  - HUD: shown or hidden. HUD Size: 50% to 100%.
- Enhancements
  - Resolution: the game's own 480 lines up to 4K. Higher is sharper and
    needs a faster graphics card.

Controls
--------
An Xbox-style controller is recommended. Without one, the keyboard
stands in for a controller while the game window has focus:

    Left stick        W A S D         Right stick       I J K L
    D-pad             arrow keys      Start / Back      Enter / Esc
    A  B  X  Y        Space  Backspace  F  R
    Black / White     G / T           Triggers          Q (left) / E (right)
    Stick clicks      Z (left) / C (right)

In the launcher's menus: mouse, keyboard, or a controller (D-pad or left
stick to move, A to choose, B to go back). On the Mods page, left and
right change the selected row.

Where things are kept
---------------------
%LOCALAPPDATA%\GunValkyrieRecomp\
    settings.ini   the disc image and folders you chose, and full screen
    logs\          launcher, build and game logs; please include the
                   newest ones with any bug report
    game\          the extracted game and the build, unless you choose
                   another game folder (delete it to rebuild)
    saves\         saved games and gv_mods.ini (the Mods settings),
                   unless you choose another saved games folder

Close the game window to quit (Alt+F4 in full screen).
