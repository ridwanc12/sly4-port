set(IMGUI_SOURCES imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp backends/imgui_impl_sdl3.cpp backends/imgui_impl_vulkan.cpp)
list(TRANSFORM IMGUI_SOURCES PREPEND ${IMGUI_DIR}/)
add_library(imgui STATIC ${IMGUI_SOURCES})
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends ${VULKAN_HEADERS_DIR})
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES VK_NO_PROTOTYPES IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(imgui PUBLIC SDL3::SDL3-static)
add_executable(sly4 main.cpp menu.cpp pad_input.cpp settings.cpp sly4.rc "${CMAKE_BINARY_DIR}/gen_firmware.cpp")
target_link_libraries(sly4 PRIVATE imgui)
foreach(mod ${SLY4_FW_MODULES})
    target_link_libraries(sly4 PRIVATE sly4_gen_${mod})
endforeach()
if(TARGET sly4_gen_spu)
    target_link_libraries(sly4 PRIVATE sly4_gen_spu)
endif()
target_link_libraries(sly4 PRIVATE sly4_runtime sly4_kernel)
if(TARGET sly4_gen)
    target_link_libraries(sly4 PRIVATE sly4_gen)
    target_compile_definitions(sly4 PRIVATE SLY4_HAS_GEN)
endif()
# One self-contained .exe: no libstdc++/libgcc/winpthread DLLs next to it.
# Every thread of the game gets this stack. Translated functions need more of it than the
# console does, and only the part in use takes memory.
target_link_options(sly4 PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--stack,16777216)
# No console window. The log goes to the program that reads the output, or into the data folder.
target_link_options(sly4 PRIVATE -mwindows)
set_target_properties(sly4 PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# The same program with a count of its memory by the code that asked for it. Not part of a normal build:
# ninja -C build/rel sly4_alloc, then tools/play/allocs.py.
get_target_property(_sources sly4 SOURCES)
get_target_property(_libraries sly4 LINK_LIBRARIES)
get_target_property(_options sly4 LINK_OPTIONS)
add_executable(sly4_alloc EXCLUDE_FROM_ALL ${_sources} ${CMAKE_SOURCE_DIR}/tests/alloctrace/alloc_trace.cpp)
target_link_libraries(sly4_alloc PRIVATE ${_libraries} psapi)
target_link_options(sly4_alloc PRIVATE ${_options})
if(TARGET sly4_gen)
    target_compile_definitions(sly4_alloc PRIVATE SLY4_HAS_GEN)
endif()
set_target_properties(sly4_alloc PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
