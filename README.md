<!--
  gbtvg-stylized: a static recompilation toolchain for the Wii version of Ghostbusters: The Video Game
  Copyright (C) 2026 Colin Sullivan and contributors
  SPDX-License-Identifier: GPL-3.0-or-later
-->
# gbtvg-stylized

gbtvg-stylized makes a PC native version of Ghostbusters: The Video Game for the Nintendo Wii (RGQE70).
It does not ship any game files, those come from your own copy of the disc.

## How it works

The tools translate the game code from PowerPC to C. Then a C compiler makes a native program.
There is no emulator. The game logic is the original code in a different language.
The runtime replaces the Wii hardware and system software. It does the graphics, sound, disc access, saves and controls.

Our goal is a base that people can change completely, from the renderer to the game content.

## Requirements

- Your own disc image of the US game, ID RGQE70, revision 1. The installer reads ISO and WBFS.
- Windows 10 (version 1803 or later) or Linux. On Linux you also need Python 3, gcc and g++.
- About 4 GB of free disk space.
- Optional: a key file for the Wii disc. Without one, the installer uses wit to read the disc.

The release zip contains all the tools that the install needs: Python, a C compiler, wit and SDL 3.
You do not need an internet connection.

## Install

1. Download the release zip and extract it.
2. Start `gbinstall.exe`.
3. Select your disc image (ISO or WBFS).
4. Select an install folder.
5. Click Install.

The installer makes the program on your PC. For the steps and the Linux commands, see `installer/README.md`.

## What the repo contains

The repo contains tools and source code. This includes the translator, the runtime, the launcher and the installer.

The repo and its releases do not contain game code or game data. They also do not contain the Wii common key.
The installer makes the C code from your disc, on your PC.

## Licence

GPL-3.0-or-later. See `LICENSE`.
The game and its trademarks belong to their owners. This project is not related to them.
