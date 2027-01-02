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

- **Without a cap, all 42 jobs run above 120** (104 places in normal play, median of each, measured on 2027-01-01 with the correct game speed): 25 places at 130 to 165 fps and 79 above 165. The slowest 1 % of the frames in the 18 slowest places take 8 to 11 ms.
- **On 2026-12-31 the slowest place ran at 78 fps, now at 130.** The steps since then are better SPU code and the build that is tuned with counts from play.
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
| 1 | Cheaper SPU transfers and block searches | part of the SPU runtime cuts of inFAMOUS 2. Done here: copies without locks and a faster search for code |
| 2 | Heaviest SPU jobs as C++ with AVX2, equal byte for byte | inFAMOUS 2: 45 to 54 fps on 4 cores |
| 3 | Better order and spread of the SPU jobs, so that the main thread waits less | Ascension-R: 17 to 32 % more |
| 4 | Keep vertices that do not change on the card, skip repeated state | Killzone: 13 to 15 % less graphics thread time |
| 5 | Hot functions of the main thread as C++ | Drakengard 3: 72 to 114 fps with 250 functions |
| 6 | Geometry work on the graphics card and fewer draw calls | inFAMOUS 2: 27 to 56 % more, on an i5-13600K |
| 7 | A build tuned with a recorded play session | Killzone: 94 to 98 fps together with registers in local variables. Done here with `tools/tune.sh`, 10 % less time for a frame |

The results come from other games and other PCs. They do not add up. Killzone went from 108 to 129 fps when the processor stopped waiting for the graphics card at each frame. This program already works that way, so that gain is not open here. Picture effects that run on the SPUs, such as MLAA, move to the graphics card where a scene needs it.

## A higher speed must not change the game

The game was made for at most 60 frames per second, and it ran at 30 to 60 on the PS3. Its logic takes the real length of a frame almost everywhere. The places that do not were found in four ways: by reading each formula that makes a new value from the old one and a constant, by running the same key presses at 30, 60, 120 and without a cap, by a search of the whole memory in all 68 jobs for values that grow with the number of frames (`--rate-scan`, `tools/play/ratescan.py`), and by programs that follow each value through the code: one finds values that come from themselves and a fixed factor, one reads the formula at each of the 53,000 places that store a decimal number, another records which code pushes bodies in consecutive frames (`--push-log`). All corrections are in `runtime/kernel/frame_rate.cpp` and do nothing at 60:

| What counted frames | Effect at 120 | Now |
|---|---|---|
| The shortest step of the game logic is 1/60 s | the whole game ran at double speed | the limit is lifted |
| The smoothing helpers count every frame as at least 1/60 s (101 calls: cameras, steering in the air, turning) | twice as much steering in the air, a faster camera | the part for the real length of the frame |
| Steps in ping-pong, turn of the costume viewer | double speed | scaled with the length of the frame |
| A fixed number makes up for the damping of the camera body, right for 60 only | the camera turned 6 % too fast | the number for the real length of the frame |
| Code without a step at hand advances the state machine of an object by 0.0167 s (59 of 88 calls, four of them in the main loop) | these objects ran at double speed | the real step, if it is shorter |
| A value keeps a fixed part in each frame: memory of touched walls, direction and ground of large enemies, distance of enemies to each other, objects on a path, cameras, shakes and brakes in minigames (24 constants, 4 calls that blend two places or turns, one camera and one minigame with their own correction) | the value settled in half the time | the same part for each 1/60 s |
| A turn by a part of the way in each frame, with the part stored in the object | twice as fast | the same part for each 1/60 s |
| Fixed steps of 1/60 s: legs of large enemies, menus while the game stands still, particles after a collision | double speed | scaled with the length of the frame |
| The springs and dampings of a rope count the part steps of its movement, not their length | ropes hang about a quarter less | the strength for the real length of a part step, the sag is within 3 % for most ropes and 7 % for the longest |
| A body that attracts others pushes each of them in every frame, and breaks the loose ones that are near (a minigame) | loose bodies were pulled twice as hard, and broke sooner | both happen 60 times in a second for loose bodies. Characters get every push, because their speed is set again in each frame |
| Each group of places for enemies gets one try in every frame, until it has enough of them | a level of episode 4 began with twice as many enemies | one try for each frame of the original |
| The physics may change the speed of a character by at most 0.5 m/s in each frame | walls and other bodies brake a character twice as fast | the limit for the real length of the frame |
| The cost of an ability while its button is held | twice the cost | scaled with the length of the frame |
| Three cameras of minigames, an object that goes to its place, three rings | twice as fast | the part for the real length of the frame |
| The physics pushes a body out of the ground with a speed that depends on the number of steps, and nothing holds the body of the character during a film | the body floated up and the character was 0.9 m in the air after the film | the body goes back to its place when the film ends |
| The progress of a roller uses a target that is one step away | 41 % longer | the step of a frame at 60, used in part |

The original shows films, and the first second of a level after a film, at 30 pictures a second and all else at 60. So a correction of this table for work that happens once in a frame counts frames of 1/30 s there and of 1/60 s in play.

The random generator was checked too: 256 draws in 168 functions. In play, the functions that draw once in each frame are emitters that multiply with the length of the frame, the noise of lamps and picture filters, and a choice from a list. No event of the game has a fixed chance in each frame that matters, the largest difference is a wait of two frames before a choice.

The height of a jump depended on the length of the first frame too, because the game moves first and adds gravity after that: 2.10 m at 30, 2.02 m at 60, 1.98 m at 120. Above 60 a launch now gets a little more speed, so that the curve is the one of 60 (2.02 m at 120 and without a cap).

A speed above 60 is offered only if all these checks pass. Until then it stays off in the program. `tools/play/motion.sh` compares the movement, `tools/play/goaltimes.py` the scenes and goals.

| What can break | Check against 60 | Result so far at 120 |
|---|---|---|
| Movement and physics | The same recorded input gives the same distance, speed, jump height and fall time | the same: jumps 2.02 m at both, the same brake at walls (13.0 and 12.9 m/s in a second), and the path of a run changes evenly from 30 to 165 without a step at 60 |
| Timers and scripts | Goal timers, doors, patrols and waves take the same number of seconds | the goals of jobs 0 to 11 take the same time within 0.25 s, one goal of job 4 has to run again with the corrected tool. The other jobs are open |
| Button input | Short presses, double jumps and quick button scenes accept the same time window | open |
| Enemies and bosses | Sight, attacks and damage over time are the same for each second | the first boss fight is the same: each state within 0.05 s, each hit within 0.08 s. The paths of other enemies are open |
| Minigames | The same input gives the same result | in pictures most are the same. 64 and 65 are the same in numbers too, 66 is under test with its corrections |
| Film scenes, animation and sound | Same length, and the sound stays in step. Films run at 30 by design | two long films have the same length, sound and place of the character at the end. The others are open |
| Progress | The automatic play finishes every goal that it finishes at 60 | jobs 0 to 11 |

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
