# Animations: Havok (`HKAF`, `HKAD`, `HKSF`)

The animations are from Havok Animation 2011.3.0-r1, as binary packfiles inside the blocks of the engine. `tools/havok.py` reads them, and `san2gltf.py --mode characters` writes them to glTF.

The 87 levels have 22,830 clips, 4,320 of them different, and all can be read (`tools/havok_survey.py` counts them). In the level that was checked, the first frame of each clip is the pose at rest of the Havok skeleton, and the movement has no jumps between blocks.

## Blocks of the engine

| Block | Content |
|---|---|
| `HKSF` | `HKSH` + `HKSD`: packfile with the `hkaSkeleton` |
| `HKAF` | `HKAH` + `HKAD`: one clip |
| `HKAH` | `u8 ver`, `char clip[64]`, `char sourceFile[64]` |
| `HKAD` | packfile with `hkaAnimationContainer`, `hkaAnimationBinding` and the animation |

## Packfile

The headers and structures are big-endian, and pointers have 4 bytes.

```
0x00  u32 57E0E057, u32 10C0C010     magic
0x10  u8 ptrSize (4), u8 littleEndian (0), ...
0x14  u32 numSections
0x28  char version[16]                "hk_2011.3.0-r1"
0x40  sections of 0x30 bytes:
      char tag[20], u32 absoluteDataStart,
      u32 localFixups, globalFixups, virtualFixups, exports, imports, end
      (offsets from absoluteDataStart)
```

| Fixup | Entry | Meaning |
|---|---|---|
| Local | `u32 src, u32 dst` | pointer inside one section |
| Global | `u32 src, u32 section, u32 dst` | pointer to another section |
| Virtual | `u32 obj, u32 section, u32 className` | start of an object and the name of its class |

The tables are filled up with `0xFF` to 16 bytes. Entries with `src = 0xFFFFFFFF` do not count.

## Classes

| Class | Fields (offset in the object) |
|---|---|
| `hkaSkeleton` | `+08` name, `+0C` `parentIndices` (s16), `+18` bones (8 bytes: name, lock), `+24` `referencePose` (`hkQsTransform`, 48 bytes) |
| `hkaAnimationBinding` | `+08` name of the original skeleton, `+0C` animation, `+10` `transformTrackToBoneIndices` (s16) |
| `hkaSplineCompressedAnimation` | see below |
| `hkaInterleavedUncompressedAnimation` | `+28` `hkQsTransform[numFrames × numTracks]`, frame by frame |

`hkQsTransform` is the position as `vec4`, the rotation `(x, y, z, w)` and the scale as `vec4`.

## `hkaSplineCompressedAnimation`

```
+0C f32 duration           +10 s32 numberOfTransformTracks   +14 s32 numberOfFloatTracks
+28 s32 numFrames          +2C s32 numBlocks                 +30 s32 maxFramesPerBlock
+34 s32 maskAndQuantizationSize                              +40 f32 frameDuration
+44 hkArray<u32> blockOffsets                                +74 hkArray<u8> data
```

`data` is little-endian on the PS3 too (`endian = 0`), other than the structures around it.

### Block

A block has `maxFramesPerBlock` frames. Its last frame is the first of the next block, so a block starts `maxFramesPerBlock - 1` frames after the one before.

```
4 bytes for each track: number format, mask of the position, of the rotation and of the scale
(at start + maskAndQuantizationSize, aligned to 4) data of the tracks: position, rotation, scale
```

| Bits of the number format | Meaning |
|---|---|
| 0 and 1 | position: 0 = 8 bits, 1 = 16 bits |
| 2 to 5 | type of the rotation |
| 6 and 7 | scale: 0 = 8 bits, 1 = 16 bits |

| Bits of the mask | Meaning |
|---|---|
| `0x01`, `0x02`, `0x04` | x, y or z does not change (one `f32`) |
| `0x10`, `0x20`, `0x40` | x, y or z is a spline |
| none | default: position 0, scale 1, no rotation |

