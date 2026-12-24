# The PS Vita port of King's Field IV: the decomp's game code compiled for the Vita, with the PS2 side
# (port/) under it. See docs/port/VITA.md.
#
# Layout:
#   decomp/          git submodule of kfiv-decomp, pinned to one commit. Never edited here.
#   patches/         the port's edits to the decomp, as git diffs with paths relative to the decomp root
#                    (patches/game/<folder>.patch, patches/game/_top.patch, patches/nonmatching.patch).
#   patches32/       what the game's headers need on a 32-bit CPU, applied after patches/.
#   port/            the PS2 side: libraries, SDK stubs, the Vita's renderer, sound and system, and the program's main.
#   game/            the port's own game code (the data sections in C), compiled with the patched decomp.
#   third_party/     libraries whose source is built in.
# The same sources also build a program with no window, sound or pictures for a Mac or Linux: the unit tests and
# runs that compare the game's logic (the mac-tests and arm32-linux presets).
# At configure time the decomp's src/game and src/nonmatching are copied, the patches are applied to
# the copy, and the copy (out/<preset>/decomp_src/src/) is compiled.
cmake_minimum_required(VERSION 3.21)
# Without a preset: clang where it is installed (CC and CXX, or -DCMAKE_C_COMPILER=..., still choose)
if(NOT DEFINED CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
    find_program(KF4_DEFAULT_CC clang)
    if(KF4_DEFAULT_CC)
        set(CMAKE_C_COMPILER ${KF4_DEFAULT_CC})
    endif()
endif()
if(NOT DEFINED CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
    find_program(KF4_DEFAULT_CXX clang++)
    if(KF4_DEFAULT_CXX)
        set(CMAKE_CXX_COMPILER ${KF4_DEFAULT_CXX})
    endif()
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "The build type (the presets': RelWithDebInfo)" FORCE)
endif()
project(kf4 C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 32 bits: ARM with hardware floats only (the Vita, and Linux to test it: docs/port/VITA.md)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT KF4_ARM32)
    message(FATAL_ERROR "A 32-bit build is for ARM only (the vita and arm32-linux presets)")
endif()
if(KF4_ARM32)
    add_compile_options(-fsigned-char) # (ARM's char is unsigned; every other computer the port runs on has it signed)
endif()
if(KF4_VITA)
    set(CMAKE_DL_LIBS) # (VitaSDK has no libdl)
endif()

# ---- How the game code is compiled ---------------------------------------------------------------
# ee-gcc 2.9's behaviour where the game depends on it: no type-based alias analysis, wrapping signed
# overflow, no fused multiply-add, signed char, GCC's bit-field layout (also on Windows). Retail reads
# past the ends of some arrays on purpose and tests some pointers after using them: keep the compiler
# from optimising on either. A file's globals keep the order they are defined in, as ee-gcc laid them
# out and as clang does by itself, so gcc and clang builds have the same neighbours. Nothing known
# relies on it any more: File_Read's whole sectors no longer run past a global (port_cd_read_bytes,
# libcdvd.h), and the sanitizer build (KF4_SANITIZE) finds a read or write that crosses into the next.
# No stack protector (on by default in many Linux gccs): a save state puts back the EE threads' stacks
# in another process, whose canary is not the one their frames hold (port/platform/savestate.c).
set(KF4_GAME_FLAGS
    -fno-strict-aliasing -fwrapv -ffp-contract=off -fno-fast-math -fsigned-char -fno-common
    -fgnu89-inline -fno-delete-null-pointer-checks -fno-stack-protector)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    list(APPEND KF4_GAME_FLAGS -fno-aggressive-loop-optimizations -fno-toplevel-reorder)
endif()
# arm64 (macOS): ARM's division never traps. INT_MIN / -1 gives INT_MIN and remainder 0, as the EE's DIV does (what
# port/platform/int_divide.c's handler makes of x86's trap), but a division by zero gives 0, where ee-gcc's check before
# every division stops the PS2 (break 7) and x86 traps. The compiler puts that check before each of the game's divisions
# here, as a trap that int_divide.c reports the same way.
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    list(APPEND KF4_GAME_FLAGS -fsanitize=integer-divide-by-zero -fsanitize-trap=integer-divide-by-zero)
endif()
# The game's threads run with denormals flushed (MXCSR's FTZ and DAZ, as the EE's FPU: port/platform/
# fiber.c), which the compiler is told, or it may turn a test of a float's bits into a comparison with
# 0.0 that a denormal then passes (clang does in newlib's sqrtf). Only the code that runs there.
set(KF4_EE_FLOAT_FLAGS)
if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(KF4_EE_FLOAT_FLAGS -fdenormal-fp-math=preserve-sign,preserve-sign)
endif()
# The step-0 rules (docs/port/RULES.md) as errors: nothing may squeeze a 64-bit pointer into 32 bits
# or call a function it has not declared.
set(KF4_GAME_ERRORS
    -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=implicit-function-declaration
    -Werror=implicit-int -Werror=int-conversion -Werror=return-type)
if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    # (clang only) an address in a 64-bit integer must not be narrowed back to 32 bits without a cast
    list(APPEND KF4_GAME_ERRORS -Werror=incompatible-function-pointer-types -Werror=shorten-64-to-32
         -Wno-unused-but-set-variable -Wno-unused-variable -Wno-unused-function
         -Wno-missing-braces -Wno-parentheses-equality
         # the decomp as it is (patches/ leaves these alone): printf of a message variable, s8 for char,
         # `*/` paths in comments, arrays indexed past their declared length, tests of an array's address
         -Wno-format-security -Wno-pointer-sign -Wno-comment -Wno-array-bounds -Wno-pointer-bool-conversion
         -Wno-tautological-pointer-compare -Wno-unused-value)
endif()

# ---- Sanitizers (docs/port/README.md, "Sanitizers") -----------------------------------------------
# -DKF4_SANITIZE=address,undefined builds everything (the game, port/, ico-audio, the tests) with
# those sanitizers. Empty (the default) leaves the build as it is.
set(KF4_SANITIZE "" CACHE STRING "Build with these sanitizers (-fsanitize=...), e.g. address,undefined")
if(KF4_SANITIZE)
    # recoverable, so ASAN_OPTIONS=halt_on_error=0 can list every report of a run
    add_compile_options(-fsanitize=${KF4_SANITIZE} -fsanitize-recover=all -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${KF4_SANITIZE})
    message(STATUS "Sanitizers: ${KF4_SANITIZE}")
endif()

# ---- Compiled by what runs (docs/port/VITA.md, "Compiled by what runs") ------------------------------
# How often each branch is taken in play, counted on a Vita by tools/vita_branch_counts.sh, tells the compiler what to
# lay out and inline for. A function changed since is compiled without; another gcc's counts cannot be read.
option(KF4_BRANCH_COUNTS "Vita: count how often each branch is taken (tools/vita_branch_counts.sh)" OFF)
option(KF4_BRANCH_USE "Vita: compile by the branches' counts, cmake/vita_branch_counts.tar.xz" ON)
if(KF4_VITA AND KF4_BRANCH_COUNTS)
    # (the functions known by their number in the file: by name, a static one is known by its file's path and its line)
    add_compile_options(-fprofile-arcs -fprofile-info-section=kf4_gcov --param=profile-func-internal-id=1)
    add_compile_definitions(KF4_BRANCH_COUNTS)
    link_libraries(gcov)
elseif(KF4_VITA AND KF4_BRANCH_USE AND NOT KF4_VITA_PROFILE AND EXISTS ${CMAKE_SOURCE_DIR}/cmake/vita_branch_counts.tar.xz)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/cmake/vita_branch_counts.tar.xz)
    file(STRINGS ${CMAKE_SOURCE_DIR}/cmake/vita_branch_counts.gcc KF4_COUNTS_GCC LIMIT_COUNT 1)
    if(KF4_COUNTS_GCC STREQUAL CMAKE_C_COMPILER_VERSION)
        # beside the objects, where gcc looks for them; their hash in every command, so that new counts compile it all
        file(ARCHIVE_EXTRACT INPUT ${CMAKE_SOURCE_DIR}/cmake/vita_branch_counts.tar.xz DESTINATION ${CMAKE_BINARY_DIR})
        file(MD5 ${CMAKE_SOURCE_DIR}/cmake/vita_branch_counts.tar.xz KF4_COUNTS_HASH)
        add_compile_options(-fprofile-use -fprofile-partial-training -fprofile-correction
            --param=profile-func-internal-id=1 -Wno-missing-profile -Wno-coverage-mismatch)
        add_compile_definitions(KF4_COUNTS_${KF4_COUNTS_HASH})
    else()
        message(STATUS "The branches' counts are gcc ${KF4_COUNTS_GCC}'s, this is ${CMAKE_C_COMPILER_VERSION}: compiled without")
    endif()
endif()

# ---- Player builds ----------------------------------------------------------------------------------
# KF4_PLAYER_BUILD: the build players get:
# choices still being tried are fixed for them (port/include/port/platform.h: the draw distance, the player
# menu's other distances dimmed). Off in the developers' builds, which keep every choice.
option(KF4_PLAYER_BUILD "The build players get: choices still being tried fixed (the draw distance)" OFF)
if(KF4_PLAYER_BUILD)
    add_compile_definitions(KF4_PLAYER_BUILD)
endif()

