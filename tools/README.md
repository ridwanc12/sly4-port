# Tools for the files of the game

These scripts read the files of your own copy of the game: archives, textures, models, animations, scripts and the program itself. The port does not need them. They helped to understand how the game works, and they are useful for mods. The scripts to play and test the port are in `tools/play`, see [PLAN.md](../PLAN.md).

All of them run in Docker (image `sly4-tools:1`, Python 3.11 with capstone and Pillow). `run.ps1` connects the folders like this:

| In the container | In this folder | Access |
|---|---|---|
| `/game` | `PS3_GAME` | read only |
| `/tools` | `tools` | read only |
| `/work` | `work` (results) | read and write |

```powershell
.\tools\run.ps1 <script.py> [options]
```

## 1. Unpack the archive: `psarc.py`

```powershell
.\tools\run.ps1 psarc.py list --filter '*.xmb'
.\tools\run.ps1 psarc.py extract --filter '/levels/*' --filter '/scripts/*'
```

The files go to `work/psarc/` with the same folders as in the archive. A file that is already there with the same size is skipped. Without `--filter` it unpacks everything, about 20 GB, of which 11 GB is sound (`.xvag`).

`psarc_inventory.py` lists the whole archive by folder and file type, with the first bytes of each type:

```powershell
.\tools\run.ps1 psarc_inventory.py /game/USRDIR/Sly4.psarc
```

## 2. Textures to DDS: `texr2dds.py`

```powershell
.\tools\run.ps1 texr2dds.py /work/psarc/Levels/Arabia --png
.\tools\run.ps1 texr2dds.py /work/psarc/GUI --info
```

- It goes through the blocks (`FORM` > `PROF` > `TEXR` > `TXRH` + `TGTF`), reads the GTF and writes one `.dds` for each texture with its original name. A PNG as a preview is optional.
- The whole game has 49,981 textures, all DXT1 or DXT5. Only the header changes, so nothing is lost.
- There is code for formats without compression (A8R8G8B8, R5G6B5 and others). It is not tested, because the game has none.

## 3. Scripts to XML or JSON: `xmlb2json.py`

```powershell
.\tools\run.ps1 xmlb2json.py /work/psarc/Scripts --format xml --names-map /work/names.tsv --unknown /work/unknown.tsv
```

The format, also described at the top of the script:
- It is a tree of elements of 24 bytes with a hashed name, parent, children and attributes.
- An attribute is the hash of its name and the offset of its value.
- A string has its hash and its text.

The hash is `h = h*31 + c` over the text in capitals, like `String.hashCode` in Java. The names come from a dictionary: known words, the parts of all strings of the game, pairs of such parts, and extra lists (`--names`). With the strings of the program (`--names /work/eboot/strings.txt`) 85 % of the names are known. The others look like `h_XXXXXXXX`.

The loader of the game (`Sly4_Xmlb_LoadFromStream`, `0x004FACCC`) confirms the layout. The field `+4` of an element is its text, which 5,253 elements have. At `0x14` is a list with the offsets of the roots.

The values have no type, so they are shown like this:

| Prefix | Meaning |
|---|---|
| (none) | a string, if its hash is right |
| `u:` | integers of 32 bits |
| `f:` | floats |
| `x:` | raw bytes in hexadecimal |

Small values can have two meanings: `u:0` can also be the float 0.0 or a "no".

## 4. Map of the program: `eboot_scan.py`

It needs the decrypted program, which the setup of the port writes to `work/EBOOT.elf`.

```powershell
.\tools\run.ps1 eboot_scan.py --elf /work/EBOOT.elf
```

The results are in `work/eboot/`:

| File | Content |
|---|---|
| `summary.txt` | sections, value of the TOC (r2), numbers |
| `functions.csv` | entries of `.opd` and targets of `bl` |
| `imports.csv` | module, NID and address of each imported function |
| `syscalls.csv` | each `sc` with its number in `r11` and its function |
| `tag_xrefs.md` | code that uses `TEXR`, `MESH`, `MATL`, `SBKF`, `GINS` and others |
| `strings.txt` | strings of the data sections, for `xmlb2json.py --names` |

It finds the use of a block name in three ways: the four letters as a constant (`lis` + `ori` or `addi`, in both byte orders), the address of a string (`lis` + `addi`, or `addi rX, r2, d`), or an entry of the TOC that points to the string.

What it finds in this game:
- 24,172 functions;
- 251 imports from 20 modules, 241 of them with a name. The names come from `data/ps3_nid_candidates.txt` and count only if the SHA-1 of the NID is right;
- 376 `sc` instructions;
- one function for each block of the `.san` files.

## 5. Ghidra without a window: `run_ghidra.ps1`

```powershell
.\tools\run_ghidra.ps1 import
.\tools\run_ghidra.ps1 export registry:0x0055902c prefix:Sly4_Chunk_
```

