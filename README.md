# Gun Valkyrie Recompilation

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**Version 0.1.1**: an early, incomplete release, for Windows only.

A launcher that turns **your own copy** of the original Xbox game *Gun Valkyrie* (Smilebit / Sega,
2002) into a native Windows build. It uses a fork of
[xboxrecomp](https://github.com/Heromachine/xboxrecomp) to recompile the game's code into C ahead
of time, instead of emulating it one instruction at a time.

**No game data is included.** The first time you start it, it asks for your Gun Valkyrie (USA)
disc image and builds the game from that image on your own computer.

> ### ⚠️ This is early and incomplete
>
> The New Game opening and the first stage (Valley 1) play, and the title, menus, stage select and
> the demo that plays at the title screen run. Later stages have not been played through. Known
> issues in 0.1.0:
>
> - **Hitching.** Now and then the game stops for up to about a second. On the one PC we measured,
>   almost all of it was waiting for the hard disk the game was built on. A solid-state drive
>   for the game folder should help.
> - **A rare freeze at a stage's loading screen.** The picture stops. It happened once in about
>   five and a half hours of the demo looping. Save often.
> - **Rarely the game closes at startup, mostly on the first start after a build.** Start it again.
> - **The aim reticle can sit a little off target**, more so at long range and with a wider field
>   of view.
>
> It has been tested on a small number of PCs. If something goes wrong, the logs (see below) are
> the most useful thing to include in a report.

## What you need

- Windows 10 or 11, 64-bit
- A graphics card with Direct3D 11
- Your own Gun Valkyrie (USA) Xbox disc image (`.iso`)
- About 2 GB of free disk space for the one-time build (the finished game keeps about 1 GB)
- An Xbox-style controller (recommended), or a keyboard

## Running it

1. Download `GunValkyrie-Recompilation-v0.1.0-windows-x64.zip` from [Releases](../../releases)
   and extract it. Keep the whole folder together, because `GunValkyrie.exe` needs the `tools`
   folder beside it. The one-time build runs faster from a local disk than from a network share.
2. Run `GunValkyrie.exe`. If Windows warns that it is from an unknown publisher, choose
   **More info**, then **Run anyway**.
3. The first time only, choose your disc image, a game folder and a saved games folder, then
   press **Build the game**. This takes a few minutes, and it happens again once after you update
   to a new release.
4. Press **Play Game**.

The folder [launcher-win/README.txt](launcher-win/README.txt) (also inside the zip as
`README.txt`) lists every setting, the controls and where your files are kept.

## RecompLauncher

The release works with [RecompLauncher](https://recomplauncher.com): `recomplauncher.json` is at the
top of the zip. Easy Setup asks for your disc image, builds the game and starts it, and the Mods
settings show on the game's page. Everything the game keeps goes in RecompLauncher's data folder
for it. This is untested on Linux, through Proton and on the Steam Deck: the launcher and the
build tools are Windows programs.

## Mods

Settings in the game (MODS on the title screen, or Mods in the pause menu): movement styles,
free camera, look inversion, bumper flips, frame rate (60 or 30), 16:9 aspect, field of view,
HUD size, and resolution up to 4K.

## What's in the box

- `GunValkyrie.exe`: the launcher.
- `tools/`: everything the one-time build needs (a C compiler, Python, CMake, the recompiler and
  this project's sources). Nothing is downloaded.

## Building the launcher

`launcher-win/make_release.sh` assembles the release folder from this repository. It needs the
[xboxrecomp](https://github.com/Heromachine/xboxrecomp) fork at the commit named in
`config/source-manifest.json`, with the patches in `tools/patches/` applied in order.

## Logs

`%LOCALAPPDATA%\GunValkyrieRecomp\logs\` (or the logs folder under the game folder you chose).
Please attach the newest launcher, build and game logs to a bug report.

## Legal

This repository contains no game code or data from the original game. Gun Valkyrie is a trademark
of its owners; this project is not affiliated with Sega. The Windows launcher uses
[Dear ImGui](https://github.com/ocornut/imgui) (MIT) and the DSP56300 emulator library (MIT).
See About in the launcher for credits and licenses.
