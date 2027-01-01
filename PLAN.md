# Plan

**Goal:** all of Sly 4 on PC with correct behaviour, then as fast as this PC allows. The reference PC has a Ryzen 5 3600 (6 cores), an RTX 3060 and a 165 Hz monitor.

The work has two stages (decided on 2026-12-28):

1. **The whole game works** from the start to the end at 1920x1080 and 60 frames per second, or fairly close to 60.
2. **Then it gets faster,** as far as it goes, without a fixed number as the target. The slowest scenes come first.

## Where the time goes

Two of the slowest places, the start of job 14 and the fourth goal of job 1, at 1080p without a cap and with a moving player. Measured on 2027-01-01 with the tuned program. The time of the card is from another heavy scene on 2026-12-28:

| Part of a frame | Time | Limit at 60: 16.7 ms | Limit at 120: 8.3 ms | Limit at 165: 6.1 ms |
|---|---|---|---|---|
| Complete frame | 7.3 and 6.8 ms | fits | fits | too much |
| Main thread, own work | about 4 and 5 ms | fits | fits | fits |
| Main thread, waits | about 3.5 and 1.8 ms | fits | fits | too much on top of its own work |
| SPU work, all threads together | 28 and 25 ms, at most 5.5 ms for one thread | fits | fits | at the limit |
| Graphics thread, draws and copies | 3.9 and 3.7 ms | fits | fits | fits |
| Graphics card, 1920x1080 | 4.1 to 4.2 ms | fits | fits | fits |

What this means:

- **Without a cap, all 42 jobs run above 120** (103 places in normal play, median of each, measured on 2027-01-01): 26 places at 135 to 165 fps and 77 above 165. The slowest 1 % of the frames in the 18 slowest places take 8 to 11 ms.
- **On 2026-12-31 the slowest place ran at 78 fps, now at 135.** The steps since then are better SPU code and the build that is tuned with counts from play.
- **No part alone fills a frame.** The main thread waits for the SPUs and the graphics thread in many short steps. More speed needs shorter chains between the threads, not only faster code.
- **The program still holds 60**, because the game is not yet proven to play the same above it.

## The translation method

On 2026-12-28 each part was compared with the other PS3 ports and toolkits: the ps3recomp family (inFAMOUS 2, Drakengard 3, Killzone, Ratchet, God of War) and XenonRecomp. The times are from the same code of this game, translated by both methods and run side by side.

| Part | Best method | Result for us |
|---|---|---|
| Main processor code (PPU) | Registers in local variables, as the other ports do, plus an analysis of the whole program that leaves out stores nobody reads | Changed. 36 busy functions need about 0.65 of the time before. That is as fast as ps3recomp, which leaves out some exact float rules that we keep. The whole game gains only about 4 % in the heavy scene: 7 pairs of runs, 5 of them faster, and single runs differ by more than that |
| SPU code | Translated blocks that jump directly to each other | Kept. As fast as whole functions (87.5 and 90 microseconds for the same work). Loops with all their blocks in one function made a frame 3 % slower |
| SPU floats | Round toward zero, as the console does | Changed. It was to the nearest number, as in RPCS3 |
| Memory access | Direct, without a check at each access | Kept. The others check each access |
| Graphics | Own Vulkan renderer | Kept |
| Proof | Every function against an interpreter, a build with wrong values in the registers that are left out, then the game itself | Kept and extended |

RPCS3 and AnyPS3 are GPL and this project is MIT, so their code is not used. Another language such as Rust would not make the translated code faster, because the same compiler backend makes the machine code.

## Milestones

Each one has a check that runs without a person.

### 1. Own repository
Builds from this folder, and all accuracy checks pass. *Check:* `tools/check.sh` shows 0 different, and one scene runs as fast as before.

## Stage 1: the whole game works

### 2. 60 in the whole game
At 1920x1080, or fairly close to 60. A few short pauses go on a list and do not stop the work.
- Draw at 1.5 times the size of the console and compare the pictures with 720p.
- Measure all 42 jobs at 1080p with edge smoothing. Done on 2026-12-31: all of them hold 60.
- Remove the pause at the first use of a picture effect. The driver needs up to 80 ms to prepare one while the game waits. The program keeps what it has seen and prepares it at the next start. The automatic play collects the full list, so that it is ready before the first game.
- Look at minigames, hideouts and free roaming, which are not part of the jobs.

*Check:* five places in each of the 42 jobs hold 60, with clean sound, and the same scenes look right.

### 3. Automatic play of the whole game
Walks through all goals of the 42 jobs in story order with one save file, then the minigames, hideouts and free roaming. It finds stops, falls out of the world, black pictures and missing sound. Its results at 60 are the reference for stage 2. *Check:* a report with one row for each goal at 60. A small version of it is used from milestone 2 on.

### 4. A comfortable program
Borderless window, settings, controller with vibration and correct button pictures, saves, local trophies, crash report, and a setup that builds the game from the disc copy of the player and prepares all picture effects. *Check:* from an empty folder to the title without a manual step.

## Stage 2: as fast as possible

