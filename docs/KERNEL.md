# The system of the console

The game asks the PS3 for something in two ways: with a system call (`sc`) or with a function of a system library. `runtime/kernel` answers both. The first call of each function goes to the log. A function that does not exist here returns "OK" and the log says so, which shows what is missing.

## Start

`kernel.cpp` loads the program to the address where the console has it and starts the main thread with the same registers. Each library function that the game imports gets an address without code. A call to it runs C++ instead. Functions of a translated system module (`libsre.prx`) are called directly.

| Address | Use |
|---|---|
| `0x00010000` | Program and its data |
| `0x01200000` | Imports and objects of the system |
| `0x0F000000` | System modules |
| `0x10000000`, `0x30000000` | Memory that the game asks for, in small and in large pages |
| `0x40000000` | Address ranges that the game maps itself |
| `0xC0000000` | Memory of the graphics chip, 249 MiB |
| `0xD0000000` | Stacks |

The addresses are the same as on the console. The game gets the same amount of memory too.

## Threads and waiting

Each thread of the game is a thread of Windows. Mutexes, conditions, semaphores, event flags and event queues are in `sync.cpp`. Two details matter:

- An unlocked mutex goes to the thread that waits longest. Without this, one sound thread kept the lock all the time.
- A signal to all threads of a condition counts only for threads that wait at this moment. A thread that comes back at once cannot take the signal of another one.

Short sleeps use a precise timer of Windows and the last bit is spent in a loop, because Windows alone wakes up too late.

## Files and saves

| On the console | On the PC |
|---|---|
| `/dev_bdvd` | Your copy of the disc, only for reading |
| `/dev_hdd0`, `/dev_hdd1` | `data/hdd0`, `data/hdd1` |

A path cannot leave its folder. `hle_cell_savedata.cpp` does the saves. The game decides what is saved, and a save is written to a new folder that takes the place of the old one at the end. When the game wants a list of the saves, `save_list.cpp` keeps it open, the window shows it (`app/menu.cpp`), and the player chooses. Without a window, the choice is the one that the game puts first.

`trophies.cpp` reads the list of trophies from your disc copy. The unlocked ones are lines of text in `data/hdd0/home/00000001/trophy`.

## Sound

The game mixes its sound on the SPUs in blocks of 256 samples. `hle_cell_audio.cpp` takes a block every 5.3 ms, mixes 8 channels to stereo and gives it to Windows through SDL. About 40 ms wait in a queue, so that a late frame does not make a gap. A block that is late is waited for, up to 43 ms.

`--dump-audio FILE.wav` writes the sound to a file.

## Controller

`app/pad_input.cpp` reads the controller and the keyboard and makes a PS3 controller from them. The game has a dead zone of its own, so the one here is small and the movement starts from zero behind it.

The game needs the motion sensor of the PS3 controller for safes, for some minigames and in a few jobs. `pad_motion.cpp` gives it the values of a real sensor, or makes them from the right stick.

A motor of the PS3 runs until the game stops it. SDL wants a time, so the order is repeated. The vibration ends if the program hangs.

## Messages and network

The game opens messages of the console, for example for a save that it cannot read. `kernel/message_dialog.cpp` keeps the open message, the window shows it (`app/menu.cpp`), and the game gets the answer. Without a window, the first button is the answer.

There is no network. The functions of the network say so, and the game then shows its own message.

## Faults of the game

A PC is faster than the console and the threads meet at other moments. This brings out a few faults that the game always had. Others need an unusual order of play. `game_fixes.cpp` corrects them, one short function for each, with the reason next to it. The log line "fix:" says when one was used.

## Tools for tests

`--press start@30,lup@60:3` presses buttons at certain seconds. `--warp` jumps to a job, and `--goal-walk` goes through all goals of the story. `tools/play` has scripts that use them. `app/main.cpp` lists all options at the top.
