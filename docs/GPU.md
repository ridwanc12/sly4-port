# The graphics chip (RSX)

The game writes commands into a ring in main memory. On the console the graphics chip reads them. Here a thread does it (`runtime/rsx`) and draws with Vulkan (`runtime/gpu`).

| File | Use |
|---|---|
| `rsx/rsx_core.cpp` | Reads the ring: jumps, waits, copies, the change to the next picture |
| `rsx/rsx_state.cpp` | Holds all registers of the chip and explains their bits |
| `gpu/rsx_vk.cpp` | Draws: surfaces, textures, vertices, fixed state |
| `gpu/rsx_vp.cpp`, `gpu/rsx_fp.cpp` | Translate vertex and pixel programs |
| `gpu/rsx_texture.cpp` | Decodes textures |
| `gpu/depth_pass.cpp` | Copies depth on cards that need another way than NVIDIA |
| `gpu/shader_store.cpp`, `gpu/effect_list.cpp` | Keep and prepare the pipelines |
| `gpu/vulkan_context.cpp` | The window and the last step to the screen |
| `kernel/hle_cell_gcm.cpp` | The part of the graphics library that is in the system of the console |

An SPU often writes parts of the command ring. A jump of a command to itself means "wait here", and the SPU replaces it when its part is ready.

## Programs

A vertex or pixel program becomes SPIR-V directly, without a shader language in between. `spirv.h` is a small builder for that. Constants in a pixel program are part of its code, and the game changes them all the time, so they go into a buffer and the program is recognised without them. All 541 programs of the game can be translated.

Preparing a pipeline takes the driver 20 to 80 ms, too long during play. So the program keeps each one that it has seen in `data/shaders` and prepares them at the next start. `tools/effects.py` makes a first list at the setup from the files of the game and `tools/effects.txt`, which holds only settings and checksums.

## Pictures in memory

On the PS3 the graphics chip and the processors share memory. Here a picture is on the graphics card, and copies back to main memory are slow. The renderer knows which copy is new:

- After drawing, the card has the new one. It is copied back only if somebody reads that memory.
- The pages of such a picture are write protected. If the game writes there, the picture is loaded again.
- A copy from picture to picture stays on the card, for colour and for depth. The summary at the end of the log counts the "reads from the GPU". More than a few in a run mean that a copy takes the slow way.
- Depth that is read as a colour is converted on the card.
- Many cards have no 24-bit depth or cannot copy depth in another size. There a small draw or compute shader does the same work. `--basic-depth` uses this way on every card, for tests.
- Shadows need two more rules of the PS3. A depth offset keeps a surface from shadowing itself, and depth bounds keep the near and the far shadows apart. The slope of the offset and the width of lines grow with the scale of the picture.
- A clear only touches the scissor area.
- Textures stay on the card for the next use. With more than 2400 of them or more than 1 GiB, the ones that rested longest go. The summary in the log shows the highest numbers.
- A texture is decoded again only if Windows says that its pages were written and its checksum changed (`memory/write_watch.h`).

## Vertices that stay the same

Vertices are decoded on the card, which needs a copy of their data. In the scene with the most objects that was 21 MB for each frame, and 19 MB of it was the same as before. So the card also has a mirror of the PS3's video memory (`gpu/vertex_mirror.h`):

- A page of 4 KB comes into the mirror when it stayed the same for four frames in which it was drawn. From then on draws use the mirror and nothing is copied.
- Such a page rests (`rest_pages` in `memory/guest_memory.h`): it is write protected, so the first write to it, by any thread, is noticed before it lands. The page then leaves the mirror. A page that changes often needs more frames each time.
- A page comes back only when the card is done with its old contents.
- Indices of resting pages are kept in the byte order of the card, together with their smallest and largest value.
- Textures rest too. A texture at rest needs no question to Windows in each frame.

## Larger pictures

`--scale 1.5` makes each surface 1.5 times as large: 1280x720 becomes 1920x1080. Addresses and sizes stay as the game knows them. Only the Vulkan pictures and the coordinates change.

## Smooth edges

The game smooths edges on the SPUs, which needs two copies through main memory for each frame. `kernel/edge_smoothing.cpp` leaves that work out, and the card does it with SMAA (`gpu/smaa.cpp`) at the same moment of the frame. `--smoothing spu` uses the original way.

## Brightness

The brightness setting of the game goes to the video output of the PS3. `gpu/brightness.cpp` does the same on the card with the finished picture, and only when the setting is not in the middle. `tools/shaders.sh` compiles its shader.

## Button pictures

The game draws the buttons from a few textures. `gpu/button_pictures.cpp` recognises them by a checksum and changes them to fit the controller: the names of an Xbox controller, and the right stick in place of a tilted PS3 controller. The new letters and sticks are drawn by the code, so there is no picture of the game in this repository.

## Finding a fault

| Option | Use |
|---|---|
| `--dump-frames DIR,N,F` | Writes every Nth picture from picture F on. `DIR,s2` writes one each 2 s of game time at a place of `--warp` |
| `--rsx-capture N,FILE` | Writes all commands of picture N with their names |
| `--rsx-timeline` | Logs long waits and each new picture with the time |
| `--timeline` | Records what each thread does. `tools/play/timeline.py` draws it |
| `--validation` | Turns on the checks of Vulkan |
