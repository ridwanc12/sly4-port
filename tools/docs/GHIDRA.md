# Ghidra with the program of the game

`tools\run_ghidra.ps1` runs Ghidra 12.1.4 without a window in Docker (image `eclipse-temurin:21-jdk`). Unpack Ghidra and set `GHIDRA_HOME` to its folder.

```powershell
.\tools\run_ghidra.ps1 import                       # reads the program, applies the map, analyzes it (about 4 minutes)
.\tools\run_ghidra.ps1 export registry:0x0055902c prefix:Sly4_Register_ prefix:Sly4_Chunk_ refs:0x00AF0EB8
```

| Command | What it does |
|---|---|
| `import` | makes `work\ghidra_proj\Sly4.gpr`, which also opens in the window of Ghidra |
| `export` | writes one decompiled `.c` for each function to `work\ghidra\export\`, and an `index.md` with callers and callees |

What `export` accepts:

| Word | Selects |
|---|---|
| `prefix:NAME` | functions whose name starts with NAME |
| `0xADDR` | the function at this address |
| `callers:0xADDR` | the function and all that call it |
| `refs:0xADDR` | all code that uses this address |
| `registry:0xADDR` | the table of blocks and functions (`registry.md`), and the names `Sly4_Chunk_*` and `Sly4_Register_*` |
| `name:0xADDR=Name` | gives the function a name, which stays in the project |
| `func:0xADDR` | makes a function here if the analysis did not. Together with `0xADDR` it is written too |

`Unable to resolve constructor` during the analysis is an instruction of the Cell that Ghidra does not know, such as `lvlx`. The function ends there for Ghidra. The disassembler of `tools/ppc` can read it:

```powershell
docker run --rm -v "${PWD}\PS3_GAME:/game:ro" sly4-ppc:1 powerpc64-linux-objdump -d -M cell --start-address=0xA64C78 --stop-address=0xA65170 /game/USRDIR/EBOOT.elf
```

## In the window of Ghidra

This needs Java 21 or newer on Windows. The project of the Docker way has everything below already, just open it with **File, Open Project**.

1. **Change for the PS3, before the import.** The register `r2` points to a table with global data (the TOC) and never changes between functions. Without this change the decompiled code around it is confusing. Open `Ghidra\Processors\PowerPC\data\languages\ppc_64_32.cspec` and add `<register name="r2"/>` in the block `<unaffected>`.
2. **Import.** Choose the language `PowerPC:BE:64:A2ALT-32addr`, which is hidden until "Show Only Recommended" is off. Answer "No" to the analysis.
3. **Map.** Add `tools\ghidra` in **Window, Script Manager** and run `Sly4ApplyMap.java` with the folder `work\eboot`, the result of `eboot_scan.py`. It sets `r2 = 0xF50800`, makes the 24,172 functions, and names the 251 imports and the functions that register blocks.
4. **Analysis, Auto Analyze** with the default options.

## Where to start

### How the engine reads `.san` files

Each block has a function, registered with `Sly4_RegisterChunkHandler(tag, &function, ...)` at `0x0055902C`. The tag is a little-endian number of 32 bits: `TEXR` is `0x52584554`. The functions `Sly4_Register_*` only register, and the 144 functions `Sly4_Chunk_<TAG>` read the blocks.

| Function | Address | Block |
|---|---|---|
| `Sly4_Chunk_FORM`, `_PLAT`, `_PROF` | `0x007A50B4`, `0x007A50D4`, `0x007A5208` | container and profile |
| `Sly4_Chunk_TEXR`, `_TXRH` | `0x0051D210`, `0x0051D4B4` | texture and its header |
| `Sly4_Chunk_TGTF` | `0x005399CC` | GTF data |
| `Sly4_Chunk_MESH`, `_SMSH` | `0x00525E40`, `0x00524500` | model and its parts |

They read each field with a function that also gets the name of the field, so the decompiled code explains the structures: `FUN_005643c4` reads a u8, `FUN_00564340` a u16, `FUN_005642ac` a u32 and `FUN_00569c10` a string. `TXRH`, for example, has `ver`, `nameHash`, `width`, `height`, `depth`, `bpp`, `type`, `name`, `packBufOfst` and `packBufSize`.

### Scripts (XMLB)

| Function | Address | What it does |
|---|---|---|
| `Sly4_Xmlb_Open` | `0x004FAF10` | changes the file extension to `.xmb` and opens the file, so the originals were probably `.xml` |
| `Sly4_Xmlb_LoadFromStream` | `0x004FACCC` | reads the file, compares the first bytes with `"XMLB"` and sets the pointers of the roots |
| `Sly4_Xmlb_RelocateElement` | `0x004FABB4` | turns offsets into pointers, element by element |

The change for `r2` and the choice of the language come from Ps3GhidraScripts.