# ---- The PS2 side ---------------------------------------------------------------------------------
# The release this build is (port/include/port/version.h); empty in a developer's build
set(KF4_VERSION "" CACHE STRING "The release's version (0.2.0), empty for a developer's")
if(NOT KF4_VERSION MATCHES "^([0-9]+(\\.[0-9]+)*)?$")
    message(FATAL_ERROR "KF4_VERSION must be dotted numbers (0.2.0), not '${KF4_VERSION}'")
endif()
configure_file(port/platform/version.c.in ${CMAKE_BINARY_DIR}/version.c @ONLY)

add_library(kf4_port STATIC
    port/platform/memory.c
    port/platform/ee_address.c
    port/platform/fiber.c
    port/platform/kernel.c
    port/platform/dmac.c
    port/platform/vif1.c
    port/platform/vu1.c
    port/platform/vu1_hle.c
    port/platform/vu1_hle_280.c port/platform/vu1_hle_5a0.c port/platform/vu1_hle_700.c
    port/platform/gs.c
    port/platform/frame_interp.c
    port/platform/interp_camera.c
    port/platform/adaptive_sync.c
    port/platform/field_frames.c
    port/platform/video.c
    port/platform/screen_shader.c
    port/platform/refresh_clock.c
    port/platform/mouse_lead.c
    port/platform/screen_vblank.c
    port/platform/disc.c
    port/platform/disc_release.c
    port/platform/disc_fixes.c
    port/platform/own_text.cpp port/platform/own_glyphs.cpp port/platform/own_text_played.cpp
    port/platform/mods.c
    port/platform/plus_ring.c
    port/platform/mod_api.c
    port/platform/mod_hooks.c
    port/platform/signs.c
    port/platform/disc_image.c
    port/platform/iso9660.c
    port/platform/ipu.c
    port/platform/host_time.c
    port/platform/file_replace.c
    port/platform/host_load.c
    port/platform/int_divide.c
    port/math/libvu0.c
    port/math/model_maths.c
    port/sdk/libcdvd.c
    port/sdk/libdma.c
    port/sdk/libgraph.c
    port/platform/save_files.c
    port/platform/card_import.c
    port/platform/import_saves.c
    port/sdk/libmpeg.c
    port/sdk/mpeg2.c
    port/sdk/libpad.c
    port/sdk/controls.c
    port/sdk/controller_layouts.c
    port/sdk/twin_stick.c
    port/platform/gyro.c
    port/sdk/walk_keys.c
    port/sdk/libsdr.c
    port/platform/savestate.c
    port/platform/session.c
    port/platform/quick_info.c
    port/platform/quick_history.c
    port/platform/quick_history_rules.c
    port/platform/quicksave.c
    port/platform/suspend.c
    port/platform/teleport.c
    port/platform/cheats.c
    port/platform/cinematic.c
    port/platform/extras.c
    port/platform/console.c
    port/platform/cinematic_math.c
    port/platform/automap.c
    port/platform/lz4_block.c
    port/debug/debug.c
    port/platform/profile_run.c
    port/debug/gs_capture.c
    port/overlay/settings.c
    port/platform/data_dir.c
    port/platform/update_notice.c
    ${CMAKE_BINARY_DIR}/version.c
    port/overlay/live_settings.c
    third_party/cjson/cJSON.c
    port/sdk/sif.c
    port/sdk/stubs.c
    port/sdk/game_stubs.c
    port/sdk/libc_ps2.c
    port/sdk/libm_ps2.c
    port/audio/iop.c
    port/audio/sd.c
    port/audio/libsd_irx.c
    port/audio/output.c
    port/audio/fsiopsnd.c
    port/audio/modmidi.c
    port/audio/modhsyn.c
    port/audio/sdrdrv.c)
