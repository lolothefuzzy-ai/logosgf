cmake_minimum_required(VERSION 3.20)
project(logos_codec VERSION 6.3.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(LOGOS_ENABLE_OPENMP "Enable OpenMP wave-stripe parallelism" ON)
option(LOGOS_BUILD_TESTS   "Build standalone verification tests"   ON)

find_package(Threads REQUIRED)
if(LOGOS_ENABLE_OPENMP)
    find_package(OpenMP)
endif()

function(logos_apply_compile_options target_name)
    if(MSVC)
        target_compile_definitions(${target_name} PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(${target_name} PRIVATE /W4 /WX /arch:AVX2)
        if(CMAKE_BUILD_TYPE STREQUAL "Release" OR NOT CMAKE_BUILD_TYPE)
            target_compile_options(${target_name} PRIVATE /O2)
        endif()
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Werror -O3 -march=native)
    endif()
    if(LOGOS_ENABLE_OPENMP AND OpenMP_C_FOUND)
        target_link_libraries(${target_name} PRIVATE OpenMP::OpenMP_C)
    endif()
endfunction()

# ---- Standalone Core + Container + LTP-RS Static Library ----
set(LOGOS_CORE_SOURCES
    src/core/gf_math.c
    src/core/tile_fold.c
    src/core/ibc_frame.c
    src/core/logos_simd.c
    src/core/diff_fold.c
    src/core/codec_buffer.c
    src/core/codec_v62.c
    src/container/lgs.c
    src/transport/ltp_rs.c
)

add_library(logos_core STATIC ${LOGOS_CORE_SOURCES})
target_include_directories(logos_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
logos_apply_compile_options(logos_core)

add_library(logos_core_shared SHARED ${LOGOS_CORE_SOURCES})
target_include_directories(logos_core_shared PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
set_target_properties(logos_core_shared PROPERTIES
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)
logos_apply_compile_options(logos_core_shared)

# ---- Pipeable Standalone CLI ----
add_executable(logos-cli tools/logos_cli.c)
target_link_libraries(logos-cli PRIVATE logos_core Threads::Threads)
logos_apply_compile_options(logos-cli)

# ---- Standalone Core & Protocol Verification Suite ----
if(LOGOS_BUILD_TESTS)
    enable_testing()
    add_executable(test_core_primitives tests/test_core_primitives.c)
    target_link_libraries(test_core_primitives PRIVATE logos_core Threads::Threads)
    logos_apply_compile_options(test_core_primitives)
    add_test(NAME core_primitives_and_protocol COMMAND test_core_primitives)
endif()
