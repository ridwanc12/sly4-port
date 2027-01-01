# Translation of the main processor code (PPU)

`sly4_recomp` reads your own `EBOOT.elf` and writes C++ files. The compiler turns them into a normal part of `sly4.exe`. Nothing is translated while the game runs.

```bash
build/rel/sly4_recomp.exe emit --eboot work/EBOOT.elf --out-dir generated/ppu
```

The result is about 24,000 functions in 82 files. `generated/` is ignored by git because it comes from the game.

## 1. Read the instructions

`recomp/ppu` decodes each 32-bit word. `ppu_ops.inc` lists all instructions of the PPU with the layout of their operands, also the vector unit (VMX) and the few instructions that only the Cell has. All 2.8 million words of the program give the same text as `objdump`.

## 2. Find the functions

`recomp/analysis/program.cpp` starts at the known entry points and follows every branch and call. Constants and tables between the functions are never reached, so they do not become code.

- `b` to the start of another function is a call at the end of a function.
- `bctr` after a certain pattern of instructions is a `switch`. The table is read and each case becomes a label.
- The small functions that jump to the system of the console (imports) become calls into `runtime/kernel`.

No invalid instruction is reached, and all jump tables of the game are known. An address that the analysis does not know would run in the interpreter.

## 3. What an instruction does

`runtime/cpu/ppu_semantics.h` has one inline function for each instruction. The interpreter and the translated code use the same functions, so both do the same. They were compared with QEMU: 195 instructions with 1,000 random inputs each, all equal. The differences that are left out are places where QEMU does not follow the manual of the processor.

## 4. Write the C++

`recomp/emit/ppu_emitter.cpp` makes one C++ function `f_XXXXXXXX` from each function of the game.

| PowerPC | C++ |
|---|---|
| Block | A label |
| Branch in a function | `goto` |
| Call | A C++ call |
| `switch` | `switch` with one `case` for each target |
| Call through a pointer | `rt::call_indirect` finds the function in a table |
| System call | `rt::syscall` |

### Registers in host registers

Each function works on a local `PPUContext c`. The compiler splits it into single values and keeps them in registers of the PC. The context `x` of the thread is only up to date where other code can see it: at a call, at the end of the function and before an instruction that leaves the translated code. The macros `LG`, `LF`, `LV`, `L_CR`... load a register from `x`, and `SG`, `SF`, `SV`, `S_CR`... store it.

`recomp/ppu/ppu_usage` tells which registers each instruction reads and writes. `recomp/emit/register_flow` follows them through the whole program and leaves out each store that no later code reads. What a function reads itself is always taken as it is, also where the code does not follow the calling rules of the console. Those rules decide only where the program does not show the answer:

- a function that is not known (an indirect call) reads its arguments, the registers that it has to keep, and what any function of the program reads at its start,
- nothing reads a volatile register after a call of such a function.

Two builds prove this:

| Build | A store that is left out | Use |
|---|---|---|
| `SLY4_GEN_BUDGET=ON` | is done all the same | `sly4_gendiff` compares all registers with the interpreter |
| `SLY4_GEN_POISON=ON` | writes a wrong value | the game must run as before, or a register was left out that something reads. This also covers the SPU code |

### Loops that wait

The game has loops that only read memory until an SPU or another thread changes it. With registers in locals the compiler sees no effect in such a loop and may remove it. So each jump back has a compiler barrier (`SLY4_LOOP`): the next turn reads memory again. It costs nothing for the registers, because `c` is not in memory. `sly4_gendiff` cannot find a missing barrier, because its budget count is an effect of its own. Only the game shows it.

### Floats

Threads that run translated code set the PC to treat tiny numbers as zero (DAZ and FTZ), which is what VMX does in the game. The scalar instructions of the PPU keep tiny numbers, so each fast form checks for them and calls an exact function in that case. The same functions do the cases where a result in single precision would be rounded twice. `sem::translated` holds the fast forms and `sem::exact` holds the forms of the interpreter. `sly4_ppu_float` and `sly4_ppu_vector_translated` compare both.

### Functions that can be replaced

`rt::replace_function` puts C++ in place of a function of the game when it is called through a pointer. For a direct call the translator has to know the address before (`EmitOptions::replaceable`). `runtime/kernel/game_fixes.cpp` uses this to correct faults of the game itself.

## 5. Compare with the interpreter

`sly4_gendiff` runs each translated function and the interpreter from the same random state and compares all registers and the memory. It needs its own build, because a counter in each block stops endless loops:

```bash
cmake -S . -B build/diff -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/llvm-mingw.cmake -DSLY4_GEN_BUDGET=ON
cmake --build build/diff
build/diff/sly4_gendiff.exe --eboot work/EBOOT.elf --cases 8 --seed 3
```

Many random states end in an invalid memory access. Those cases do not count if both sides stop. In the others, every register and every byte must be equal.

After a change in `recomp/`, run this, the poison build, and all jobs of the game once.
