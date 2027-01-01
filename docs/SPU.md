# The six helper processors (SPU)

The PS3 has six small processors for games. Each has 128 registers of 128 bits, 256 KiB of its own memory (local store) and gets data only by copies (DMA). The game uses them for unpacking files, geometry, sound, physics and videos.

Sony's library SPURS hands out the work. It is not rewritten here. The module `libsre.prx` from your own PS3 software is translated like the game and runs as it is.

## Programs come and go

The code of the PPU is fixed, but programs of an SPU are copied into its memory while the game runs, often to the same place. So the translator works on **checked blocks**:

- A block goes from an entry address to the first instruction after which the code never continues.
- Each translated block knows the bytes that it was made from. It runs only if the local store has exactly these bytes at this place.
- A block does not depend on its address, because the game loads the same job at many positions.
- Code without a block runs in the interpreter.

`spu-emit` finds the programs in three sources:

| Source | How |
|---|---|
| `EBOOT.elf` and `libsre.prx` | `tools/spu_blocks.py` knows the places of the programs, and the translator follows them from there |
| The 10 complete SPU programs in the EBOOT | `tools/spu_extract.py` writes them to `work/spu` |
| A recording | `--spu-cache FILE` saves each block that the interpreter had to run |

A block that was found stays in a small cache for each SPU. It is valid until the page of the local store changes.

## Registers that nobody reads again

A block keeps the registers of the SPU in registers of the PC, and has to write them back when it ends. The compilers for the SPU spread their values over all 128 registers, so most of what a block has changed is never read again. `recomp/emit/spu_flow.cpp` follows each program from block to block and finds the registers that are still read after each way out. The block stores only these, and only the first word of a register where nothing needs the other three.

- The code is taken as it is, also where it does not follow the calling convention.
- A jump or a call to an address from a register can read everything.
- A caller that is not known reads the result and the registers that a function has to keep. Results in more registers than that are only read by callers that are known.
- A function with variable arguments stores all registers that could hold one. What a function called before it left in them is not an argument.
- If the same block is in more than one program, a register counts as soon as one of them reads it.
- A block that is in none of the programs stores everything.

A build with `SLY4_GEN_POISON=ON` writes a wrong value into each register, and each part of one, that is left out. The game must run as before.

## Numbers that are not vectors

The SPU has only registers of 16 bytes. An address, a counter or a single byte is in the first word of one, and the code loads and stores whole registers around it. As vectors of the PC these are slow. So the translator also asks which bytes of each result are needed (`recomp/spu/spu_demand.cpp`), and uses a shorter form from `runtime/cpu/spu_narrow.h` where it can:

- Where only the first word is needed, and no vector instruction uses it, ordinary integer operations compute it.
- A load with a rotation after it, which brings one element to the front, becomes a load of this element.
- A `shufb` with the control of `cbx`, `cwx` and the like becomes an insertion of one element.
- An instruction whose result nobody needs is left out.

A store still writes all 16 bytes. A load of 16 bytes right after a store of a part of them has to wait on the PC.

## What an instruction does

`runtime/cpu/spu_semantics.h` has one inline function for each instruction, for the interpreter and for the translated blocks. The unpacker of the game proves the interpreter: 2,000 packed blocks from `Sly4.psarc` come out equal to a normal zlib. `sly4_spudiff` compares each translated block with the interpreter from random states. At each channel instruction a device of the test reads and changes the whole local store, as a copy could. A word of a register may differ only if the block left it as it was. The unit tests compare each shorter form with the interpreter.

The numbers of an SPU are special, and the game depends on it:

- There is no infinity and no NaN in single precision. `0x7FFFFFFF` is the largest number. The physics starts a search with it, and the culling of triangles uses it as a mask.
- Results are rounded toward zero, and tiny numbers are zero. The PC does the same in this mode (`SpuFloatMode`).
- `frest` and `fi` give an estimate that is slightly too small, also for 1.0. The edge smoothing of the game needs that.

## Memory that is shared

- `getllar` and `putllc` change 128 bytes as one step. The atomic instructions of the PPU take the same lock for each line of 128 bytes (`cpu/guest_atomic.h`).
- `putllc` writes only the bytes that the SPU changed. The PPU may write other bytes of the same line with normal stores at the same time. Without this, the task queue of the physics lost entries and the game stopped.
- A copy goes in steps of 16 bytes, so that no other thread sees half of a command.
- An SPU that waits for a change of a line sleeps until somebody writes to it.
- A block tells the compiler that only it uses the local store, so that values stay in registers. This is not true at a channel instruction, which can start a copy, and on each new turn of a loop, which can wait for another thread. There `share_ls` finishes all stores and makes the block load again.

`runtime/kernel/spu_thread.cpp` has the threads and groups, `runtime/cpu/spu_channels.cpp` the copies, mailboxes, signals, timers and interrupts.

## Loops written by hand

The hottest loops of the geometry code (skin, normals, projection and culling) also exist as AVX2 code in `runtime/cpu/spu_native_edge.cpp`, and the two loops that find the outline of a body for its shadow in `spu_native_shadow.cpp`, and the loop that looks for objects behind something large in `spu_native_occlusion.cpp`. They are 2.5 to 13 times as fast as the translated code. `spu_native_list.inl` has the address, the size and a checksum of the original code and the registers that are still needed after it. The loop is used only if the checksum is right. It gives a case back to the translated code (`SPU_NATIVE_DECLINE`) if the input is not what it was written for.

The result must be equal in the whole local store and in these registers:

- `--spu-native check,N,DIR` compares one of N calls with the interpreter while the game runs.
- `--spu-native capture,DIR` saves inputs, and `sly4_spunative DIR` compares them and measures the gain. The files hold data of the game, so they never go into git.

## Finding a fault

| Option | Use |
|---|---|
| `--spu-interp` | Runs all SPU code in the interpreter |
| `--spu-profile` | Shows where the SPUs spend their time |
| `--dump-spu-ls DIR` | Writes the memory and registers of each SPU at the end |
| `--spu-ls-watch LSA` | Logs each block after which this word changed |
| `--watch-line ADDR` | Logs each atomic write and each copy to a line of 128 bytes |
| `--verify-zlib` | Compares everything that the SPUs unpack with a normal zlib |