target_include_directories(kf4_port PUBLIC port/include modding/include)
target_include_directories(kf4_port PRIVATE third_party/cjson)
include(cmake/libchdr.cmake) # CHD disc images (port/platform/disc_image.c)
kf4_add_libchdr(${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(kf4_port PRIVATE kf4_chdr)
set_target_properties(kf4_port PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON) # (Apple clang defaults to an older standard)
# mod packages (.hlmod) and the mods folder's waiting changes (port/include/port/mods_install.h): C++17
enable_language(CXX)
add_library(kf4_mods_install STATIC port/platform/mods_install.cpp)
target_include_directories(kf4_mods_install PRIVATE port/include modding/include third_party/cjson third_party/libchdr)
target_link_libraries(kf4_mods_install PRIVATE kf4_chdr)
set_target_properties(kf4_mods_install PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(kf4_mods_install PRIVATE -Wall -Wextra -Wshadow)
target_link_libraries(kf4_port PRIVATE kf4_mods_install)
# the plain GS types the PC renderer and the port share (port/gs/shared/gsn.h, gs_api.h includes it)
target_include_directories(kf4_port PRIVATE port/gs/shared)
# native draw's renderer core (port/include/port/render.h): the game's side hands it draws, the PC renderer
# draws them (docs/port/NATIVE_DRAW.md)
enable_language(CXX)
add_library(kf4_render STATIC port/render/render.cpp port/render/vu1_record.cpp port/render/ripple.cpp)
# (vu1_record.cpp's fast arithmetic sets MXCSR's rounding and reads its flags: the compiler must neither assume the
# rounding nor move a float operation across those). gcc has no -ffp-exception-behavior: its -ftrapping-math (on by
# default, stated here) with -frounding-math is its equivalent; vu1_record_test compares the fast way with the exact one
set_source_files_properties(port/render/vu1_record.cpp PROPERTIES COMPILE_OPTIONS
                            "-frounding-math;$<IF:$<CXX_COMPILER_ID:GNU>,-ftrapping-math,-ffp-exception-behavior=strict>")
target_include_directories(kf4_render PUBLIC port/include)
set_target_properties(kf4_render PROPERTIES CXX_STANDARD 14)
target_link_libraries(kf4_port PUBLIC kf4_render)
# the native draws' moves in the pictures between, for the PC renderer (port/render/part_moves.hpp): a library of its own
# (C++20; the renderer core is C++14), with its test below
add_library(kf4_part_moves STATIC port/render/part_moves.cpp port/render/pass_draw.cpp)
target_include_directories(kf4_part_moves PUBLIC port/include port/render)
set_target_properties(kf4_part_moves PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(kf4_part_moves PRIVATE -Wall -Wextra -Wshadow)
target_link_libraries(kf4_port PUBLIC ico_audio)
# the profiler's counters (port/include/port/profile.h, Shift+P): a library of their own, so that the
# GS libraries (kf4_gs, built into tests without the port) add to them as well; with them each thread's note for the
# crash report (port/include/port/crash_note.h), which the GS libraries write too
add_library(kf4_profile STATIC port/platform/profile.c port/platform/zones.c port/platform/crash_note.c
            port/platform/thread_name.c port/platform/play_priority.c)
target_include_directories(kf4_profile PUBLIC port/include)
target_link_libraries(kf4_port PUBLIC kf4_profile)
# the frame profiler's frames, worked out from the zones' rings (port/include/port/zone_record.hpp) on a thread of
# their own (port/include/port/frame_profiler.h): Shift+P's "Frames", KF4_PROFILE and its CSV
add_library(kf4_zone_record STATIC port/platform/zone_record.cpp port/platform/frame_profiler.cpp)
target_include_directories(kf4_zone_record PUBLIC port/include)
set_target_properties(kf4_zone_record PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(kf4_zone_record PRIVATE -Wall -Wextra -Wshadow)
target_link_libraries(kf4_zone_record PUBLIC kf4_profile)
target_link_libraries(kf4_port PUBLIC kf4_zone_record)
# the function profiler (port/include/port/sampler.h): a library of its own, for its test; with liblzma it names
# the functions of the system's stripped libraries too (their MiniDebugInfo)
add_library(kf4_sampler STATIC port/platform/sampler.c port/platform/sample_table.c port/platform/elf_symbols.c)
target_include_directories(kf4_sampler PUBLIC port/include)
target_link_libraries(kf4_sampler PUBLIC Threads::Threads)
target_compile_options(kf4_sampler PRIVATE -Wall -Wextra -Wshadow)
find_package(LibLZMA QUIET)
if(LibLZMA_FOUND)
    target_compile_definitions(kf4_sampler PRIVATE KF4_HAVE_LZMA)
    target_link_libraries(kf4_sampler PRIVATE LibLZMA::LibLZMA)
else()
    message(STATUS "liblzma not found: the profiler names only the exported functions of stripped libraries")
endif()
target_link_libraries(kf4_port PUBLIC kf4_sampler)
target_compile_options(kf4_port PRIVATE $<$<COMPILE_LANGUAGE:C>:${KF4_GAME_FLAGS}>)
# VU1 rounds toward zero, which it sets with fesetround: the compiler must not fold float maths
# across that
set_source_files_properties(port/platform/vu1.c port/platform/vu1_hle.c port/platform/vu1_hle_280.c port/platform/vu1_hle_5a0.c port/platform/vu1_hle_700.c PROPERTIES COMPILE_OPTIONS "-frounding-math;-falign-functions=64;-falign-loops=64")
set_source_files_properties(port/sdk/libm_ps2.c port/math/libvu0.c port/math/model_maths.c PROPERTIES COMPILE_OPTIONS "${KF4_EE_FLOAT_FLAGS}")
# 32-bit ARM: the VU's float maths by the float unit, in the code that runs in the EE's float mode (port/vu_float.h);
# KF4_VU_FLOAT_CHECK checks each result against the exact way's
option(KF4_VU_FLOAT_CHECK "Check the VU float maths made by the host's float unit (slow)" OFF)
set(KF4_EE_FLOAT_DEFINITIONS)
if(KF4_ARM32)
    set(KF4_EE_FLOAT_DEFINITIONS KF4_EE_FLOAT_MODE)
    if(KF4_VU_FLOAT_CHECK)
        list(APPEND KF4_EE_FLOAT_DEFINITIONS KF4_VU_FLOAT_CHECK)
    endif()
    set_source_files_properties(port/math/libvu0.c port/math/model_maths.c PROPERTIES COMPILE_DEFINITIONS "${KF4_EE_FLOAT_DEFINITIONS}")
endif()
# The models' matrices made in one go (port/math/model_maths.c), and the products left out, against the game's own way
# each time (port/include/port/model_maths.h)
option(KF4_MATRIX_CHECK "Work the models' matrices out the long way too and compare (slow)" OFF)
if(KF4_MATRIX_CHECK)
    add_compile_definitions(KF4_MATRIX_CHECK)
endif()
# The fibers switch stacks by hand (port/platform/fiber.c), which a shadow stack would refuse
if(NOT KF4_ARM32)
    set_source_files_properties(port/platform/fiber.c PROPERTIES COMPILE_OPTIONS "-fcf-protection=none")
endif()
find_package(Threads REQUIRED)
target_link_libraries(kf4_port PUBLIC Threads::Threads)
# the Vita (port/include/port/vita.h, docs/port/VITA.md)
if(KF4_VITA)
    target_sources(kf4_port PRIVATE port/platform/vita.c port/audio/vita_ngs.c port/platform/vita_savedata.c port/platform/vita_save_dialog.c
        port/platform/vita_card.c port/platform/vita_dialog.c port/platform/vita_movie.c)
    target_link_libraries(kf4_port PUBLIC SceSysmem_stub SceKernelModulemgr_stub ScePower_stub SceAudio_stub SceCtrl_stub SceMotion_stub
                          SceTouch_stub SceNgsUser_stub SceSysmodule_stub SceAppUtil_stub SceRtc_stub
                          SceCommonDialog_stub SceAppMgr_stub SceGxm_stub SceDisplay_stub SceNpManager_stub SceAvPlayer_stub)
    # (vita.c's __wrap___sfp: the C library's table of open files, which its own build there does not lock)
    target_link_options(kf4_port PUBLIC "LINKER:--wrap=__sfp")
    # The Vita's renderer (port/gs/vita/vita_gs.cpp): the GS's input drawn through GXM, with the GIF front end, the
    # texture store and the native draws' records the PC renderer uses (none of which needs Vulkan). Its shaders are
    # compiled on the Vita by the system's own compiler module through vitaShaRK.
    add_library(kf4_vita_gs STATIC port/gs/vita/vita_gs.cpp)
    set_target_properties(kf4_vita_gs PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_include_directories(kf4_vita_gs PUBLIC port/gs/vita PRIVATE port/include)
    target_compile_options(kf4_vita_gs PRIVATE -Wall -Wextra)
    target_link_libraries(kf4_vita_gs PUBLIC kf4_pc_gif PRIVATE kf4_pc_textures kf4_render kf4_part_moves vitashark SceShaccCgExt
                          taihen_stub SceShaccCg_stub SceGxm_stub SceDisplay_stub SceKernelDmacMgr_stub)
    target_compile_definitions(kf4_port PUBLIC KF4_HAVE_VITA_GS)
    target_link_libraries(kf4_port PUBLIC kf4_vita_gs)
endif()
target_link_libraries(kf4_port PUBLIC m)
# A Mac's screen's vblanks for the refresh clock (port/platform/screen_vblank.c): a CoreVideo display link's
if(APPLE)
    target_link_libraries(kf4_port PRIVATE "-framework CoreVideo" "-framework ApplicationServices")
endif()
target_sources(kf4_port PRIVATE port/platform/update_offer_none.c)
# The software SPU2 (third_party/ico-audio, from ico-pc) and its tests
option(KF4_TESTS "Build the unit tests (ctest)" ON)
if(KF4_TESTS)
    enable_testing()
endif()
add_subdirectory(third_party/ico-audio)
option(KF4_VITA_PROFILE "Vita: count the time of the game's functions (slower; below, at the game's targets)" OFF)
option(KF4_VITA_PROFILE_RENDERER "Vita, with KF4_VITA_PROFILE: count the renderer's thread's functions in place of the game's" OFF)
if(KF4_ARM32)
    include(cmake/ico_audio_edits.cmake)
    kf4_ico_audio_edits(ico_audio)
endif()

# ---- The decomp's game code, patched --------------------------------------------------------------
# Everything below compiles the copy in decomp_src/, never decomp/ itself. Each configure builds the
# patched decomp in a staging directory, then copies into decomp_src/ only the files whose content
# changed, so a patch edit recompiles the files it touches and nothing else.
set(KF4_DECOMP ${CMAKE_SOURCE_DIR}/decomp)
set(KF4_STAGE ${CMAKE_BINARY_DIR}/decomp_stage)
set(KF4_SRC ${CMAKE_BINARY_DIR}/decomp_src)
if(NOT EXISTS ${KF4_DECOMP}/src/game)
    message(FATAL_ERROR "decomp/src/game is missing: run git submodule update --init")
endif()
find_package(Git REQUIRED)

file(GLOB_RECURSE KF4_PATCHES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/patches/*.patch)
list(SORT KF4_PATCHES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${KF4_PATCHES})
# moving the decomp pin re-runs configure: git's HEAD file of the submodule changes with it
execute_process(COMMAND ${GIT_EXECUTABLE} -C ${KF4_DECOMP} rev-parse --git-path HEAD
    OUTPUT_VARIABLE KF4_DECOMP_HEAD OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
if(rc EQUAL 0)
    get_filename_component(KF4_DECOMP_HEAD ${KF4_DECOMP_HEAD} ABSOLUTE BASE_DIR ${KF4_DECOMP})
    if(EXISTS ${KF4_DECOMP_HEAD})
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${KF4_DECOMP_HEAD})
    endif()
endif()

# decomp/ must be at its pin, unedited: an edit there would be compiled without being in a patch
execute_process(COMMAND ${GIT_EXECUTABLE} -C ${KF4_DECOMP} status --porcelain -- src/game src/nonmatching
    OUTPUT_VARIABLE KF4_DECOMP_EDITS OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "git status failed in ${KF4_DECOMP}:\n${out}")
endif()
if(NOT "${KF4_DECOMP_EDITS}" STREQUAL "")
    message(FATAL_ERROR "decomp/ has local changes:\n${KF4_DECOMP_EDITS}\n"
        "decomp/ must stay at its pin, unedited. PC edits go in patches/ (tools/patches.py).")
endif()

# the staging copy: the pinned decomp with the patches applied, rebuilt from scratch every configure
file(REMOVE_RECURSE ${KF4_STAGE})
file(MAKE_DIRECTORY ${KF4_STAGE}/src)
file(COPY ${KF4_DECOMP}/src/game ${KF4_DECOMP}/src/nonmatching DESTINATION ${KF4_STAGE}/src
    NO_SOURCE_PERMISSIONS)
# its own repo, so that git apply works on paths relative to the copy's root (not Holyland's)
execute_process(COMMAND ${GIT_EXECUTABLE} init -q WORKING_DIRECTORY ${KF4_STAGE} RESULT_VARIABLE rc
    OUTPUT_VARIABLE out ERROR_VARIABLE out)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "git init failed in ${KF4_STAGE}:\n${out}")
endif()
foreach(patch ${KF4_PATCHES})
    execute_process(COMMAND ${GIT_EXECUTABLE} apply --whitespace=nowarn ${patch}
        WORKING_DIRECTORY ${KF4_STAGE} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "patch ${patch} does not apply to decomp/ at its pin:\n${out}")
    endif()
endforeach()

# macOS: a few of the game's globals name their ELF section (__attribute__((section(".bss"))),
# kept from the decomp's matching); Mach-O names a segment and a section. The staging copy gets the Mach-O names
# for them: .bss and .data in __DATA, .rodata in __DATA_CONST,__const (it holds pointers, which a
# position-independent program relocates: __TEXT takes none). Elsewhere the copy is as the patches leave it.
if(APPLE)
    file(GLOB_RECURSE KF4_STAGED_C LIST_DIRECTORIES false ${KF4_STAGE}/src/*.c ${KF4_STAGE}/src/*.h)
    foreach(file ${KF4_STAGED_C})
        file(READ ${file} text)
        string(FIND "${text}" "section(\"." at)
        if(NOT at EQUAL -1)
            string(REPLACE "section(\".bss\")" "section(\"__DATA,__bss\")" text "${text}")
            string(REPLACE "section(\".data\")" "section(\"__DATA,__data\")" text "${text}")
            string(REPLACE "section(\".rodata\")" "section(\"__DATA_CONST,__const\")" text "${text}")
            file(WRITE ${file} "${text}")
        endif()
    endforeach()
endif()
# mods: every game function made exported, and the game's interface as one ID (cmake/mod_hookable.cmake)
include(cmake/mod_hookable.cmake)
kf4_mods_unstatic(${KF4_STAGE}/src/game)
kf4_mods_game_interface(${KF4_STAGE}/src/game KF4_GAME_INTERFACE)
set_property(SOURCE port/platform/mod_api.c APPEND PROPERTY COMPILE_DEFINITIONS
    "KF4_GAME_INTERFACE=\"${KF4_GAME_INTERFACE}\"")

# 32-bit ARM: what the game's headers need there (patches32/), after the mods' interface above is worked out, which
# stays the PC's: a change to a header in patches/ would change the ID every PC mod is checked against
if(KF4_ARM32)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/patches32/headers.patch)
    execute_process(COMMAND ${GIT_EXECUTABLE} apply --whitespace=nowarn ${CMAKE_SOURCE_DIR}/patches32/headers.patch
        WORKING_DIRECTORY ${KF4_STAGE} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "patches32/headers.patch does not apply to the patched decomp:\n${out}")
    endif()
endif()

# sync the staging copy into decomp_src/. COPY_FILE leaves a file alone when it is already the same,
# so its timestamp, and the object built from it, survive. (The .git is at the staging root, not under src.)
# decomp_src/ is kept read-only between configures (see below), so make it writable for the sync.
if(EXISTS ${KF4_SRC}/src)
    file(CHMOD_RECURSE ${KF4_SRC}/src
        FILE_PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ
        DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endif()
file(GLOB_RECURSE KF4_STAGED LIST_DIRECTORIES false RELATIVE ${KF4_STAGE} ${KF4_STAGE}/src/*)
foreach(rel ${KF4_STAGED})
    get_filename_component(dir ${KF4_SRC}/${rel} DIRECTORY)
    file(MAKE_DIRECTORY ${dir})
    file(COPY_FILE ${KF4_STAGE}/${rel} ${KF4_SRC}/${rel} ONLY_IF_DIFFERENT)
endforeach()
# what decomp_src/ has and the staging copy does not (a patch's removed file, an old folder, the old
# layout's .git) goes
file(REMOVE_RECURSE ${KF4_SRC}/.git)
file(GLOB_RECURSE KF4_OLD LIST_DIRECTORIES true RELATIVE ${KF4_SRC} ${KF4_SRC}/src/*)
foreach(rel ${KF4_OLD})
    if(NOT EXISTS ${KF4_STAGE}/${rel})
        file(REMOVE_RECURSE ${KF4_SRC}/${rel})
    endif()
endforeach()
file(REMOVE_RECURSE ${KF4_STAGE})
# decomp_src/ is generated: compiler errors point into it, but an edit there is lost at the next
# configure. Its files are read-only so that the edit fails instead; edit work/ (tools/patches.py).
file(CHMOD_RECURSE ${KF4_SRC}/src
    FILE_PERMISSIONS OWNER_READ GROUP_READ WORLD_READ
    DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

# ---- The game, one object library per folder of src/game ------------------------------------------
# The libdev members the decomp keeps as src/game/func_0022*.c are PS2 debugging code: not built.
file(GLOB KF4_GAME_FOLDERS LIST_DIRECTORIES true RELATIVE ${KF4_SRC}/src/game
     ${KF4_SRC}/src/game/*)
set(KF4_GAME_TARGETS)
foreach(folder ${KF4_GAME_FOLDERS})
    if(IS_DIRECTORY ${KF4_SRC}/src/game/${folder})
        file(GLOB sources CONFIGURE_DEPENDS ${KF4_SRC}/src/game/${folder}/*.c)
        # no memory card on the PC: game/saves.c stands in for the card layer (save_card.c, and mc.c under it)
        list(FILTER sources EXCLUDE REGEX "/save/(save_card|mc)\\.c$")
        set(target game_${folder})
        add_library(${target} OBJECT ${sources})
        list(APPEND KF4_GAME_TARGETS ${target})
    endif()
endforeach()
target_sources(game_map PRIVATE ${KF4_SRC}/src/nonmatching/func_00112BD0.c) # the map draw at 0x112BD0, asm on the PS2
file(GLOB top_sources CONFIGURE_DEPENDS ${KF4_SRC}/src/game/*.c)
list(FILTER top_sources EXCLUDE REGEX "/func_0022[0-9A-F]+\\.c$")
add_library(game_top OBJECT ${top_sources})
list(APPEND KF4_GAME_TARGETS game_top)
# the PC-only data sections (game/data/), built with the decomp's game code
file(GLOB game_data_sources CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/game/data/*.c)
add_library(game_data OBJECT ${game_data_sources} game/state_log.c game/widescreen.c game/fov.c game/draw_distance.c game/frame_interp.c game/native_draw/native_draw.c game/native_draw/nd_entities.c game/native_draw/nd_arm.c game/native_draw/nd_objects.c game/native_draw/nd_sky.c game/native_draw/nd_effects.c game/native_draw/nd_shadows.c game/native_draw/nd_water.c game/native_draw/nd_passes.c game/native_draw/nd_menu.c game/native_draw/nd_ahead.c game/quicksave.c game/saves.c game/cheats.c game/attack_tracking.c game/sidestep_room.c game/cinematic.c game/screen_fx.c game/menu_pointer.c game/hint_rows.c
    port/debug/game_dump.c) # F10's dump reads the game's structures (port/include/port/debug.h)
list(APPEND KF4_GAME_TARGETS game_data)
# PC mods built as game code whose state is the host's: their objects are linked after the save state's
# image (below), since their globals hold the host's memory (malloc'd buffers), which a state cannot carry
# from one run, or one moment, to another. A part that matters to a state writes it itself (the automap's
# fog of war: Automap_State, port/platform/savestate.c).
add_library(game_host OBJECT game/automap.c game/automap_guide.c game/automap_script.c game/save_views.c)
# drawing over the HUD with the GS's own primitives (the hands mod's cross, the extended stats' enemy bar)
target_sources(game_data PRIVATE game/hud_packet.c)
# the extended stats mod (port/include/port/stats.h, docs/port/EXTENDED_STATS.md)
target_sources(game_data PRIVATE game/stats.c game/stats_bar.c)
target_sources(kf4_port PRIVATE port/overlay/stats_mod.c)
# the hands mod (port/include/port/hands.h)
target_sources(game_data PRIVATE game/hands.c game/hands_cross.c game/hands_put.c)
# the Recollection page scrolling a long text (game/recollection_scroll.c; ui.patch)
target_sources(game_data PRIVATE game/recollection_scroll.c)
target_sources(game_data PRIVATE game/menu_sounds.c)
# the Extras page of the System menu (port/include/port/extras.h; ui.patch, player.patch)
target_sources(game_data PRIVATE game/extras.c game/menu_page.c game/key_page.c game/console_controls.c game/shortcuts_hud.c game/battery_hud.c)
# a console's rows of the title screen's Settings, and the HUD's size (port/include/port/console.h; ui.patch)
target_sources(game_data PRIVATE game/title_options.c game/title_import.c game/hud_size.c)
# King's Field - The Ancient City+: New Game Plus, Sorrow Mode, Myu's Ring (port/include/port/plus.h; docs/port/PLUS.md)
target_sources(game_data PRIVATE game/plus.c)
# Smith Job Timers: the smith's Receive list with the time left (game/smith_jobs.c; ui.patch)
target_sources(game_data PRIVATE game/smith_jobs.c)
# the font layout of the disc's release (game/release_text.h; ui.patch)
target_sources(game_data PRIVATE game/release_text.c)
# the mods' plugins (port/include/port/mod_api.h, modding/include/holyland_mod.h): the game's side of their events
target_sources(game_data PRIVATE game/mod_events.c)
target_sources(game_data PRIVATE game/arachnophobia.c game/arachnophobia_picture.c game/arachnophobia_billboard.c) # Arachnophobia mode (game/arachnophobia.h)
target_sources(kf4_port PRIVATE port/platform/hands.c port/platform/hands_rules.c)
# the HUD's fade when idle (port/include/port/hud_fade.h): the setting and timing, and what wakes it
target_sources(kf4_port PRIVATE port/platform/hud_fade.c)
target_sources(game_data PRIVATE game/hud_fade.c)
# only the triangles near enough to be hit (port/include/port/collision_near.h; collision.patch, entity.patch, player.patch)
target_sources(game_data PRIVATE game/collision_near.c)
# the game's main is called by the host's (port/platform/main_host.c)
set_source_files_properties(${KF4_SRC}/src/game/main.c PROPERTIES
    COMPILE_DEFINITIONS "main=kf4_game_main")

# Every game file calls the PS2's math library, not the host's (port/include/port/libm_ps2.h)
foreach(target ${KF4_GAME_TARGETS} game_host)
    target_include_directories(${target} PRIVATE ${KF4_SRC}/src/game port/include modding/include)
    target_compile_options(${target} PRIVATE ${KF4_GAME_FLAGS} ${KF4_EE_FLOAT_FLAGS} ${KF4_GAME_ERRORS}
        -include ${CMAKE_SOURCE_DIR}/port/include/port/libm_ps2.h)
    target_compile_definitions(${target} PRIVATE ${KF4_EE_FLOAT_DEFINITIONS})
endforeach()
add_custom_target(game DEPENDS ${KF4_GAME_TARGETS} game_host)
# A Vita build that counts where the game's thread is (port/platform/vita.c, tools/vita_profile.py): the game, its maths
# and the sound call the profiler as their functions start and return; the rest counts for whoever called it
if(KF4_VITA AND KF4_VITA_PROFILE)
    set(KF4_PROFILE_FLAGS -finstrument-functions
        "-finstrument-functions-exclude-file-list=math/vu0.h,port/vu_float.h,port/host.h,port/clip_quick.h"
        # (the return of a function inlined into another would name the other's caller)
        -fno-inline-functions -fno-inline-small-functions -fno-inline-functions-called-once -fno-partial-inlining)
    if(KF4_VITA_PROFILE_RENDERER)
        # (the DMA thread's: the renderer, the GIF front end, the GS and the DMA controller, inlined as they are; the
        # last function to start or return counts, so the thread's waits count for the one before them)
        set(KF4_PROFILE_RENDERER_FLAGS -finstrument-functions "-finstrument-functions-exclude-file-list=include/c++,psp2")
        target_compile_options(kf4_vita_gs PRIVATE ${KF4_PROFILE_RENDERER_FLAGS})
        set_property(SOURCE port/gs/shared/pcr_gif.cpp port/platform/gs.c port/platform/dmac.c APPEND PROPERTY COMPILE_OPTIONS
            ${KF4_PROFILE_RENDERER_FLAGS})
    else()
        foreach(target ${KF4_GAME_TARGETS} game_host)
            target_compile_options(${target} PRIVATE ${KF4_PROFILE_FLAGS})
        endforeach()
        set_property(SOURCE port/math/libvu0.c port/math/model_maths.c port/sdk/libm_ps2.c port/audio/output.c port/audio/fsiopsnd.c
            port/audio/modhsyn.c port/audio/sd.c APPEND PROPERTY COMPILE_OPTIONS ${KF4_PROFILE_FLAGS})
    endif()
    set_property(SOURCE port/platform/vita.c APPEND PROPERTY COMPILE_DEFINITIONS KF4_VITA_PROFILE)
endif()

# ---- The PS2's math library -----------------------------------------------------------------------
# newlib's libm as the SDK built it, from the decomp's own sources (read, never edited), its names made
# ps2_* (port/sdk/libm_ps2_names.h); port/sdk/libm_ps2.c has the rest. ef_sqrt.c, wf_sqrt.c and
# w_sqrt.c are port/sdk's (the rounding ee-gcc folded, and dp-bit's NaN, written out), and atanf is
# wrapped there.
file(GLOB KF4_PS2_LIBM_SOURCES ${CMAKE_SOURCE_DIR}/decomp/src/sce/libm/math/*.c
     ${CMAKE_SOURCE_DIR}/decomp/src/sce/libm/common/*.c)
list(FILTER KF4_PS2_LIBM_SOURCES EXCLUDE REGEX "/(ef|wf|w)_sqrt\\.c$")
add_library(ps2_libm OBJECT ${KF4_PS2_LIBM_SOURCES})
target_include_directories(ps2_libm PRIVATE decomp/src/sce/libm decomp/src/sce/libc)
target_compile_options(ps2_libm PRIVATE ${KF4_GAME_FLAGS} ${KF4_EE_FLOAT_FLAGS} -w
    -include ${CMAKE_SOURCE_DIR}/port/sdk/libm_ps2_names.h)
set_source_files_properties(${CMAKE_SOURCE_DIR}/decomp/src/sce/libm/math/sf_atan.c PROPERTIES
    COMPILE_DEFINITIONS "atanf=ps2_atanf_newlib")
target_link_libraries(kf4_port PUBLIC ps2_libm)

# ---- The program ----------------------------------------------------------------------------------
set(KF4_GAME_OBJECTS)
foreach(target ${KF4_GAME_TARGETS})
    list(APPEND KF4_GAME_OBJECTS $<TARGET_OBJECTS:${target}>)
endforeach()
# Save states (port/platform/savestate.c) copy the globals of the game and of ico-audio's SPU2 as one
# block of the program's image: their objects are linked between two markers, which the linker keeps
# in that order. The program is linked at a fixed address (no ASLR), so that a state's pointers to the
# program's code and data hold in the next run of the same build.
add_library(kf4_state_begin OBJECT port/platform/state_begin.c)
add_library(kf4_state_end OBJECT port/platform/state_end.c)
add_executable(kf4 port/platform/main_host.c $<TARGET_OBJECTS:kf4_state_begin> ${KF4_GAME_OBJECTS}
    $<TARGET_OBJECTS:ico_audio> $<TARGET_OBJECTS:kf4_state_end> $<TARGET_OBJECTS:game_host>)
target_compile_options(kf4 PRIVATE ${KF4_GAME_FLAGS})
target_link_libraries(kf4 PRIVATE kf4_port ${CMAKE_DL_LIBS})
# the program exports its symbols (-rdynamic)
set_target_properties(kf4 PROPERTIES ENABLE_EXPORTS ON)
if(APPLE)
    # arm64 macOS links every program position independent, with ASLR: save states, which need the program at a
    # fixed address, are off there (port/platform/savestate.c); quick saves work
elseif(KF4_VITA)
    # the package to install: kf4.vpk (installed to ux0:app/HOLY00001, its title ID)
    include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d PARENTAL_LEVEL=1")
    # GCC's C++ library takes a program to have threads only when pthread_cancel is linked into it, and nothing here
    # calls that. Without it every std::mutex locked nothing and a shared_ptr's count was not atomic, with the meshes
    # shared by the game's thread and the renderer's: the heap was found damaged at a map's load (2026-12-13). The
    # other two are the library's thread functions that nothing else pulls in, which it calls once it sees threads.
    target_link_options(kf4 PRIVATE -Wl,--undefined=pthread_cancel -Wl,--undefined=pthread_once
        -Wl,--undefined=pthread_cond_destroy)
    # (room for the packager's tables after the code: see the file)
    target_link_options(kf4 PRIVATE -Wl,-T,${CMAKE_SOURCE_DIR}/cmake/vita_gap.ld)
    set_property(TARGET kf4 APPEND PROPERTY LINK_DEPENDS ${CMAKE_SOURCE_DIR}/cmake/vita_gap.ld)
    vita_create_self(eboot.bin kf4)
    # its icon and LiveArea: the game's own title art, made from the owner's disc by tools/make_vita_livearea.py (not in
    # the repository; without it the app has the system's plain icon)
    set(KF4_LIVEAREA)
    set(KF4_LIVEAREA_DIR ${CMAKE_SOURCE_DIR}/assets/livearea)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${KF4_LIVEAREA_DIR})
    if(EXISTS ${KF4_LIVEAREA_DIR}/pic0.png) # (the last one the tool writes)
        set(KF4_LIVEAREA FILE
            ${KF4_LIVEAREA_DIR}/icon0.png sce_sys/icon0.png
            ${KF4_LIVEAREA_DIR}/pic0.png sce_sys/pic0.png
            ${KF4_LIVEAREA_DIR}/bg.png sce_sys/livearea/contents/bg.png
            ${KF4_LIVEAREA_DIR}/startup.png sce_sys/livearea/contents/startup.png
            ${CMAKE_SOURCE_DIR}/port/vita/template.xml sce_sys/livearea/contents/template.xml)
    else()
        message(STATUS "No icon or LiveArea pictures: tools/make_vita_livearea.py makes them from the disc")
    endif()
    # another logo for the title screen (the same tool's --logo; port/platform/plus_ring.c reads it)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/assets ${CMAKE_SOURCE_DIR}/assets/title)
    foreach(half title_logo1.tm2 title_logo2.tm2)
        if(EXISTS ${CMAKE_SOURCE_DIR}/assets/title/${half})
            list(APPEND KF4_LIVEAREA FILE ${CMAKE_SOURCE_DIR}/assets/title/${half} title/${half})
        endif()
    endforeach()
    # the shortcuts' pictures in the HUD (tools/make_hud_art.py; not in the repository): without them, plain boxes
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/assets/hud)
    foreach(picture dpad.png dpad_flash.png select.png select_flash.png)
        if(EXISTS ${CMAKE_SOURCE_DIR}/assets/hud/${picture})
            list(APPEND KF4_LIVEAREA FILE ${CMAKE_SOURCE_DIR}/assets/hud/${picture} hud/${picture})
        endif()
    endforeach()
    vita_create_vpk(kf4.vpk HOLY00001 eboot.bin VERSION 00.01 NAME "King's Field IV+" ${KF4_LIVEAREA})
else()
    target_link_options(kf4 PRIVATE -no-pie)
endif()

# The debugging tools (port/debug/, docs/port/README.md "Debugging"): the build a GS capture names,
# from git at each build (build_rev.h)
add_custom_target(kf4_build_rev
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR} -DOUT=${CMAKE_BINARY_DIR}/build_rev.h -DVERSION=${KF4_VERSION}
        -P ${CMAKE_SOURCE_DIR}/tools/build_rev.cmake
    BYPRODUCTS ${CMAKE_BINARY_DIR}/build_rev.h)
add_dependencies(kf4_port kf4_build_rev)
target_include_directories(kf4_port PRIVATE ${CMAKE_BINARY_DIR})
# The profiler's counters and what its report names as bounding the frame rate (port/platform/profile.c)
add_executable(profile_test tests/profile_test.c)
target_link_libraries(profile_test PRIVATE kf4_profile)
if(KF4_TESTS)
    add_test(NAME profile COMMAND profile_test)
endif()

# The frame profiler: the zones' rings read while written, and the frames, self and inclusive times worked out
# from them (port/platform/zones.c, zone_record.cpp)
add_executable(zones_test tests/zones_test.cpp)
target_link_libraries(zones_test PRIVATE kf4_zone_record)
set_target_properties(zones_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(zones_test PRIVATE -Wall -Wextra -Wshadow)
find_package(Threads REQUIRED)
target_link_libraries(zones_test PRIVATE Threads::Threads)
if(KF4_TESTS)
    add_test(NAME zones COMMAND zones_test)
endif()

# 32-bit ARM: the VU's float maths by the float unit against the exact way (port/include/port/vu_float.h)
if(KF4_ARM32 AND NOT KF4_VITA)
    add_executable(vu_float_test tests/vu_float_test.c)
    target_include_directories(vu_float_test PRIVATE port/include)
    target_compile_definitions(vu_float_test PRIVATE KF4_EE_FLOAT_MODE)
    target_link_libraries(vu_float_test PRIVATE m)
    if(KF4_TESTS)
        add_test(NAME vu_float COMMAND vu_float_test)
    endif()
endif()

# libvu0's rotations and the batched transform against the long way, bit for bit (port/math/libvu0.c)
if(NOT KF4_VITA)
    add_executable(libvu0_test tests/libvu0_test.c)
    target_include_directories(libvu0_test PRIVATE port/include)
    target_compile_options(libvu0_test PRIVATE ${KF4_GAME_FLAGS} ${KF4_EE_FLOAT_FLAGS})
    target_compile_definitions(libvu0_test PRIVATE ${KF4_EE_FLOAT_DEFINITIONS})
    target_link_libraries(libvu0_test PRIVATE m)
    if(KF4_TESTS)
        add_test(NAME libvu0 COMMAND libvu0_test)
    endif()
endif()

# The models' matrices made in one go against the calls they stand for, bit for bit (port/math/model_maths.c)
if(NOT KF4_VITA)
    add_executable(model_maths_test tests/model_maths_test.c)
    target_include_directories(model_maths_test PRIVATE port/include)
    target_compile_options(model_maths_test PRIVATE ${KF4_GAME_FLAGS} ${KF4_EE_FLOAT_FLAGS})
    target_compile_definitions(model_maths_test PRIVATE ${KF4_EE_FLOAT_DEFINITIONS})
    target_link_libraries(model_maths_test PRIVATE m)
    if(KF4_TESTS)
        add_test(NAME model_maths COMMAND model_maths_test)
    endif()
endif()

# The triangles game/collision_near.c leaves out against the game's own tests of all of them (the game's files whole, of
# which the linker keeps what is called), and what is known to be out of reach without its root (port/include/port/reach.h)
if(NOT KF4_VITA)
    add_executable(collision_near_test tests/collision_near_test.c ${KF4_SRC}/src/game/collision/collision.c
        ${KF4_SRC}/src/game/collision/collision_mesh.c ${KF4_SRC}/src/game/collision/world_collision.c
        ${KF4_SRC}/src/game/math/vu0.c ${KF4_SRC}/src/game/math/geometry.c ${KF4_SRC}/src/game/math/angle.c
        port/math/libvu0.c port/sdk/libm_ps2.c $<TARGET_OBJECTS:ps2_libm>)
    add_executable(reach_test tests/reach_test.c port/sdk/libm_ps2.c $<TARGET_OBJECTS:ps2_libm>)
    foreach(test collision_near_test reach_test)
        target_include_directories(${test} PRIVATE ${KF4_SRC}/src/game port/include)
        target_compile_options(${test} PRIVATE ${KF4_GAME_FLAGS} ${KF4_EE_FLOAT_FLAGS} -ffunction-sections -fdata-sections
            -include ${CMAKE_SOURCE_DIR}/port/include/port/libm_ps2.h)
        target_compile_definitions(${test} PRIVATE ${KF4_EE_FLOAT_DEFINITIONS})
        target_link_libraries(${test} PRIVATE m)
        target_link_options(${test} PRIVATE $<IF:$<PLATFORM_ID:Darwin>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    endforeach()
    if(KF4_TESTS)
        add_test(NAME collision_near COMMAND collision_near_test)
        add_test(NAME reach COMMAND reach_test)
    endif()
endif()

# Program 0x280's skins and shines grouped in the scene (port/gs/scene/scn_group.h)
add_executable(scn_group_test tests/scn_group_test.cpp)
target_include_directories(scn_group_test PRIVATE port/gs/scene)
set_target_properties(scn_group_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(scn_group_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME scn_group COMMAND scn_group_test)
endif()

# The Vita's models' and textures' memory given out and back in any order (port/gs/vita/chip_store.h)
add_executable(chip_store_test tests/chip_store_test.cpp)
set_target_properties(chip_store_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(chip_store_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME chip_store COMMAND chip_store_test)
endif()

# The function profiler: its counts, the ELF symbols that name them, and a live run on a busy thread
# (port/platform/sample_table.c, elf_symbols.c, sampler.c)
add_executable(sampler_test tests/sampler_test.c)
target_link_libraries(sampler_test PRIVATE kf4_sampler)
target_compile_options(sampler_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS AND NOT KF4_ARM32) # (the profiler reads 64-bit programs only)
    add_test(NAME sampler COMMAND sampler_test)
endif()

# A file put in place of an old one in one step
# (port/platform/file_replace.c)
add_executable(file_replace_test tests/file_replace_test.c port/platform/file_replace.c)
target_include_directories(file_replace_test PRIVATE port/include)
target_compile_options(file_replace_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME file_replace COMMAND file_replace_test ${CMAKE_CURRENT_BINARY_DIR})
endif()

# The releases' table and the data fixes (port/platform/disc_release.c, disc_fixes.c; docs/port/DISCS.md)
add_executable(disc_release_test tests/disc_release_test.c port/platform/disc_release.c port/platform/disc_fixes.c)
target_include_directories(disc_release_test PRIVATE port/include)
target_compile_options(disc_release_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME disc_release COMMAND disc_release_test)
endif()

# Holyland's own words in each language and the game font's codes (port/platform/own_text.cpp, own_glyphs.cpp), and
# every word in the code translated in every language (tools/own_text.py check)
add_executable(own_text_test tests/own_text_test.cpp port/platform/own_text.cpp port/platform/own_glyphs.cpp)
target_include_directories(own_text_test PRIVATE port/include)
set_target_properties(own_text_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(own_text_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME own_text COMMAND own_text_test)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME own_text_complete COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/own_text.py check)
    endif()
endif()

# The screen shaders' grid and names (port/platform/screen_shader.c, port/include/port/screen_shader.h)
add_executable(screen_shader_test tests/screen_shader_test.c port/platform/screen_shader.c)
target_include_directories(screen_shader_test PRIVATE port/include)
target_compile_options(screen_shader_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME screen_shader COMMAND screen_shader_test)
endif()

# The update notice's rules and the data folder's place (port/platform/update_notice.c, data_dir.c)
add_executable(update_notice_test tests/update_notice_test.c port/platform/update_notice.c port/platform/data_dir.c
    third_party/cjson/cJSON.c)
target_include_directories(update_notice_test PRIVATE port/include third_party/cjson)
target_compile_options(update_notice_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME update_notice COMMAND update_notice_test)
endif()

# An ISO 9660 image's files, as the game's disc reader and the launcher's disc check list them
# (port/platform/iso9660.c, through disc_image.c): a small image made by the test, broken ones, and the same
# image as CHDs (tests/data/: a DVD's and a CD's, made with chdman)
add_executable(iso9660_test tests/iso9660_test.c port/platform/iso9660.c port/platform/disc_image.c)
target_include_directories(iso9660_test PRIVATE port/include)
target_link_libraries(iso9660_test PRIVATE kf4_chdr)
target_compile_definitions(iso9660_test PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
target_compile_options(iso9660_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME iso9660 COMMAND iso9660_test)
endif()

# The movie demultiplexer over sectors the disc could not read (port/sdk/libmpeg.c, sceMpegDemuxPssRing)
add_executable(mpeg_demux_test tests/mpeg_demux_test.c port/sdk/libmpeg.c port/sdk/mpeg2.c)
target_include_directories(mpeg_demux_test PRIVATE port/include)
target_link_libraries(mpeg_demux_test PRIVATE Threads::Threads) # (libmpeg.c's threads for a movie's pictures)
target_compile_options(mpeg_demux_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME mpeg_demux COMMAND mpeg_demux_test)
endif()

# The movie decoder's fast inverse DCT against its plain one (port/sdk/mpeg2.c)
add_executable(mpeg2_idct_test tests/mpeg2_idct_test.c)
target_include_directories(mpeg2_idct_test PRIVATE port/include port/sdk)
if(KF4_TESTS)
    add_test(NAME mpeg2_idct COMMAND mpeg2_idct_test)
endif()

# Mods (port/platform/mods.c): the text code, the rebuilt message table and name records, and a small extracted
# disc whose KF4.DAT members a mods folder replaces, read back as the game reads them (with port/platform/disc.c)
add_executable(mods_test tests/mods_test.c port/platform/mods.c port/platform/disc.c port/platform/disc_release.c port/platform/disc_image.c
               port/platform/iso9660.c port/platform/signs.c third_party/cjson/cJSON.c)
target_include_directories(mods_test PRIVATE port/include third_party/cjson)
target_link_libraries(mods_test PRIVATE kf4_mods_install kf4_chdr Threads::Threads)
target_compile_options(mods_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME mods COMMAND mods_test ${CMAKE_CURRENT_BINARY_DIR}/mods_test_tmp)
endif()

# The picture's anti-aliasing methods by name (port/include/port/antialias.h, header only)
add_executable(antialias_test tests/antialias_test.c)
target_include_directories(antialias_test PRIVATE port/include)
target_compile_options(antialias_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME antialias COMMAND antialias_test)
endif()

# The widescreen shapes: names, Fill's shape from the window, the squeeze and the scale across (port/include/port/widescreen.h)
add_executable(widescreen_test tests/widescreen_test.c)
target_include_directories(widescreen_test PRIVATE port/include)
target_compile_options(widescreen_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME widescreen COMMAND widescreen_test)
endif()

# The scene renderer's depth modes by name, and the developers' variables over them (port/include/port/scene_depth.h)
add_executable(scene_depth_test tests/scene_depth_test.c)
target_include_directories(scene_depth_test PRIVATE port/include)
target_compile_options(scene_depth_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME scene_depth COMMAND scene_depth_test)
endif()

# The screen's refresh clock: its period and phase from the times pictures were seen (port/platform/refresh_clock.c)
add_executable(refresh_clock_test tests/refresh_clock_test.c port/platform/refresh_clock.c)
target_include_directories(refresh_clock_test PRIVATE port/include)
target_link_libraries(refresh_clock_test PRIVATE m)
if(KF4_TESTS)
    add_test(NAME refresh_clock COMMAND refresh_clock_test)
endif()

# Adaptive sync's cap under a VRR screen's rate (port/platform/adaptive_sync.c)
add_executable(adaptive_sync_test tests/adaptive_sync_test.c port/platform/adaptive_sync.c)
target_include_directories(adaptive_sync_test PRIVATE port/include)
if(KF4_TESTS)
    add_test(NAME adaptive_sync COMMAND adaptive_sync_test)
endif()

# Whole frames: which vblanks are drawn again for the other field (port/platform/field_frames.c)
add_executable(field_frames_test tests/field_frames_test.c port/platform/field_frames.c)
target_include_directories(field_frames_test PRIVATE port/include)
if(KF4_TESTS)
    add_test(NAME field_frames COMMAND field_frames_test)
endif()

# Instant mouse look's turn of the pictures between (port/platform/mouse_lead.c)
add_executable(mouse_lead_test tests/mouse_lead_test.c port/platform/mouse_lead.c port/math/libvu0.c)
target_compile_definitions(mouse_lead_test PRIVATE KF4_HOST_FLOAT_MODE)
target_include_directories(mouse_lead_test PRIVATE port/include)
target_link_libraries(mouse_lead_test PRIVATE m pthread)
if(KF4_TESTS)
    add_test(NAME mouse_lead COMMAND mouse_lead_test)
endif()

# The menus' hint rows made room for wide keys (game/hint_rows.c)
add_executable(hint_rows_test tests/hint_rows_test.c game/hint_rows.c)
target_include_directories(hint_rows_test PRIVATE port/include)
target_link_libraries(hint_rows_test PRIVATE m)
if(KF4_TESTS)
    add_test(NAME hint_rows COMMAND hint_rows_test)
endif()

# The Sidestep Room setting's sums: the room a sidestep has against an attack, the speed-up for a share of it
# (game/sidestep_room.c)
add_executable(sidestep_room_test tests/sidestep_room_test.c game/sidestep_room.c)
target_include_directories(sidestep_room_test PRIVATE port/include)
target_compile_options(sidestep_room_test PRIVATE -Wall -Wextra -Wshadow)
target_link_libraries(sidestep_room_test PRIVATE m)
if(KF4_TESTS)
    add_test(NAME sidestep_room COMMAND sidestep_room_test)
endif()

# Arachnophobia's picture: put into a spider's texture table, and its rectangle on the screen
# (game/arachnophobia_picture.c, game/arachnophobia_billboard.c)
add_executable(arachnophobia_picture_test tests/arachnophobia_picture_test.c game/arachnophobia_picture.c
               game/arachnophobia_billboard.c)
target_compile_options(arachnophobia_picture_test PRIVATE -Wall -Wextra -Wshadow)
target_link_libraries(arachnophobia_picture_test PRIVATE m)
if(KF4_TESTS)
    add_test(NAME arachnophobia_picture COMMAND arachnophobia_picture_test)
endif()

# The menus' pointer: hit-testing lines, stepping the cursor, clicks (game/menu_pointer.c)
add_executable(menu_pointer_test tests/menu_pointer_test.c game/menu_pointer.c)
target_include_directories(menu_pointer_test PRIVATE port/include)
if(KF4_TESTS)
    add_test(NAME menu_pointer COMMAND menu_pointer_test)
endif()

# The pictures between's cameras: cuts, and the camera between (port/platform/interp_camera.c)
add_executable(interp_camera_test tests/interp_camera_test.c port/platform/interp_camera.c port/platform/mouse_lead.c
    port/math/libvu0.c)
target_compile_definitions(interp_camera_test PRIVATE KF4_HOST_FLOAT_MODE)
target_include_directories(interp_camera_test PRIVATE port/include)
target_link_libraries(interp_camera_test PRIVATE m pthread)
if(KF4_TESTS)
    add_test(NAME interp_camera COMMAND interp_camera_test)
endif()

# The cinematic camera's arithmetic: the lag, the turn the short way round, the look filter (port/platform/cinematic_math.c)
add_executable(cinematic_test tests/cinematic_test.c port/platform/cinematic_math.c)
target_include_directories(cinematic_test PRIVATE port/include)
target_compile_options(cinematic_test PRIVATE -Wall -Wextra -Wshadow)
target_link_libraries(cinematic_test PRIVATE m)
if(KF4_TESTS)
    add_test(NAME cinematic COMMAND cinematic_test)
endif()

# The saves as files: written whole or not at all, read back, mended after a crash (port/platform/save_files.c);
# saves read from an emulator's memory card, an image or a folder card, and imported never over a save
# (port/platform/card_import.c)
add_executable(save_files_test tests/save_files_test.c port/platform/save_files.c port/platform/card_import.c)
target_include_directories(save_files_test PRIVATE port/include)
target_compile_options(save_files_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME save_files COMMAND save_files_test)
endif()

# a quick save's PC block packed and back, and the older blocks (port/platform/quick_info.c)
add_executable(quick_info_test tests/quick_info_test.c port/platform/quick_info.c)
target_include_directories(quick_info_test PRIVATE port/include)
target_compile_options(quick_info_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME quick_info COMMAND quick_info_test)
endif()

# the quick save history's rule: which saves it keeps (port/platform/quick_history_rules.c)
add_executable(quick_history_test tests/quick_history_test.c port/platform/quick_history_rules.c)
target_include_directories(quick_history_test PRIVATE port/include)
target_compile_options(quick_history_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME quick_history COMMAND quick_history_test)
endif()

# Twin-stick controls: the sticks as the game's buttons and the speeds they set (port/sdk/twin_stick.c)
add_executable(hands_test tests/hands_test.c port/platform/hands_rules.c)
target_include_directories(hands_test PRIVATE port/include)
target_compile_options(hands_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME hands COMMAND hands_test)
endif()

add_executable(twin_stick_test tests/twin_stick_test.c port/sdk/twin_stick.c)
target_include_directories(twin_stick_test PRIVATE port/include)
target_link_libraries(twin_stick_test PRIVATE m)
target_compile_options(twin_stick_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME twin_stick COMMAND twin_stick_test)
endif()

# A controller's layouts in play: each layout's buttons, none pressing two actions (port/sdk/controller_layouts.c)

# The keyboard's walking: W A S D as the game's walking buttons, twin-stick on or off (port/sdk/walk_keys.c)
add_executable(walk_keys_test tests/walk_keys_test.c port/sdk/walk_keys.c port/sdk/twin_stick.c)
target_include_directories(walk_keys_test PRIVATE port/include)
target_link_libraries(walk_keys_test PRIVATE m)
target_compile_options(walk_keys_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME walk_keys COMMAND walk_keys_test)
endif()

# Mod packages (port/include/port/mods_install.h): layouts, unsafe paths, ids, updates waiting, removals, the tidy
add_executable(mods_install_test tests/mods_install_test.cpp tests/zip_archive.cpp third_party/cjson/cJSON.c)
target_include_directories(mods_install_test PRIVATE port/include tests third_party/cjson third_party/libchdr)
target_link_libraries(mods_install_test PRIVATE kf4_mods_install kf4_chdr)
set_target_properties(mods_install_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(mods_install_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME mods_install COMMAND mods_install_test ${CMAKE_CURRENT_BINARY_DIR}/mods_install_test_tmp)
endif()

# The GIF front end (port/gs/shared/pcr_gif.cpp; the PC and scene renderers'): GIF packets into events, no VRAM, no drawing
add_library(kf4_pc_gif STATIC port/gs/shared/pcr_gif.cpp port/gs/shared/known_uploads.cpp)
target_include_directories(kf4_pc_gif PUBLIC port/gs/shared PRIVATE port/include)
set_target_properties(kf4_pc_gif PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
add_executable(pcr_gif_test tests/pcr_gif_test.cpp)
target_link_libraries(pcr_gif_test PRIVATE kf4_pc_gif)
set_target_properties(pcr_gif_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(kf4_pc_gif PRIVATE -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion)
target_compile_options(pcr_gif_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME pcr_gif COMMAND pcr_gif_test)
endif()

# Texture uploads known by where they come from (port/gs/shared/known_uploads.h, in kf4_pc_gif): the same streams fed to
# the front end as they are and named, the same events
add_executable(known_uploads_test tests/known_uploads_test.cpp)
target_link_libraries(known_uploads_test PRIVATE kf4_pc_gif)
set_target_properties(known_uploads_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(known_uploads_test PRIVATE -Wall -Wextra -Wshadow)
if(KF4_TESTS)
    add_test(NAME known_uploads COMMAND known_uploads_test)
endif()

# The texture store, the GS's textures from their uploads (port/gs/shared/pcr_textures.h; the PC and scene renderers'), with the GS's memory model
# (port/gs/shared/gsn_vram.c) as its format library and nothing else of the old native GS
add_library(kf4_gsn_vram STATIC port/gs/shared/gsn_vram.c)
target_include_directories(kf4_gsn_vram PUBLIC port/gs/shared)
# and the game's fonts, word pictures and button sheet made sharper from them (port/gs/shared/finer_pictures.h), their smaller levels
# made on the PC (port/gs/shared/mip_chain.h)
# The keyboard's keys and the mouse's buttons as pictures (port/gs/shared/key_pictures.h): the menus' buttons' and the
# player menu's
add_library(kf4_key_pictures STATIC port/gs/shared/key_pictures.cpp port/gs/shared/key_letters.cpp)
target_include_directories(kf4_key_pictures PUBLIC port/gs/shared)
set_target_properties(kf4_key_pictures PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# the Japanese disc's letters drawn again (port/gs/shared/full_letters.h, made by tools/make_full_letters.py), carried
# in the game
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/full_letters_blob.cpp
    COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_SOURCE_DIR}/port/gs/shared/full_letters.zst
            -DOUT=${CMAKE_BINARY_DIR}/full_letters_blob.cpp -DNAME=full_letters_zst
            -P ${CMAKE_SOURCE_DIR}/cmake/binary_array.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/port/gs/shared/full_letters.zst ${CMAKE_SOURCE_DIR}/cmake/binary_array.cmake
    COMMENT "The Japanese letters" VERBATIM)
add_library(kf4_pc_textures STATIC port/gs/shared/pcr_textures.cpp port/gs/shared/block_owners.cpp
            port/gs/shared/straight_texels.cpp
            port/gs/shared/finer_pictures.cpp
            port/gs/shared/font_sheet.cpp port/gs/shared/full_letters.cpp ${CMAKE_BINARY_DIR}/full_letters_blob.cpp
            port/gs/shared/text_pictures.cpp port/gs/shared/button_pictures.cpp port/gs/shared/mip_chain.cpp)
target_include_directories(kf4_pc_textures PUBLIC port/gs/shared)
target_include_directories(kf4_pc_textures PRIVATE third_party/libchdr/deps/zstd-1.5.7)
target_link_libraries(kf4_pc_textures PUBLIC kf4_gsn_vram kf4_key_pictures PRIVATE kf4_chdr)
set_target_properties(kf4_pc_textures PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# against the same uploads written into a 4 MB VRAM with gsn_vram.c in order
add_executable(pcr_textures_test tests/pcr_textures_test.cpp)
target_link_libraries(pcr_textures_test PRIVATE kf4_pc_textures)
set_target_properties(pcr_textures_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(kf4_pc_textures PRIVATE -Wall -Wextra)
target_compile_options(pcr_textures_test PRIVATE -Wall -Wextra)
# (the same with no NEON: the plain C beside it, which this computer's build has nowhere else)
add_executable(pcr_textures_plain_test tests/pcr_textures_test.cpp port/gs/shared/pcr_textures.cpp port/gs/shared/block_owners.cpp
               port/gs/shared/straight_texels.cpp port/gs/shared/gsn_vram.c)
target_include_directories(pcr_textures_plain_test PRIVATE port/gs/shared)
set_target_properties(pcr_textures_plain_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(pcr_textures_plain_test PRIVATE -Wall -Wextra -U__ARM_NEON)
# (times, not a test: which upload wrote each block last, over uploads sent as map 13 sends them)
add_executable(block_owners_bench EXCLUDE_FROM_ALL tests/block_owners_bench.cpp)
target_link_libraries(block_owners_bench PRIVATE kf4_pc_textures kf4_pc_gif)
set_target_properties(block_owners_bench PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(block_owners_bench PRIVATE -Wall -Wextra)
# (times, not a test: the menu's large textures into the chip's memory by the store and straight from their uploads)
add_executable(straight_texels_bench EXCLUDE_FROM_ALL tests/straight_texels_bench.cpp)
target_link_libraries(straight_texels_bench PRIVATE kf4_pc_textures kf4_pc_gif)
set_target_properties(straight_texels_bench PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(straight_texels_bench PRIVATE -Wall -Wextra)
add_executable(font_sheet_test tests/font_sheet_test.cpp)
target_link_libraries(font_sheet_test PRIVATE kf4_pc_textures)
set_target_properties(font_sheet_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(font_sheet_test PRIVATE -Wall -Wextra)
add_executable(text_pictures_test tests/text_pictures_test.cpp)
target_link_libraries(text_pictures_test PRIVATE kf4_pc_textures)
set_target_properties(text_pictures_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(text_pictures_test PRIVATE -Wall -Wextra)
add_executable(button_pictures_test tests/button_pictures_test.cpp)
target_link_libraries(button_pictures_test PRIVATE kf4_pc_textures)
set_target_properties(button_pictures_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(button_pictures_test PRIVATE -Wall -Wextra)
add_executable(mip_chain_test tests/mip_chain_test.cpp)
target_link_libraries(mip_chain_test PRIVATE kf4_pc_textures)
set_target_properties(mip_chain_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(mip_chain_test PRIVATE -Wall -Wextra)
if(KF4_TESTS)
    add_test(NAME pcr_textures COMMAND pcr_textures_test)
    add_test(NAME pcr_textures_plain COMMAND pcr_textures_plain_test)
    add_test(NAME font_sheet COMMAND font_sheet_test)
    add_test(NAME text_pictures COMMAND text_pictures_test)
    add_test(NAME button_pictures COMMAND button_pictures_test)
    add_test(NAME mip_chain COMMAND mip_chain_test)
endif()

# INT_MIN / -1 and a division by zero, as the EE does them (port/platform/int_divide.c)
add_executable(int_divide_test tests/int_divide_test.c port/platform/int_divide.c)
target_include_directories(int_divide_test PRIVATE port/include)
target_compile_options(int_divide_test PRIVATE ${KF4_GAME_FLAGS})
# the operand forms the game's code is compiled to, which is never LTO'd: with LTO the whole program
# shows g_divisor is never written, folds it to -1 and INT_MIN / -1 to undefined
set_target_properties(int_divide_test PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)

# The PS2's math library against the retail program's results (tools/ee_libm_ref.py)
add_executable(libm_test tests/libm_test.c port/sdk/libm_ps2.c $<TARGET_OBJECTS:ps2_libm>)
target_include_directories(libm_test PRIVATE port/include)
target_compile_options(libm_test PRIVATE ${KF4_GAME_FLAGS} ${KF4_EE_FLOAT_FLAGS})

# The VU1 interpreter's self-test: hand-written microcode run on port/platform/vu1.c alone
add_executable(vu1_test tests/vu1_test.c port/platform/vu1.c port/platform/vu1_hle.c port/platform/vu1_hle_280.c port/platform/vu1_hle_5a0.c port/platform/vu1_hle_700.c port/math/libvu0.c)
target_compile_definitions(vu1_test PRIVATE KF4_HOST_FLOAT_MODE)
target_include_directories(vu1_test PRIVATE port/include)
target_link_libraries(vu1_test PRIVATE kf4_profile) # (vu1.c times its programs as the frame profiler's zones)
target_compile_options(vu1_test PRIVATE -frounding-math -ffp-contract=off)
target_link_libraries(vu1_test PRIVATE m)

# A native draw's record for program 0x000 (port/render/vu1_record.cpp) against VU1's own set-up (the HLE's)
add_executable(vu1_record_test tests/vu1_record_test.cpp port/render/vu1_record.cpp port/platform/vu1.c
               port/platform/vu1_hle.c port/platform/vu1_hle_280.c port/platform/vu1_hle_5a0.c port/platform/vu1_hle_700.c
               port/math/libvu0.c)
target_compile_definitions(vu1_record_test PRIVATE KF4_HOST_FLOAT_MODE)
target_include_directories(vu1_record_test PRIVATE port/include)
target_link_libraries(vu1_record_test PRIVATE kf4_profile)
target_compile_options(vu1_record_test PRIVATE -frounding-math -ffp-contract=off)
set_target_properties(vu1_record_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_link_libraries(vu1_record_test PRIVATE m)
add_test(NAME vu1_record COMMAND vu1_record_test)

# The reflection's rippled water's record and ADC (port/render/ripple.cpp), and the S and T arithmetic of its shader,
# against Wobble_DrawRippledModel's maths as game/native_draw/nd_water.c writes it
add_executable(ripple_test tests/ripple_test.cpp port/render/ripple.cpp)
target_include_directories(ripple_test PRIVATE port/include)
target_compile_options(ripple_test PRIVATE -frounding-math -ffp-contract=off)
set_target_properties(ripple_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_link_libraries(ripple_test PRIVATE m)
add_test(NAME ripple COMMAND ripple_test)

# The native draws' moves in the pictures between (port/render/part_moves.cpp): the parts' moves against their matrices
# at t 0 and 1, the sections, the pairing by identity, the trail's pairs
add_executable(part_moves_test tests/part_moves_test.cpp)
target_link_libraries(part_moves_test PRIVATE kf4_part_moves)
set_target_properties(part_moves_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_link_libraries(part_moves_test PRIVATE m)
add_test(NAME part_moves COMMAND part_moves_test)

# A screen pass as GIF packets (port/render/pass_draw.cpp) against the game's own passes' packets (decomp game.c,
# gs_draw.c) through the GIF front end, and the pictures between's moves against gif_moves.h's
add_executable(pass_draw_test tests/pass_draw_test.cpp)
target_link_libraries(pass_draw_test PRIVATE kf4_part_moves kf4_pc_gif)
set_target_properties(pass_draw_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_link_libraries(pass_draw_test PRIVATE m)
add_test(NAME pass_draw COMMAND pass_draw_test)
