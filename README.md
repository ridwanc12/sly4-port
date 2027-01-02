# Sly Cooper: Thieves in Time on PC

An unofficial Windows port, built from your own PS3 copy of the game. The idea is the same as in the [inFAMOUS 2 port](https://github.com/SamiEnazi/infamous2-port): your PC translates the PS3 code to C++ and compiles it into a normal Windows program, so there is no emulator running behind it.

**There are no game files here.** You build the port on your own PC from your own copy of the game.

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

A test script has finished every goal of the story, all 716 of them. It takes shortcuts and doesn't play like a person, so there can still be bugs that only show up in normal play. Every job, minigame, free world and hideout also ran at 1080p, and they hold about 60 fps on a Ryzen 5 3600 with an RTX 3060. Film scenes run at 30, like on the PS3. Saving, sound and controllers work.

Next are speeds above 60. They already run, but they stay off until it's clear that they don't change how the game plays. After that the port gets as fast as possible. [PLAN.md](PLAN.md) has the details.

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

It checks your files, downloads the compiler and a few free libraries, translates the game and builds it. If something is missing it tells you what, and you can just run it again. On a Ryzen 5 3600 the whole thing takes less than 10 minutes.

**4. Make it faster (optional).** Close your other games, then run:

```bash
tools/tune.sh
```

It plays six places of the game by itself, hidden and without sound, and notes which parts of the code run most. Then it builds the game again with these notes. This takes about 15 minutes, and afterwards a frame needs about 10 % less time.

Everything made from your copy stays in folders that git ignores. Don't upload those folders or the finished program, because they contain the game's code.

## Playing

Start `Play Sly 4.cmd`, which the setup puts in the main folder.

Any controller that SDL knows should work, including PlayStation and Xbox ones. With an Xbox controller, the game shows A, B, X and Y instead of the PlayStation buttons. The keyboard works too:

| Keys | PS3 |
|---|---|
| W A S D | Left stick |
| I J K L | Right stick |
| X, C, Z, V | Cross, Circle, Square, Triangle |
| Q, E and R, T | L1, R1 and L2, R2 |
| F, G | L3, R3 |
| Arrows | D-pad |
| Enter or Esc, Space | Start, Select |
| F1 | Settings |
| Alt+Enter or F11 | Full screen or window |
| Alt+F4 | Quit |

Some places in the game want you to tilt or shake the PS3 controller. If yours has a motion sensor, like the ones for PS4, PS5 and Switch, just do that. With any other controller, tilt with the right stick, and shake by moving it quickly from one side to the other.

F1 opens the settings and pauses the game. On a controller it's the PS or guide button, or Start while you hold Select. You can change the picture size, full screen, vsync, the volume, the vibration and the button pictures there. The same settings are in `data/settings.ini`. Only 1080p has been tested properly.

Saves and trophies stay on your PC, in the `data` folder. You can have several saves. To remove one, delete its folder in `data/hdd0/home/00000001/savedata`.

## Known problems

- The game froze once in episode 2 during a test. It hasn't happened again, and the cause isn't certain. If it freezes for you, close the game and open an issue with the file `data/freeze/log.txt`. The other files in that folder contain parts of the game, so keep them to yourself.
- A new visual effect can cause a very short pause the first time it shows up. After that it's stored.
- So far it has only run on one PC with an NVIDIA card. AMD and Intel cards should work too, but nobody has tried one yet.

If you find something else, open an issue with your PC's specs, where in the game it happened and the file `data/log.txt`. Please don't attach files from the game.

## Questions

**Is this an emulator?** Not really. The game's code runs as a normal Windows program. The parts of the PS3 around it, like the system functions and the graphics chip, are replaced by new code. One system module from your own PS3 software is translated along with the game.

**Will the European or Japanese version work?** Not at the moment.

**Linux or Steam Deck?** Not planned right now.

## Working on it

`tools/build.sh` builds, and `tools/check.sh` runs the tests and compares the translated CPU code against slower reference versions. The other scripts are listed in [PLAN.md](PLAN.md#tools). The [docs](docs) folder explains how the parts work.

The setup installs a commit check that rejects game files, and GitHub runs the same check. This project is MIT licensed, so please don't copy code from RPCS3, which is GPL.

## Credits

- Based on [sly4-port](https://github.com/mvieira-hub/sly4-port) by Matheus Vieira.
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego Gutierrez smooths the edges.
- [SDL](https://libsdl.org) handles the window, sound and controllers, [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut draws the settings menu, and [LLVM MinGW](https://github.com/mstorsjo/llvm-mingw) by Martin Storsjö compiles everything.
- The [RPCS3](https://rpcs3.net) team, for documenting how the PS3 works.

The code is under the [MIT license](LICENSE), and SMAA has [its own](runtime/gpu/smaa/LICENSE.txt).

Sly Cooper belongs to Sony Interactive Entertainment, and the game was made by Sanzaru Games. This is a fan project with no connection to either of them. More in the [legal notice](DISCLAIMER.md).
