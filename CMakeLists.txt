# SPDX-License-Identifier: MPL-2.0
# BaiserPortableGE: the PSP's GE and display, for any PSP recomp runtime.
#
# The library target is named `psprecomp` (its file is baiser_ge), so that
# BaiserPortableRenderer, which looks for psprecomp's headers and target under
# BPR_PSPRECOMP_DIR, builds against this folder unchanged.
cmake_minimum_required(VERSION 3.16)
project(BaiserPortableGE VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(psprecomp STATIC
    src/ge.c
    src/display.c
    src/render.c
    src/mem.c
)
set_target_properties(psprecomp PROPERTIES OUTPUT_NAME baiser_ge)
target_include_directories(psprecomp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# /utf-8: the sources' comments are UTF-8. -ffp-contract=off: a fused
# multiply-add changes the software rasterizer's results, which
# BaiserPortableRenderer checks the GPU against bit for bit.
if(MSVC)
    target_compile_options(psprecomp PRIVATE /W3 /utf-8)
    target_compile_definitions(psprecomp PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(psprecomp PRIVATE -Wall -Wextra -Wno-unused-parameter -ffp-contract=off)
endif()
if(UNIX)
    target_link_libraries(psprecomp PUBLIC m)
endif()

# Only when this is the top-level project, not a host's subdirectory.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    enable_testing()
    foreach(t test_raster test_host)
        add_executable(${t} tests/${t}.c)
        target_link_libraries(${t} PRIVATE psprecomp)
        if(MSVC)
            target_compile_options(${t} PRIVATE /utf-8)
            target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
endif()
