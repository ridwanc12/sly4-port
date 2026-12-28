# Plan

**Goal:** all of Sly 4 at 1920x1080 as fast as possible, with correct behaviour. The speed grows in steps: 60 frames per second in the whole game, then 90, then 120, then more. The work for a higher speed starts only after the speed before it is reached. The reference PC has a Ryzen 5 3600 (6 cores), an RTX 3060 and a 165 Hz monitor.

## Where the time goes

A heavy scene of episode 2, player at rest, without a cap. Parts measured on 2026-12-26, the complete frame and the card on 2026-12-28:

| Part of a frame | Time | Limit at 60: 16.7 ms | Limit at 90: 11.1 ms | Limit at 120: 8.3 ms |
|---|---|---|---|---|
| Complete frame | about 11.3 ms (85 to 91 fps) | fits | at the limit | too much |
| Main thread, own work | 6.5 ms | fits | fits | fits |
| Main thread, wait for a chain of SPU jobs | 4 ms | fits | at the limit together with its own work | too much on top of its own work |
| SPU work, all threads together | 40 ms, 6.7 ms for each of 6 threads | fits | fits | fits only if it is spread well |
| Graphics thread | 5.6 ms | fits | fits | fits |
| Graphics card, 1920x1080 | 4.1 to 4.2 ms, 3.3 to 3.6 ms at 1280x720 | fits | fits | fits |

What this means:

- **60 has room in this scene.** What is left for 60 is to measure the other jobs and to remove pauses.
- **90 is close in this scene.** Heavier scenes are not known yet.
- **1080p costs almost nothing here.** Two runs of each size overlap (87 to 90 fps at 720p, 85 to 91 at 1080p). So all steps are measured at 1080p.
- **120 needs about 25 % less time for each frame.** Most of it is the wait for SPU jobs, and there are known methods for that.
- **165 with only real frames is not proven.** The main thread alone needs more than the whole 6.1 ms.

## Milestones

Each one has a check that runs without a person.

### 1. Own repository
Builds from this folder, and all accuracy checks pass. *Check:* `tools/check.sh` shows 0 different, and one scene runs as fast as before.

### 2. 60 in the whole game
At 1920x1080, or fairly close to 60. A few short pauses go on a list and do not stop the work for 90.
- Draw at 1.5 times the size of the console and compare the pictures with 720p.
- Measure the 15 jobs that are left at 1080p, then the other 27 again at 1080p.
- Remove the pause at the first use of a picture effect. The driver needs up to 80 ms to prepare one while the game waits. The program keeps what it has seen and prepares it at the next start. The automatic play collects the full list, so that it is ready before the first game.
- Look at minigames, hideouts and free roaming, which are not part of the jobs.

*Check:* five places in each of the 42 jobs hold 60, with clean sound, and the same scenes look right.

### 3. Automatic play of the whole game
Walks through all goals of the 42 jobs in story order with one save file, then the minigames, hideouts and free roaming. It finds stops, falls out of the world, black pictures and missing sound. It comes before 90, because its results at 60 are the reference for each higher speed. *Check:* a report with one row for each goal at 60. A small version of it is used from milestone 2 on.

### 4. 90 in the whole game
- **Same game first:** see "A higher speed must not change the game" below. This comes before the work on speed.
- **Speed:** the first methods of the list below, only as far as the slowest jobs need them.

*Check:* all 42 jobs hold 90 at 1080p, and all checks for the same game pass at 90.

### 5. 120 in the whole game
The rest of the list. *Check:* all 42 jobs hold 120 at 1080p, and all checks for the same game pass at 120. Report the slowest 1 % and the longest frame, not only the mean.

One change at a time, old and new program in turn. A change stays only if it is faster and all checks show 0 different.

| Order | Method | Result in other ports |
|---|---|---|
| 1 | Cheaper SPU transfers and block searches (branch `wip/spu-transfers`) | part of the SPU runtime cuts of inFAMOUS 2 |
| 2 | Heaviest SPU jobs as C++ with AVX2, equal byte for byte | inFAMOUS 2: 45 to 54 fps on 4 cores |
| 3 | Better order and spread of the SPU jobs, so that the main thread waits less | Ascension-R: 17 to 32 % more |
| 4 | Whole SPU functions as one C++ function | Drakengard 3: SPU code 2 to 5 times faster |
| 5 | Keep vertices that do not change on the card, skip repeated state | Killzone: 13 to 15 % less graphics thread time |
| 6 | Let two frames overlap | Killzone: 108 to 129 fps |
| 7 | Hot functions of the main thread as C++ | Drakengard 3: 72 to 114 fps with 250 functions |

The results come from other games and other PCs. They do not add up. Picture effects that run on the SPUs, such as MLAA, move to the graphics card where a scene needs it.

### 6. A comfortable program
Borderless window, settings, controller with vibration and correct button pictures, saves, local trophies, crash report, and a setup that builds the game from the disc copy of the player and prepares all picture effects. *Check:* from an empty folder to the title without a manual step.

### 7. More than 120
Real frames as far as possible, up to the 165 Hz of the monitor. If the main thread stays the limit, show generated frames between real ones, as an option. This costs some input delay.

### 8. Short test by a person
About ten places that open with one click, with one sentence for what should be visible.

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
| `tools/play/run.sh NAME SECONDS [options]` | One hidden run |
| `tools/play/tourplaces.sh NAME JOB...` | Five places in each job with the sound, about 100 s for a job |
| `tools/play/abv.sh PLACE NAME=EXE...` | Speed limit of two programs at the same place |
| `python tools/tracker.py` | Makes the progress page again |