### Position and scale as a spline

```
u16 n, u8 degree, u8 knots[n + degree + 2], align 4
for each of x, y, z: f32 min, f32 max (spline) | f32 value (no change)
n + 1 control points, each number with 8 or 16 bits
  value = min + (max - min) × q / (2^bits - 1)
align 4
```

The curve is a B-spline of this degree, computed with the algorithm of de Boor. The knots are frame numbers inside the block.

### Rotation

The same header (`n`, `degree`, knots) with the alignment of the type, then `n + 1` packed quaternions. A rotation that does not change is one quaternion.

| Type | Bytes | Alignment | Used in the game (tracks × blocks) | In `havok.py` |
|---|---|---|---|---|
| 0 `POLAR32` | 4 | 4 | 0 | no |
| 1 `THREECOMP40` | 5 | 1 | 416,569 | yes |
| 2 `THREECOMP48` | 6 | 2 | 91,866 | yes |
| 3 `THREECOMP24` | 3 | 1 | 7,730 | yes |
| 4 `STRAIGHT16` | 2 | 2 | 888 | yes |
| 5 `UNCOMPRESSED` | 16 | 4 | 0 | yes |

The types with three components leave out the largest one, which is `√(1 - x² - y² - z²)`:

- **`THREECOMP40`:** 40 bits (LE) with three numbers of 12 bits (at bits 0, 12 and 24), minus 2047, × (√½ / 2047). Bits 36 and 37 say which component is missing, and bit 38 changes its sign. The code of the game does the same (`0x00ABABD8`).
- **`THREECOMP48`:** three `u16` (LE) with 15 bits each, minus 16383, × (√½ / 16383). The missing component is `(bit 15 of y) << 1 | (bit 15 of x)`, and bit 15 of z changes its sign.
- **`THREECOMP24`:** one byte for each component with 7 bits, minus 63, × (√½ / 63). Bit 7 of byte 0 is the low bit of the missing component, that of byte 1 the high bit, and that of byte 2 changes the sign. The components are in rising order.
- **`STRAIGHT16`:** all four components with 4 bits, `(n - 7) / 7`, then scaled to length 1. Byte 0 is `x | y << 4`, byte 1 is `z | w << 4`.

The last two came from the program of the game, which still has the code that packs them. The packer for 24 bits (`0x00AB9E44`) computes `int(c × √2 × 63) + 63` and puts the bits of the missing component with `rlwinm`. The packer (`0x00AB9C8C`) and the reader (`0x00ABAE2C`) for 16 bits show the order of the four numbers. The constants 7, 63, 2047 and 16383 are in the TOC (r2 + `0x4960`). This code uses `lvlx` and `lvrx`, so it needs the disassembler of `tools/ppc`.

## From the animation to the model

The skeleton of the model comes from `BONS` ([EDGE.md](EDGE.md)), and Havok has its own. The names of the bones connect them:
- At least 90 % of the bones of the Havok skeleton must exist in `BONS`.
- It must also be almost the most similar one of the level (Jaccard index of the two sets of names, at least 90 % of the best). Without this rule, small skeletons with common names (`Root`, `Pelvis`, `Head`) fit into larger ones, and about 8,000 clips went to the wrong character.
- `transformTrackToBoneIndices` leads from the track to the Havok bone, and the name leads to the node in glTF.

The tracks are relative to the parent bone. The export writes each frame with `LINEAR`, keeps the sign of the quaternions steady, writes one key for channels that do not change, and leaves out a scale of 1.

## Not done

- Float tracks (`numberOfFloatTracks`) and root motion are ignored.
- `POLAR32` raises `NotImplementedError`. No clip of the game uses it.
- Characters whose `BONS` has other names, such as the TimeMachine, have no clips.
- The largest jumps are in bones for things in the hand (`AttachRoot`, `AttachHand_R`), which the game moves itself.
