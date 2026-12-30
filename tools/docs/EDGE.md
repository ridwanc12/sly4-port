# Characters: the format PlayStation EDGE

Models with a skeleton (characters and moving objects) do not use `MVTX` and `MIDX`. They have `MHDR` and `MEDG`, in the format of Sony's EDGE library, which the SPUs unpack. `tools/edge.py` reads it, and `san2gltf.py` uses that.

It was checked with one level (606 segments, 512 models, 39 skeletons): 98.7 % of the triangles face the same way as their normals. For models without a skeleton it is 99.8 %.

## Skeleton

From `Sly4_Chunk_SKHD` and `Sly4_Chunk_BONS`. The block `GEOB` has a `SKEL`, which has `SKHD` and `BONS`.

`SKHD` is `u8 ver`, `u32 numBones`. `BONS` has `numBones` entries of 76 bytes, little-endian:

| Field | Type |
|---|---|
| `nameHash` | `u32` |
| `parentNameHash` | `u32` |
| `xBasis` | `vec3` |
| `zBasis` | `vec3` |
| `position` | `vec3` |
| `name` | `char[32]` |

- The hash leads to the parent.
- The positions are absolute, in the pose at rest, and y = z × x.
- In glTF each bone is a node with inv(parent) × world, and its `inverseBindMatrix` is inv(world).

## `MEDG`

From `Sly4_Chunk_MEDG` at `0x0054A490`.

```
u32 numSegments (LE)
for each segment:
  u16 x14 (LE): indexesSizes[2], spuVertexesSizes[6] (2 streams x 3),
                skinMatricesByteOffsets[2], skinMatricesSizes[2],
                skinIndexesAndWeightsSizes[2]
  u32 rsxOnlyVertexesSize, u32, u32
  16 bytes EdgeGeomSpuConfigInfo (BE):
     u8 flags, u8 cmdHole, u8 inputFmt, u8 inputFmt2, u8 outputFmt, u8 deltaFmt,
     u8 indexesFlavor<<4 | skinningFlavor (always 0x32), u8 skinMatrixFmt,
     u16 numVertexes, u16 numIndexes, u32 indexesOffset
  data: align16(indexes) + align16(stream 0) + align16(stream 1)
        + bone numbers and weights + stream for the RSX only
```

### Streams

| Stream | Content |
|---|---|
| 0, `inputFmt` 0 | position, `f32 x3` (BE) |
| 0, `inputFmt` 7 | position in 32 bits, 11:11:10 with sign (x bits 0 to 10, y 11 to 21, z 22 to 31), × `MHDR.vtxScale` |
| 1 | normal, sometimes with tangent and binormal, 11:11:10 with sign, one `u32` each |
| Skin | 4 × (`u8` weight, `u8` bone number in this segment), the weights add up to 255 |
| RSX only | color `u8 x4` and UV `half x2` (BE) |

With `inputFmt` 7, 500 of 503 segments are inside their bounding sphere.

The bone number k of a segment becomes `off0 + k` if `k < n0`, else `off1 + (k - n0)`. Here `off = skinMatricesByteOffsets / 48` and `n0 = skinMatricesSizes[0] / 48`, because a matrix has 48 bytes. As a check: points that belong to one bone only are 0.15 away from it on average, and 0.84 from a random bone.

59 segments of `inputFmt` 0 in all 87 levels have less than 12 bytes for each point in stream 0. This is another layout that is not known yet. They are skipped and counted.

## Packed indexes (flavor 3)

From the SPU code of the game, which is part of the program: the unpacker is at `0x00D5F4B0` and its caller at `0x00D5FCD0`. The caller checks for flavor 2 or 3 in the upper half of byte 6 of the configuration.

```
u16 numExplicit, u16 base, u16 maskBytes, u8 explicitBits, u8 0
mask (maskBytes)  1 bit for each index, highest bit first:
                  1 = index from the list, 0 = next new point (a counter)
2 bits/triangle   3 = new triangle (3 indexes);
                  0, 1, 2 = shares the edge (p2,p0), (p1,p2), (p0,p1) of the triangle p before it
                  and is (edge[1], edge[0], index)
(next whole byte) numExplicit values of explicitBits bits:
                  index[i] = (value[i] - base) + index[i - 8]
```

The last step has eight series that take turns (the loop at `0xD5F934` adds vectors of 8 numbers). In small models "value - base" looks right, because the first 8 values do not depend on others.

## Tools

| File | What it does |
|---|---|
| `tools/spu_extract.py` | takes the SPU programs out of the game's program |
| `tools/spu/disasm_range.sh` | disassembles a part of the SPU code |
| `tools/spu_funcs.py` | splits it into functions with a summary for each |
| `tools/spu_find.py` | looks for a pattern of instructions |
| `tools/edge_probe.py`, `tools/edge_solve.py`, `tools/edge_samples.py` | the experiments that led to this format |
