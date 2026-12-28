# Sly 4 on PC, static recompilation

A native Windows version of Sly Cooper: Thieves in Time. It translates the program from your own PS3 disc copy into C++ and builds it with a runtime that replaces the PS3 system: kernel, files, sound, controller, SPUs and the RSX graphics chip on Vulkan 1.3.

The goal is the whole game at 1920x1080, first with 60 frames per second, then 90, then 120 and more. The plan is in [PLAN.md](PLAN.md).

This repository contains no part of the game. You need your own disc copy (USA, BCUS98247), and everything that is made from it stays on your PC. Read [DISCLAIMER.md](DISCLAIMER.md).

## Build

1. Copy `local.env.example` to `local.env` and set the paths.
2. Put your decrypted program in `work/EBOOT.elf`, your firmware module in `work/firmware/libsre.prx`, and SDL3 with the Vulkan headers in `deps/sysroot`.
3. Translate the program, see "From nothing" in [PLAN.md](PLAN.md).
4. Run `tools/build.sh conf`, then `tools/check.sh`.

## Credits

The base is [mvieira-hub/sly4-port](https://github.com/mvieira-hub/sly4-port) by Matheus Vieira, MIT. Its history is part of this repository, and its documents are in `docs` and `docs/base`. The licence is MIT, see [LICENSE](LICENSE).

The edge smoothing on the graphics card is [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez and others, MIT, see [its licence](runtime/gpu/smaa/LICENSE.txt).