### 5. The same game at any speed
See "A higher speed must not change the game" below. This comes before the work on speed. *Check:* the automatic play finishes every goal at the higher speed, and all checks against 60 pass.

### 6. Faster, slowest scenes first
Measure all jobs without a cap and record where the time goes in the slowest scenes. That decides which method comes first, not the order in the table. Repeat until the methods that are left gain almost nothing. Report the slowest 1 % and the longest frame, not only the mean. Generated frames between real ones are an option at the end, they cost some input delay.

One change at a time, old and new program in turn. A change stays only if it is faster and all checks show 0 different.

| Number | Method | Result in other ports |
|---|---|---|
| 1 | Cheaper SPU transfers and block searches (branch `wip/spu-transfers`) | part of the SPU runtime cuts of inFAMOUS 2 |
| 2 | Heaviest SPU jobs as C++ with AVX2, equal byte for byte | inFAMOUS 2: 45 to 54 fps on 4 cores |
| 3 | Better order and spread of the SPU jobs, so that the main thread waits less | Ascension-R: 17 to 32 % more |
| 4 | Keep vertices that do not change on the card, skip repeated state | Killzone: 13 to 15 % less graphics thread time |
| 5 | Hot functions of the main thread as C++ | Drakengard 3: 72 to 114 fps with 250 functions |
| 6 | Geometry work on the graphics card and fewer draw calls | inFAMOUS 2: 27 to 56 % more, on an i5-13600K |
| 7 | A build tuned with a recorded play session | Killzone: 94 to 98 fps together with registers in local variables. Done here with `tools/tune.sh`, 10 % less time for a frame |

The results come from other games and other PCs. They do not add up. Killzone went from 108 to 129 fps when the processor stopped waiting for the graphics card at each frame. This program already works that way, so that gain is not open here. Picture effects that run on the SPUs, such as MLAA, move to the graphics card where a scene needs it.

## A higher speed must not change the game

The game was made for at most 60 frames per second. Code that counts frames and not time runs too fast above that. Summaries of the RPCS3 wiki name wrong button inputs and softlocks above 60, but this is not confirmed here. A speed above 60 is reached only if all these checks pass. Until then it stays off in the program.

| What can break | Check against 60 |
|---|---|
| Movement and physics | The same recorded input gives the same distance, speed, jump height and fall time |
| Timers and scripts | Goal timers, doors, patrols and waves take the same number of seconds |
| Button input | Short presses, double jumps and quick button scenes accept the same time window |
| Enemies and bosses | Sight, attacks and damage over time are the same for each second |
| Minigames | The same input gives the same result |
| Film scenes, animation and sound | Same length, and the sound stays in step. Films run at 30 by design |
| Progress | The automatic play finishes every goal that it finishes at 60 |

Each fault gets one of two answers. The place that counts frames gets the real time, or the logic stays at 60 and only the picture is shown more often. If the faults do not end, the whole game logic stays at 60 and the program makes the pictures in between, which costs some input delay.

## Rules

- Never commit anything that comes from the game or the firmware: `generated`, `work`, `out`, `data` and programs are ignored by git.
- No code from RPCS3 (GPL). This project is MIT.
- One game at a time on the PC. Several together reset the graphics driver.
- Measure speed only on a quiet PC, each variant more than once.
- No story spoilers in documents, commits or the tracker. Write "episode 3, job 4".

## From nothing

```bash
tools/build.sh conf    # without generated code this builds the translator
build/rel/sly4_recomp.exe emit --eboot work/EBOOT.elf --out-dir generated/ppu
build/rel/sly4_recomp.exe emit --prx work/firmware/libsre.prx --base 0x0F000000 --name libsre --out-dir generated/fw_libsre
tools/play/spu_emit.sh
tools/build.sh conf
```

`work/spu` holds the 10 SPU programs of the disc program (`tools/spu_extract.py`).

## Tools

| Command | Use |
|---|---|
| `tools/build.sh [conf]` | Build, `LIGHT=1` while a game runs on the PC |
| `tools/check.sh [SEED]` | All accuracy checks, about a minute |
| `tools/tune.sh` | Plays six places, counts which way the code goes, and builds the program again with these counts |
| `tools/play/run.sh NAME SECONDS [options]` | One hidden run |
| `tools/play/tourplaces.sh NAME JOB...` | Five places in each job with the sound, about 100 s for a job |
| `tools/play/story.sh NAME [LAST]` | The whole story on one save, with every goal, goes on after a crash |
| `tools/play/walk.sh NAME JOB...` | All goals of single jobs, `walkreport.py` sums them up |
| `tools/play/monkey.sh NAME SEED SECONDS PLACE...` | Random play in free worlds, hideouts and jobs |
| `tools/play/cover.py GENERATED FILE...` | Which functions of the game the tests have reached, from a build with `SLY4_GEN_COVER` |
| `tools/play/allocs.py PROGRAM FOLDER A B` | Which code holds more memory in minute B than in minute A, from a run of `sly4_alloc.exe` (`ninja -C build/rel sly4_alloc`) |
| `tools/play/abv.sh PLACE NAME=EXE...` | Speed limit of two programs at the same place |
| `python tools/tracker.py` | Makes the progress page again |
