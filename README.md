# Sly 4 on PC

An unofficial Windows port of *Sly Cooper: Thieves in Time*. The PS3 game code is translated to C++ ahead of time and compiled for the PC, the same idea as [Unleashed Recompiled](https://github.com/hedge-dev/UnleashedRecomp) and [Zelda 64: Recompiled](https://github.com/Zelda64Recomp/Zelda64Recomp).

**There are no game files here.** You build the port on your own PC from your own copy of the game. Please don't ask for game files or share them in the issues.

- [Does it work?](#does-it-work)
- [What you need](#what-you-need)
- [Setup](#setup)
- [Playing](#playing)
- [Known problems](#known-problems)
- [Questions](#questions)
- [Working on it](#working-on-it)
- [Credits](#credits)

## Does it work?

Mostly, but it isn't finished, and nobody has played it from start to finish yet.

What has been tested is every job, minigame, free world and hideout, in short automatic runs at 1080p. They hold about 60 fps on a Ryzen 5 3600 with an RTX 3060. Film scenes run at 30, like on the PS3. Saving, sound and controllers work.

The next goals are a full automatic playthrough at 60 fps, then 90 and 120. The faster modes stay off until it's clear that they don't break anything in the game. [PLAN.md](PLAN.md) has the details.

## What you need

- 64-bit Windows 10 or 11
- A CPU with AVX2 and a graphics card with a Vulkan 1.3 driver
- About 20 GB of free space, most of it for your copy of the game
- The USA disc version, **BCUS98247**. Other regions have different code and don't work yet.
- [Git for Windows](https://git-scm.com/download/win), CMake, Ninja and Python 3:

```
winget install Git.Git Kitware.CMake Ninja-build.Ninja Python.Python.3.12
```

## Setup

**1. Copy your disc.** You need the complete `PS3_GAME` folder from your own disc on your PC.

**2. Get the two program files.** The code on the disc is encrypted, and this project has no tool to decrypt it. If you use [RPCS3](https://rpcs3.net) with your own disc copy and the PS3 system software installed, it can do that under *Utilities > Decrypt PS3 Binaries*. You need these two:

| Decrypt this | Save it as |
|---|---|
| `PS3_GAME/USRDIR/EBOOT.BIN` from your disc | `work/EBOOT.elf` |
| `dev_flash/sys/external/libsre.sprx` from the system software | `work/firmware/libsre.prx` |

**3. Run the setup** in Git Bash:

```bash
git clone https://github.com/ridwanc12/sly4-port.git
cd sly4-port
mkdir -p work/firmware      # put the two files from step 2 in here
tools/setup.sh "D:/path/to/your/PS3_GAME"
```

It checks your files, downloads the compiler and two free libraries, translates the game and builds it. If something is missing it tells you what, and you can just run it again. On a Ryzen 5 3600 the whole thing takes less than 10 minutes.

Everything made from your copy stays in folders that git ignores. Don't upload those folders or the finished program, because they contain the game's code.

## Playing

Start `Play Sly 4.cmd`, which the setup puts in the main folder.

Any controller that SDL knows should work, including PlayStation and Xbox ones. The keyboard works too:

| Keys | PS3 |
|---|---|
| W A S D | Left stick |
| I J K L | Right stick |
| X, C, Z, V | Cross, Circle, Square, Triangle |
| Q, E and R, T | L1, R1 and L2, R2 |
| F, G | L3, R3 |
| Arrows | D-pad |
| Enter, Space | Start, Select |
| Esc | Quit |

The picture is 1920x1080. For another size, change `--scale 1.5` in the `.cmd` file: 1 is the PS3's 1280x720, 2 is 2560x1440, 3 is 4K. Only 1080p has been tested properly.

## Known problems

- The game froze once in episode 2 during a test. It hasn't happened again, and the cause isn't certain.
- A new visual effect can cause a very short pause the first time it shows up. After that it's stored.
- There is no settings menu yet, and part of the log is in Portuguese.

If you find something else, open an issue with your PC's specs, where in the game it happened and the text from the window. Please don't attach files from the game.

## Questions

**Is this an emulator?** Not really. The game's code runs as a normal Windows program. The parts of the PS3 around it, like the system functions and the graphics chip, are replaced by new code. One system module from your own PS3 software is translated along with the game.

**Can I download a finished version?** No. A finished build contains the game's code, so everyone has to make their own.

**Will the European or Japanese version work?** Not at the moment.

**Linux or Steam Deck?** Not planned right now.

## Working on it

`tools/build.sh` builds, and `tools/check.sh` runs the tests and compares the translated CPU code against slower reference versions. The other scripts are listed in [PLAN.md](PLAN.md#tools). The [docs](docs) folder explains how the parts work, mostly in Portuguese.

The setup installs a commit check that rejects game files, and GitHub runs the same check. This project is MIT licensed, so please don't copy code from RPCS3, which is GPL.

## Credits

- [Matheus Vieira](https://github.com/mvieira-hub/sly4-port) wrote the original recompiler and runtime. This project continues from there, with the full history.
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego Gutierrez smooths the edges.
- [SDL](https://libsdl.org) handles the window, sound and controllers, and [LLVM MinGW](https://github.com/mstorsjo/llvm-mingw) by Martin Storsjö compiles everything.
- The [RPCS3](https://rpcs3.net) team, for documenting how the PS3 works.

The code is under the [MIT license](LICENSE), and SMAA has [its own](runtime/gpu/smaa/LICENSE.txt).

Sly Cooper belongs to Sony Interactive Entertainment, and the game was made by Sanzaru Games. This is a fan project with no connection to either of them. More in the [legal notice](DISCLAIMER.md).
