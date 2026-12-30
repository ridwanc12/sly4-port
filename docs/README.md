# How the port works

`sly4.exe` holds the game's own code, translated from the PS3 processors to C++, and new code in place of the console around it.

| Part | What it does | Read |
|---|---|---|
| `recomp/` | Translates the program of the game to C++ on your PC. It is not needed after that | [RECOMP.md](RECOMP.md), [SPU.md](SPU.md) |
| `runtime/cpu`, `runtime/memory` | What the translated code needs: registers, instructions, the memory of the console | [RECOMP.md](RECOMP.md), [SPU.md](SPU.md) |
| `runtime/kernel` | The system of the console: threads, files, saves, sound, controller, trophies | [KERNEL.md](KERNEL.md) |
| `runtime/rsx`, `runtime/gpu` | The graphics chip, drawn with Vulkan | [GPU.md](GPU.md) |
| `app/` | The window, the settings menu and the real controller | |

One rule goes through all of it: a fast version of something is always compared with a slow and simple one, bit for bit where that is possible. `tools/check.sh` runs these comparisons.

`tools/` also has scripts that read the files of the game. They are described in [tools/README.md](../tools/README.md), mostly in Portuguese.
