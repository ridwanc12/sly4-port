# Native runtime: everything that replaces the PS3 (memory, kernel, HLE modules, GPU...).
add_library(sly4_runtime STATIC
    core/png.cpp
    gpu/effect_list.cpp
    gpu/rsx_fp.cpp
    gpu/rsx_texture.cpp
    gpu/rsx_vp.cpp
    gpu/spirv.cpp
    gpu/vertex_mirror.cpp
    gpu/vk_functions.cpp
    gpu/vulkan_context.cpp
    core/host_sleep.cpp
    core/inflate.cpp
    core/timeline.cpp
    loader/elf_loader.cpp
    loader/image_report.cpp
    loader/nid.cpp
    loader/prx_loader.cpp
    loader/spu_elf.cpp
    memory/guest_memory.cpp
    memory/write_watch.cpp
)
target_include_directories(sly4_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${VULKAN_HEADERS_DIR})
target_compile_definitions(sly4_runtime PUBLIC VK_NO_PROTOTYPES)
target_link_libraries(sly4_runtime PUBLIC SDL3::SDL3-static)

# PPU reference interpreter (phase 2c): oracle for the C++ emitter and runtime fallback.
add_library(sly4_cpu STATIC
    cpu/guest_atomic.cpp
    cpu/ppu_interpreter.cpp
    cpu/ppu_fpu.cpp
    cpu/ppu_rt.cpp
    cpu/coverage.cpp
    cpu/spu_blocks.cpp
    cpu/spu_channels.cpp
    cpu/spu_interpreter.cpp
    cpu/spu_native.cpp
    cpu/spu_native_edge.cpp
    cpu/spu_native_occlusion.cpp
    cpu/spu_native_shadow.cpp
)
target_link_libraries(sly4_cpu PUBLIC sly4_runtime sly4_ppu)
# FP results depend on the rounding mode set at run time and on IEEE flags. -mfma makes
# std::fma/fmaf the hardware fused multiply-add (MinGW's library versions round twice,
# which breaks fmadd/vmaddfp by one ulp); x86 CPUs have had FMA3 since 2013.
# -fsignaling-nans keeps x * 1.0 a multiply, as in the generated SPU code (CMakeLists.txt).
target_compile_options(sly4_cpu PRIVATE -frounding-math -fno-fast-math -ffp-contract=off ${SLY4_SNAN_FLAG} -mfma -mavx2)
set_source_files_properties(cpu/spu_native_edge.cpp cpu/spu_native_occlusion.cpp cpu/spu_native_shadow.cpp PROPERTIES COMPILE_OPTIONS "-O2")

# LV2 kernel and HLE firmware libraries (phase 3).
add_library(sly4_kernel STATIC
    kernel/guest_alloc.cpp
    kernel/hle.cpp
    kernel/hle_cell_audio.cpp
    kernel/hle_cell_fs.cpp
    kernel/hle_cell_game.cpp
    kernel/hle_cell_pad.cpp
    kernel/pad_motion.cpp
    kernel/hle_cell_savedata.cpp
    kernel/hle_cell_gcm.cpp
    kernel/hle_cell_spurs.cpp
    kernel/hle_np_trophy.cpp
    kernel/trophies.cpp
    kernel/hle_libc.cpp
    kernel/hle_sys_prx_for_user.cpp
    kernel/hle_system.cpp
    kernel/dev_tools.cpp
    kernel/boss_trace.cpp
    kernel/edge_smoothing.cpp
    kernel/frame_rate.cpp
    kernel/rate_scan.cpp
    kernel/game_fixes.cpp
    kernel/goal_trace.cpp
    kernel/player_trace.cpp
    kernel/kernel.cpp
    kernel/spurs_tasks.cpp
    kernel/memory.cpp
    kernel/message_dialog.cpp
    kernel/save_list.cpp
    kernel/save_check.cpp
    kernel/spu_thread.cpp
    kernel/sync.cpp
    kernel/syscalls.cpp
    kernel/syscalls_spu.cpp
    kernel/syscalls_sync.cpp
    kernel/vfs.cpp
    gpu/rsx_vk.cpp
    gpu/shader_store.cpp
    gpu/button_pictures.cpp
    gpu/smaa.cpp
    gpu/brightness.cpp
    gpu/depth_pass.cpp
    rsx/rsx_core.cpp
    rsx/rsx_methods.cpp
    rsx/rsx_state.cpp
)
target_link_libraries(sly4_kernel PUBLIC sly4_cpu)

set_source_files_properties(gpu/rsx_vk.cpp PROPERTIES COMPILE_OPTIONS "-mavx2")  # like the SPU code, which needs it anyway
