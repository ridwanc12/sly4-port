add_executable(sly4_tests
    test_main.cpp
    test_guest_memory.cpp
    test_loader.cpp
    test_ppu_decoder.cpp
    test_analysis.cpp
    test_emitter.cpp
    test_interpreter.cpp
    test_kernel.cpp
    test_spu.cpp
    test_spu_flow.cpp
    test_spu_semantics.cpp
    test_spu_thread.cpp
    test_rsx.cpp
    test_pad_input.cpp
    test_pad_motion.cpp
    test_button_pictures.cpp
    test_settings.cpp
    test_message_dialog.cpp
    test_save_check.cpp
    test_save_list.cpp
    test_trophies.cpp
    test_frame_rate.cpp
    ../app/pad_input.cpp
    ../app/settings.cpp
)
# The SPU semantics take the same forms as in sly4_cpu.
target_compile_options(sly4_tests PRIVATE -mfma -mavx2)
target_link_libraries(sly4_tests PRIVATE sly4_runtime sly4_ppu sly4_analysis sly4_cpu sly4_kernel)
target_link_options(sly4_tests PRIVATE -static -static-libgcc -static-libstdc++ -mconsole)
set_target_properties(sly4_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# Vector forms of the PPU and SPU instructions against a lane by lane reference, and the
# float forms of the translated PPU code against the exact ones.
foreach(check ppu_float ppu_vector ppu_vector_translated spu_vector)
    string(REPLACE _translated "" source ${check})
    add_executable(sly4_${check} vectorcheck/${source}_check.cpp)
    if(check MATCHES "ppu_float|translated")
        target_compile_definitions(sly4_${check} PRIVATE SLY4_PPU_TRANSLATED)
    endif()
    target_compile_options(sly4_${check} PRIVATE -frounding-math -fno-fast-math -ffp-contract=off -mfma -mavx2)
    target_link_libraries(sly4_${check} PRIVATE sly4_cpu)
    target_link_options(sly4_${check} PRIVATE -static -static-libgcc -static-libstdc++ -mconsole)
    set_target_properties(sly4_${check} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endforeach()

# One function of the original with chosen inputs, for the comparison with a rewrite.
add_executable(sly4_callfn callfn/callfn.cpp)
target_link_libraries(sly4_callfn PRIVATE sly4_runtime sly4_ppu sly4_cpu)
target_link_options(sly4_callfn PRIVATE -static -static-libgcc -static-libstdc++ -mconsole)
set_target_properties(sly4_callfn PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# The same with the compiled code of the game.
if(TARGET sly4_gen)
    add_executable(sly4_callfn_gen callfn/callfn.cpp)
    target_compile_definitions(sly4_callfn_gen PRIVATE CALLFN_COMPILED)
    target_link_libraries(sly4_callfn_gen PRIVATE sly4_gen sly4_runtime sly4_ppu sly4_cpu)
    target_link_options(sly4_callfn_gen PRIVATE -static -static-libgcc -static-libstdc++ -mconsole)
    set_target_properties(sly4_callfn_gen PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()
