# Plan

**Goal:** all of Sly 4 at 1920x1080 with 120 frames per second or more, with correct behaviour. 165 is the stretch goal. The reference PC has a Ryzen 5 3600 (6 cores), an RTX 3060 and a 165 Hz monitor.

## Where the time goes

A heavy scene of episode 2, 1280x720, player at rest, measured on 2026-12-26:

| Part of a frame | Time | Limit at 120 | Limit at 165 |
|---|---|---|---|
| Complete frame | 11.1 ms (90 fps) | 8.3 ms | 6.1 ms |
| Main thread, own work | 6.5 ms | fits | too much |
| Main thread, wait for a chain of SPU jobs | 4 ms | too much on top of its own work | too much |
| SPU work, all threads together | 40 ms, 6.7 ms for each of 6 threads | fits only if it is spread well | too much |
| Graphics thread | 5.6 ms | fits | almost no room |
| Graphics card, 720p | 4.8 ms | not known for 1080p | not known for 1080p |

What this means:

- **120 is realistic.** The frame needs 25 % less time. Most of it is the wait for SPU jobs, and there are known methods for that.
- **165 with only real frames is not proven.** The main thread alone needs more than the whole 6.1 ms. It needs native versions of many game functions, or frames that overlap.
- **1080p must be measured early.** It has 2.25 times the pixels. If the card were limited only by pixels, 4.8 ms would become 10.8 ms, which is too much for 120. The clock of the card was not recorded, so the true number can be better.

## Milestones

Each one has a check that runs without a person.

### 1. Own repository
Builds from this folder, and all accuracy checks pass. *Check:* `tools/check.sh` shows 0 different, and one scene runs as fast as before.

### 2. Two early tests
They can change the plan, so they come before the long work.
- **Game clock at 120:** play the same recorded input at 60 and 120 in a light scene. Compare distance, speed, jump height and timers from the memory of the game.
- **1080p:** draw at 1.5 times the size and measure the graphics card.

*Check:* a list of what breaks at 120, and one number for the card at 1080p.

### 3. 60 everywhere at 720p
Measure the 15 jobs that are left, find the pauses in three jobs. *Check:* five places in each of the 42 jobs hold 60, with clean sound.

### 4. 1080p
Every size in the renderer becomes the size of the console times a scale. Picture effects that run on the SPUs, such as MLAA, move to the graphics card where they are used. *Check:* pictures match the 720p version, and the card stays under 7 ms.

### 5. Fast enough for 120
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

The results come from other games and other PCs. They do not add up.

*Check:* all 42 jobs hold 120 at 1080p. Report the slowest 1 % and the longest frame, not only the mean.

### 6. Correct at 120
Find each place that counts frames and not time, and give it the real time. Film scenes run at 30 by design and need their own answer. *Check:* the automatic play gives the same values at 30, 60 and 120.

### 7. Automatic play of the whole game
Walks through all goals of the 42 jobs in story order with one save file, then the minigames, hideouts and free roaming. It finds stops, falls out of the world, black pictures and missing sound. *Check:* a report with one row for each goal. A small version of it is used from milestone 3 on.

### 8. A comfortable program
Borderless window, settings, controller with vibration and correct button pictures, saves, local trophies, crash report, and a setup that builds the game from the disc copy of the player. *Check:* from an empty folder to the title without a manual step.

### 9. 165 and more
Real frames as far as possible. If the main thread stays the limit, show generated frames between real ones, as an option. This costs some input delay.

### 10. Short test by a person
About ten places that open with one click, with one sentence for what should be visible.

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