- `import` applies the map of `eboot_scan.py` and analyzes the program in about 4 minutes.
- `export` writes the decompiled code and the table of the 144 functions that read blocks (`work\ghidra\export\registry.md`).

More in [docs/GHIDRA.md](docs/GHIDRA.md).

## 6. Disassembler for the Cell: `tools/ppc` and `tools/spu`

Ghidra and capstone do not know `lvlx`, `lvrx`, `stvlx` and `stvrx`. The image `sly4-ppc:1` has the objdump of binutils 2.35, which does (`-M cell`). `tools/spu` has the same for the SPU.

```powershell
docker build -t sly4-ppc:1 tools\ppc
docker run --rm -v "${PWD}\PS3_GAME:/game:ro" -v "${PWD}\tools\ppc:/s:ro" sly4-ppc:1 sh /s/opcode_stats.sh
```

`opcode_stats.sh` counts the PPU instructions: 2.8 million, of 315 kinds, and 103 kinds are 99 % of all. The recompiler is described in [docs/RECOMP.md](../docs/RECOMP.md).

## 7. Shaders: `cgbin_info.py`

```powershell
.\tools\run.ps1 cgbin_info.py
```

It lists the 541 files of `System/Shaders.Zip` in `work/shaders/`: `summary.csv`, one `.json` with the parameters of each shader, and its code as `.ucode`.

- 326 are vertex shaders (`.vpo`, profile `sce_vp_rsx`) and 215 are fragment shaders (`.fpo`, profile `sce_fp_rsx`). The source code is not on the disc, but the names of the parameters are.
- Together they have about 10,700 vertex and 11,500 fragment instructions. The longest fragment shader has 249.
- There are about 200 families of materials. 45 vertex shaders have a skeleton, 7 fragment shaders write the depth, none uses `KIL`.

How the port translates them is in [docs/GPU.md](../docs/GPU.md).

## 8. Models and levels to glTF or OBJ: `san2gltf.py`

```powershell
.\tools\run.ps1 san2gltf.py /work/psarc/Levels/Paris/Hideout/All_Combined.san.cooked --obj
.\tools\run.ps1 san2gltf.py /work/psarc/Levels/Paris --mode meshes
```

The results are in `work\models\<Area>_<Level>_<file>\`: the `.gltf` with its `.bin`, the textures as PNG, and with `--obj` one `.obj` and `.mtl` for each model.

| Mode | Content |
|---|---|
| `--mode scene` (default) | the level: all parts at their places (`GINS`) |
| `--mode meshes` | each model once, at the origin |
| `--mode characters` | one file for each character, with skeleton and animations |

The formats come from the code of the game (`Sly4_Chunk_MHDR`, `MVTX`, `MIDX`, `MSHH`, `GLOD`, `GINH`, `MTLH`) and from the table of vertex types at `0x00F67A54`. The details are at the top of the script.

It was checked with one level (2,767 models, 740,000 triangles, 1,025 textures, 17 s): all links by hash work, the points are inside their bounding spheres, the packed normals (11:11:10) have the length 1, and 99.9 % of the triangles face the same way as their normals. Texts on objects are readable, so the picture is not mirrored.

Two meanings are only a conclusion from the data, so the raw values are in `extras`: `blendMode` 0 is solid, 2 is transparent and 3 adds light (written as `BLEND`), and `cullMode` 2 is visible from both sides. The vertex colors are written as `_COLOR_RAW`, because many of them are data for the shader. `--vertex-colors` uses them as colors.

Characters use the format PlayStation EDGE (block `MEDG`, [docs/EDGE.md](docs/EDGE.md)), and their animations are from Havok ([docs/HAVOK.md](docs/HAVOK.md)). In all 87 levels there are 2,551 characters and objects with a skeleton, 1,730 with animations, and 20,252 clips.

Not written yet: float tracks and root motion of the animations, `inputFmt` 8 of EDGE (7 segments in each level), models for a greater distance, effects (`EINS`), lights (`LINS`) and outlines (`OUTL`).

### Viewer

```powershell
.\tools\run_viewer.ps1
```

Open `http://localhost:8765/viewer/?model=../models/Paris_Hideout_All_Combined/All_Combined.gltf`. It is a page with three.js that only your own PC can see. `.\tools\run_viewer.ps1 -Stop` ends it. The `.gltf` files also open in Blender.

| Option | Effect |
|---|---|
| `only=regex`, `hide=regex` | shows or hides parts by the name of the model or texture |
| `cam=x,y,z&tgt=x,y,z` | place and direction of the camera |
| `alpha=1` | turns the alpha test on |
| `anim=name` or `anim=number` | the animation, the first one without it |
| `t=seconds` | stops the animation at this time |

## Tests

```powershell
.\tools\run.ps1 tests/test_eboot_scan.py
```
