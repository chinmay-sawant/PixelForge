cmake_minimum_required(VERSION 3.16)

project(FrameCore
    VERSION 0.1.0
    DESCRIPTION "FrameCore multimedia engine"
    LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(FC_WERROR "Treat warnings as errors" OFF)
option(FC_BUILD_TESTS "Build tests" ON)
option(FC_BUILD_TOOLS "Build tools (fcimg) when tools/*.c exists" ON)
option(FC_BUILD_BENCHMARKS "Build benchmark (fc_bench) when benchmarks/bench.c exists" OFF)
option(FC_BUILD_FUZZ "Build fuzz targets when fuzz/*.c exists (Clang only)" OFF)
option(FC_RUN_CLANG_TIDY "Run clang-tidy if available" OFF)
option(FC_ENABLE_GPU "Build GPU backend probes (no accelerated kernels yet)" OFF)

set(FC_SANITIZERS "" CACHE STRING
    "Comma/semicolon separated sanitizers: address,undefined,thread,memory,leak (empty = none)")

# ---------------------------------------------------------------------------
# clang-tidy (optional)
# ---------------------------------------------------------------------------
if(FC_RUN_CLANG_TIDY)
    find_program(FC_CLANG_TIDY_EXE NAMES clang-tidy)
    if(FC_CLANG_TIDY_EXE)
        set(CMAKE_C_CLANG_TIDY "${FC_CLANG_TIDY_EXE}")
        message(STATUS "FrameCore: clang-tidy enabled (${FC_CLANG_TIDY_EXE})")
    else()
        message(WARNING "FrameCore: FC_RUN_CLANG_TIDY is ON but clang-tidy was not found; continuing without it")
    endif()
endif()

# ---------------------------------------------------------------------------
# Sanitizers
# ---------------------------------------------------------------------------
set(_fc_sanitizer_allowed address undefined thread memory leak)
set(_fc_sanitizers "")

if(FC_SANITIZERS)
    string(REPLACE "," ";" _fc_sanitizer_list "${FC_SANITIZERS}")
    foreach(_token IN LISTS _fc_sanitizer_list)
        string(STRIP "${_token}" _token)
        if(_token STREQUAL "")
            continue()
        endif()
        if(NOT _token IN_LIST _fc_sanitizer_allowed)
            message(FATAL_ERROR
                "FrameCore: unknown sanitizer '${_token}' in FC_SANITIZERS. "
                "Valid tokens: address, undefined, thread, memory, leak")
        endif()
        list(APPEND _fc_sanitizers "${_token}")
    endforeach()
    if(_fc_sanitizers)
        list(REMOVE_DUPLICATES _fc_sanitizers)
    endif()
endif()

if(_fc_sanitizers)
    if(MSVC)
        message(FATAL_ERROR "FrameCore: FC_SANITIZERS is not supported with MSVC; use GCC or Clang")
    endif()

    if("thread" IN_LIST _fc_sanitizers AND "address" IN_LIST _fc_sanitizers)
        message(FATAL_ERROR "FrameCore: thread sanitizer is incompatible with address sanitizer")
    endif()
    if("thread" IN_LIST _fc_sanitizers AND "memory" IN_LIST _fc_sanitizers)
        message(FATAL_ERROR "FrameCore: thread sanitizer is incompatible with memory sanitizer")
    endif()
    if("memory" IN_LIST _fc_sanitizers AND "address" IN_LIST _fc_sanitizers)
        message(FATAL_ERROR "FrameCore: memory sanitizer is incompatible with address sanitizer")
    endif()

    if("memory" IN_LIST _fc_sanitizers AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "FrameCore: memory sanitizer requires Clang (got ${CMAKE_C_COMPILER_ID})")
    endif()

    if("leak" IN_LIST _fc_sanitizers)
        if("thread" IN_LIST _fc_sanitizers OR "memory" IN_LIST _fc_sanitizers)
            message(FATAL_ERROR "FrameCore: leak sanitizer cannot be combined with thread or memory sanitizer")
        endif()
        if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
            message(FATAL_ERROR "FrameCore: standalone leak sanitizer requires Linux (got ${CMAKE_SYSTEM_NAME})")
        endif()
        if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU" AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
            message(FATAL_ERROR "FrameCore: standalone leak sanitizer requires GCC or Clang (got ${CMAKE_C_COMPILER_ID})")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Hardening probes (security fix #14, wave 8)
# Flags are added only when a check_* probe passes, so compilers or
# platforms without support skip them instead of failing the build.
# fc_apply_hardening() and fc_apply_hardening_exe() below are the only
# consumers of the FC_HAS_* results set here.
# ---------------------------------------------------------------------------
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Do not preset the FC_HAS_* results: check_* only runs when the result
# variable is undefined, and reads as false while it stays undefined on
# platforms where a probe is skipped.

if(MSVC)
    # /GS is per-target in fc_apply_hardening(). ASLR/NX link flags are
    # directory-wide here so every executable defined later gets them.
    # The static library ignores link options.
    add_link_options(/DYNAMICBASE /NXCOMPAT)
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    include(CheckCCompilerFlag)
    check_c_compiler_flag("-fstack-protector-strong" FC_HAS_STACK_PROTECTOR_STRONG)
    check_c_compiler_flag("-fstack-clash-protection" FC_HAS_STACK_CLASH_PROTECTION)

    # macOS and Windows linkers do not accept GNU ld -z / -pie flags the
    # same way, so restrict those probes to other Unix (ELF) platforms.
    # check_linker_flag() needs CMake 3.18; older versions just skip the
    # linker hardening flags. (check_c_linker_flag() only exists in
    # CMake 3.25+, so use the language form that works on 3.18+.)
    if(NOT APPLE AND NOT WIN32 AND NOT CMAKE_VERSION VERSION_LESS "3.18")
        include(CheckLinkerFlag)
        check_linker_flag(C "-pie" FC_HAS_LINK_PIE)
        check_linker_flag(C "-Wl,-z,relro" FC_HAS_LINK_RELRO)
        check_linker_flag(C "-Wl,-z,now" FC_HAS_LINK_NOW)
        check_linker_flag(C "-Wl,-z,noexecstack" FC_HAS_LINK_NOEXECSTACK)
    endif()
endif()

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
function(fc_apply_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
        if(FC_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wformat=2
            -Wconversion
            -Wsign-conversion)
        if(FC_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

function(fc_apply_sanitizers target)
    foreach(_token IN LISTS _fc_sanitizers)
        target_compile_options(${target} PRIVATE "-fsanitize=${_token}")
        target_link_options(${target} PRIVATE "-fsanitize=${_token}")
    endforeach()
    if("undefined" IN_LIST _fc_sanitizers)
        target_compile_options(${target} PRIVATE -fno-sanitize-recover=all)
    endif()
endfunction()

# Hardening compile flags (see the probe section above).
function(fc_apply_hardening target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /GS)
    elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        # MinGW runtimes do not consistently provide __stack_chk_fail or
        # the __*_chk fortified functions the compile probes accept, so
        # stack-protector/FORTIFY would fail at link time there. Skip
        # those two on Windows/non-MSVC; clash protection needs no
        # runtime symbols and stays.
        set(_fc_hardening_runtime_ok TRUE)
        if(WIN32 AND NOT MSVC)
            set(_fc_hardening_runtime_ok FALSE)
        endif()
        if(_fc_hardening_runtime_ok AND FC_HAS_STACK_PROTECTOR_STRONG)
            target_compile_options(${target} PRIVATE -fstack-protector-strong)
        endif()
        if(FC_HAS_STACK_CLASH_PROTECTION)
            target_compile_options(${target} PRIVATE -fstack-clash-protection)
        endif()
        # _FORTIFY_SOURCE needs optimization, so gate it to optimized
        # configs. This also covers multi-config generators where
        # CMAKE_BUILD_TYPE is empty. -U first clears any fortify level
        # the compiler spec may inject by default (some distros use 3).
        if(_fc_hardening_runtime_ok)
            target_compile_options(${target} PRIVATE
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-U_FORTIFY_SOURCE>"
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-D_FORTIFY_SOURCE=2>")
        endif()
    endif()
endfunction()

# Hardening link flags for executables only. MSVC executables get
# /DYNAMICBASE and /NXCOMPAT from add_link_options() in the probe section.
function(fc_apply_hardening_exe target)
    if(NOT MSVC AND NOT APPLE AND NOT WIN32 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        if(FC_HAS_LINK_PIE)
            target_link_options(${target} PRIVATE -pie)
        endif()
        if(FC_HAS_LINK_RELRO)
            target_link_options(${target} PRIVATE -Wl,-z,relro)
        endif()
        if(FC_HAS_LINK_NOW)
            target_link_options(${target} PRIVATE -Wl,-z,now)
        endif()
        if(FC_HAS_LINK_NOEXECSTACK)
            target_link_options(${target} PRIVATE -Wl,-z,noexecstack)
        endif()
    endif()
endfunction()

function(fc_apply_common target)
    fc_apply_warnings(${target})
    fc_apply_sanitizers(${target})
    fc_apply_hardening(${target})
    get_target_property(_fc_target_type ${target} TYPE)
    if(_fc_target_type STREQUAL "EXECUTABLE")
        fc_apply_hardening_exe(${target})
    endif()
    if(UNIX)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Library
# ---------------------------------------------------------------------------
file(GLOB_RECURSE FC_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")

if(NOT FC_SOURCES)
    set(_fc_empty_stub "${CMAKE_CURRENT_BINARY_DIR}/generated/fc_empty_stub.c")
    file(WRITE "${_fc_empty_stub}"
        "/* Placeholder generated by CMake because no C sources exist under src yet. */\nint fc_framecore_empty_stub;\n")
    set(FC_SOURCES "${_fc_empty_stub}")
    message(STATUS "FrameCore: no sources under src/ yet; building with an empty stub file")
endif()

add_library(framecore STATIC ${FC_SOURCES})
target_include_directories(framecore PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
fc_apply_common(framecore)

if(FC_ENABLE_GPU)
    target_compile_definitions(framecore PRIVATE FC_GPU_ENABLED)
endif()
if(UNIX AND FC_ENABLE_GPU)
    target_link_libraries(framecore PRIVATE ${CMAKE_DL_LIBS})
endif()
if(WIN32 AND FC_ENABLE_GPU)
    # fc_d3d11va.c calls D3D11CreateDevice directly (unlike the
    # dlopen-based backends), so executables need the import libs.
    target_link_libraries(framecore PUBLIC d3d11 dxgi dxguid)
endif()

find_package(Threads REQUIRED)
target_link_libraries(framecore PUBLIC Threads::Threads)

# VideoToolbox declarations use block callback types; Apple clang needs
# -fblocks to form them. Guarded to APPLE so Linux builds are unaffected.
if(APPLE)
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/fc_videotoolbox.c"
        PROPERTIES COMPILE_OPTIONS -fblocks)
endif()

# Per-file SIMD flags, picked by source-name suffix. Files matching none of
# these suffixes (including every *_neon.c on AArch64) get no extra flags.
# The glob above uses CONFIGURE_DEPENDS, so new src/simd/*.c and
# src/thread/*.c files are picked up automatically on rebuild.
foreach(_fc_source IN LISTS FC_SOURCES)
    if(_fc_source MATCHES "_avx2\\.c$")
        if(MSVC)
            set_source_files_properties("${_fc_source}" PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
        elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            set_source_files_properties("${_fc_source}" PROPERTIES COMPILE_OPTIONS "-mavx2")
        endif()
    elseif(_fc_source MATCHES "_avx512\\.c$")
        if(MSVC)
            set_source_files_properties("${_fc_source}" PROPERTIES COMPILE_OPTIONS "/arch:AVX512")
        elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            set_source_files_properties("${_fc_source}" PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512bw")
        endif()
    elseif(_fc_source MATCHES "_ssse3\\.c$")
        if(NOT MSVC AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            set_source_files_properties("${_fc_source}" PROPERTIES COMPILE_OPTIONS "-mssse3")
        endif()
    elseif(_fc_source MATCHES "_sse2\\.c$")
        # SSE2 is baseline on x86_64; only 32-bit x86 needs the explicit flag.
        if(NOT MSVC AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang"
                AND CMAKE_SYSTEM_PROCESSOR MATCHES "i386|i686")
            set_source_files_properties("${_fc_source}" PROPERTIES COMPILE_OPTIONS "-msse2")
        endif()
    endif()
endforeach()

# ---------------------------------------------------------------------------
# Tests: each tests/test_<name>.c becomes fc_<name>
# ---------------------------------------------------------------------------
if(FC_BUILD_TESTS)
    enable_testing()

    file(GLOB FC_TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.c")

    foreach(_test_source IN LISTS FC_TEST_SOURCES)
        get_filename_component(_test_name "${_test_source}" NAME_WE)
        string(REGEX REPLACE "^test_" "" _suffix "${_test_name}")
        set(_target "fc_${_suffix}")

        add_executable(${_target} "${_test_source}")
        target_link_libraries(${_target} PRIVATE framecore)
        fc_apply_common(${_target})
        add_test(NAME ${_target} COMMAND ${_target})
    endforeach()

    # C++ wrapper test (header-only framecore.hpp, C++17)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cpp_wrapper.cpp")
        enable_language(CXX)
        add_executable(fc_cpp_wrapper "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cpp_wrapper.cpp")
        set_target_properties(fc_cpp_wrapper PROPERTIES
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON)
        target_link_libraries(fc_cpp_wrapper PRIVATE framecore)
        fc_apply_common(fc_cpp_wrapper)
        add_test(NAME fc_cpp_wrapper COMMAND fc_cpp_wrapper)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tools: fcimg from tools/*.c when present
# ---------------------------------------------------------------------------
if(FC_BUILD_TOOLS)
    file(GLOB_RECURSE FC_TOOL_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.c")

    if(FC_TOOL_SOURCES)
        add_executable(fcimg ${FC_TOOL_SOURCES})
        target_link_libraries(fcimg PRIVATE framecore)
        fc_apply_common(fcimg)
    endif()
endif()

# ---------------------------------------------------------------------------
# Benchmarks
# ---------------------------------------------------------------------------
if(FC_BUILD_BENCHMARKS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/bench.c")
    add_executable(fc_bench "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/bench.c")
    target_link_libraries(fc_bench PRIVATE framecore)
    fc_apply_common(fc_bench)
endif()

if(FC_BUILD_BENCHMARKS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/bench_simd.c")
    add_executable(fc_bench_simd "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/bench_simd.c")
    target_link_libraries(fc_bench_simd PRIVATE framecore)
    fc_apply_common(fc_bench_simd)
endif()

# ---------------------------------------------------------------------------
# Fuzz targets (libFuzzer needs Clang; these get their own sanitizer flags
# instead of FC_SANITIZERS so the two never conflict)
# ---------------------------------------------------------------------------
if(FC_BUILD_FUZZ)
    file(GLOB_RECURSE FC_FUZZ_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/*.c")

    if(FC_FUZZ_SOURCES AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(WARNING "FrameCore: FC_BUILD_FUZZ requires Clang (got ${CMAKE_C_COMPILER_ID}); skipping fuzz targets")
        set(FC_FUZZ_SOURCES "")
    endif()

    foreach(_fuzz_source IN LISTS FC_FUZZ_SOURCES)
        get_filename_component(_fuzz_name "${_fuzz_source}" NAME_WE)
        set(_target "fc_${_fuzz_name}")

        add_executable(${_target} "${_fuzz_source}")
        target_link_libraries(${_target} PRIVATE framecore)
        fc_apply_warnings(${_target})
        # Fuzz targets skip fc_apply_common (sanitizer flags differ), but
        # hardening compile/link flags still apply.
        fc_apply_hardening(${_target})
        fc_apply_hardening_exe(${_target})
        target_compile_options(${_target} PRIVATE -fsanitize=fuzzer,address)
        target_link_options(${_target} PRIVATE -fsanitize=fuzzer,address)
        if(UNIX)
            target_link_libraries(${_target} PRIVATE m)
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS framecore
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/framecore"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.h")

if(TARGET fcimg)
    install(TARGETS fcimg
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
if(_fc_sanitizers)
    message(STATUS "FrameCore: sanitizers = ${_fc_sanitizers}")
else()
    message(STATUS "FrameCore: sanitizers = none")
endif()
message(STATUS "FrameCore: build type = ${CMAKE_BUILD_TYPE}")
