# The game for the PS Vita. The CMakeLists.txt of the repository includes this file in place of the
# rest of itself: files.cmake names its files relative to the root, and the libraries of the
# desktop build (Dawn, SDL, RmlUi, curl) do not exist on the console.

include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE OFF)

# -fno-short-enums: the compiler of the SDK makes enums as small as they fit, the game writes them
#   into structures that mirror the disc and expects four bytes.
# -fno-math-errno: a square root is one instruction then
# -fno-aggressive-loop-optimizations: some loops of the original walk past the end of one member
#   into the next. GCC may otherwise cut them short.
# -fsigned-char: like the original.
# The next line: the original reads colours and other values through pointers to other types, compares "this"
# with null, counts on overflows, and constructs actors in memory that already holds a part of them.
add_compile_options(-mtune=cortex-a9 -mfpu=neon -fno-short-enums -fsigned-char
    -fno-strict-aliasing -fno-delete-null-pointer-checks -fwrapv -fno-lifetime-dse
    -fno-aggressive-loop-optimizations -fno-math-errno -ffunction-sections -fdata-sections -Wno-multichar
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-trigraphs> $<$<COMPILE_LANGUAGE:CXX>:-Wno-deprecated-declarations>)

# Abseil wants to know at compile time that the address of a function is not null. A precompiled header would
# bring the option from above back.
set(files src/d/d_msg_object.cpp src/d/d_msg_scrn_3select.cpp src/d/d_timer.cpp src/dusk/config.cpp
    src/dusk/interp/frame_interpolation.cpp src/dusk/interp/samples.cpp)
set_property(SOURCE ${files} PROPERTY SKIP_PRECOMPILE_HEADERS ON)
set_property(SOURCE ${files} APPEND PROPERTY COMPILE_OPTIONS -include ${CMAKE_SOURCE_DIR}/include/dusk_pch.hpp)
set_property(SOURCE ${files} extern/aurora/lib/dolphin/gx/GXFrameBuffer.cpp
    APPEND PROPERTY COMPILE_OPTIONS -fdelete-null-pointer-checks)

# See system/training.cpp. The names of the files are those of the objects in the build folder.
option(VITA_TRAINING "Count what the code does, and write it to training.gcfn in ux0:data/dusklight_vita" OFF)
if (VITA_TRAINING)
    add_compile_options(-fprofile-generate -fprofile-info-section=gcov_info -fprofile-update=single)
endif ()

set(VITA_TRAINING_DATA "" CACHE PATH "Folder with the .gcda files that tools/unpack_training.py made of training.gcfn")
if (VITA_TRAINING_DATA)
    # The compiler looks for a name that is made of the whole path of the object.
    file(GLOB_RECURSE files RELATIVE "${VITA_TRAINING_DATA}" "${VITA_TRAINING_DATA}/*.gcda")
    foreach (file IN LISTS files)
        string(REPLACE "/" "#" name "${CMAKE_BINARY_DIR}/${file}")
        configure_file("${VITA_TRAINING_DATA}/${file}" "${CMAKE_BINARY_DIR}/training/${name}" COPYONLY)
    endforeach ()
    add_compile_options("-fprofile-use=${CMAKE_BINARY_DIR}/training" -fprofile-partial-training
        -Wno-missing-profile -Wno-error=coverage-mismatch)
    # The counts of these do not add up, since several threads counted, or since other options for the compiler
    # changed the functions a little.
    set_property(SOURCE src/d/d_cam_param.cpp src/d/d_meter_button.cpp src/d/d_shop_item_ctrl.cpp src/m_Do/m_Do_Reset.cpp
            src/SSystem/SComponent/c_m3d.cpp
        APPEND PROPERTY COMPILE_OPTIONS -fprofile-correction)
endif ()

# Header-only use, except for the hash containers of Abseil.
foreach (name IN ITEMS ABSEIL JSON TRACY XXHASH)
    set(VITA_${name}_DIR "" CACHE PATH "Source folder of this library")
    if (NOT IS_DIRECTORY "${VITA_${name}_DIR}")
        message(FATAL_ERROR "Set VITA_${name}_DIR")
    endif ()
endforeach ()

set(CMAKE_CURRENT_BINARY_DIR "${CMAKE_BINARY_DIR}")
include(cmake/GameABIConfig.cmake)
include(files.cmake)

add_library(vita_game_flags INTERFACE)
target_link_libraries(vita_game_flags INTERFACE dusklight_game_headers)
target_compile_definitions(vita_game_flags INTERFACE
    TARGET_VITA=1 DUSK_BUILDING_GAME=1 DUSK_HAS_FUNCHOOK=0 DUSK_HAS_PREPATCH=0
    NDEBUG=1 NDEBUG_DEFINED=1 DEBUG_DEFINED=0)
target_include_directories(vita_game_flags INTERFACE
    ${CMAKE_SOURCE_DIR}/platforms/vita/game/include
    ${CMAKE_SOURCE_DIR}/extern/borealis/include
    ${CMAKE_SOURCE_DIR}/libs/freeverb
    ${VITA_ABSEIL_DIR}
    ${VITA_JSON_DIR}/single_include
    ${VITA_TRACY_DIR}/public)

option(VITA_PROCESS_TIMES "Tell the log the time that each kind of process of the game takes" OFF)
if (VITA_PROCESS_TIMES)
    set_source_files_properties(src/f_pc/f_pc_draw.cpp src/f_pc/f_pc_executor.cpp PROPERTIES
        COMPILE_DEFINITIONS VITA_PROCESS_TIMES=1)
endif ()

foreach (library IN LISTS JSYSTEM_LIBRARIES)
    target_link_libraries(${library} PRIVATE vita_game_flags)
endforeach ()

# The console has its own entry point.
list(REMOVE_ITEM DOLZEL_FILES src/m_Do/m_Do_main.cpp)

add_library(vita_game OBJECT ${DOLZEL_FILES} ${Z2AUDIOLIB_FILES} ${SSYSTEM_FILES} ${REL_FILES} ${DOLPHIN_FILES})
target_link_libraries(vita_game PRIVATE vita_game_flags)
# These two name the disc reader of the desktop build, whose header needs the hash library.
# The zones of these files go to the log, see include/vita/profile.hpp.
set_source_files_properties(src/m_Do/m_Do_graphic.cpp src/m_Do/m_Do_audio.cpp src/d/d_com_inf_game.cpp
    src/d/d_particle.cpp src/f_pc/f_pc_manager.cpp PROPERTIES COMPILE_DEFINITIONS VITA_ZONES)
set_source_files_properties(src/d/d_msg_object.cpp src/d/d_s_logo.cpp PROPERTIES
    INCLUDE_DIRECTORIES ${VITA_XXHASH_DIR})
target_precompile_headers(vita_game PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/include/dusk_pch.hpp>")

# What of src/dusk the game needs on the console. Left out: the menus of the desktop (RmlUi, ImGui),
# and what belongs to its network, mod loader and window.
set(VITA_DUSK_FILES src/d/actor/d_a_alink_dusk.cpp src/dusk/extras.c)
foreach (name IN ITEMS OSContext OSMutex OSReport OSThread asserts autosave config dvd_asset
        game_clock game_combos game_mode globals gyro hq_minimap io language layout menu_pointer settings
        speedrun stubs touch_camera utilities version audio/Adpcm audio/DspStub audio/DuskDsp audio/JASCriticalSection
        interp/camera interp/frame_interpolation interp/line interp/material interp/particle
        interp/samples interp/vertex mods/item_actor mods/item_checks mods/item_gives mods/svc/flow)
    list(APPEND VITA_DUSK_FILES src/dusk/${name}.cpp)
endforeach ()
foreach (name IN ITEMS batch offset_ptr string cast)
    list(APPEND VITA_DUSK_FILES src/helpers/${name}.cpp)
endforeach ()
set(VITA_SYSTEM_FILES)
foreach (name IN ITEMS action_bindings audio_output button_art main mods no_desktop no_mods pace pad prepare process_list profile showcase sound_guard threads tour watcher)
    list(APPEND VITA_SYSTEM_FILES ${CMAKE_CURRENT_LIST_DIR}/system/${name}.cpp)
endforeach ()
if (VITA_TRAINING)
    set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/system/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS VITA_TRAINING)
    set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/system/training.cpp APPEND PROPERTY COMPILE_DEFINITIONS VITA_TRAINING)
    set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/system/training.cpp APPEND PROPERTY COMPILE_OPTIONS
        -fno-profile-arcs -fno-profile-values)
    list(APPEND VITA_SYSTEM_FILES ${CMAKE_CURRENT_LIST_DIR}/system/training.cpp)
endif ()
option(VITA_SHOWCASE "Let a tour show everything on the disc, to meet all shaders" OFF)
if (VITA_SHOWCASE)
    set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/system/showcase.cpp ${CMAKE_SOURCE_DIR}/src/d/d_s_play.cpp src/d/d_s_play.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS VITA_SHOWCASE)
endif ()
add_library(vita_dusk OBJECT ${VITA_DUSK_FILES} ${VITA_SYSTEM_FILES}
    libs/freeverb/allpass.cpp libs/freeverb/comb.cpp libs/freeverb/revmodel.cpp)
target_link_libraries(vita_dusk PRIVATE vita_game_flags)
target_include_directories(vita_dusk PRIVATE ${VITA_XXHASH_DIR} 
    ${CMAKE_SOURCE_DIR}/libs/freeverb/include/freeverb ${CMAKE_SOURCE_DIR}/libs/freeverb/include)
target_precompile_headers(vita_dusk PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/include/dusk_pch.hpp>")

# Aurora provides the functions of the console's SDK. Its GX front end, up to the decoded registers,
# is used unchanged. The renderer behind it is ours, see gx/.
set(AURORA ${CMAKE_SOURCE_DIR}/extern/aurora)
file(GLOB VITA_AURORA_FILES CONFIGURE_DEPENDS
    ${AURORA}/lib/dolphin/gx/*.cpp ${AURORA}/lib/dolphin/gd/*.cpp ${AURORA}/lib/dolphin/mtx/*.c
    ${AURORA}/lib/dolphin/os/*.cpp ${AURORA}/lib/dolphin/thp/*.cpp ${AURORA}/lib/dolphin/AR.cpp
    ${AURORA}/lib/dolphin/dvd/*.cpp ${AURORA}/lib/card/*.cpp ${AURORA}/lib/dolphin/card.cpp)
file(GLOB VITA_GX_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/gx/*.cpp)
list(REMOVE_ITEM VITA_AURORA_FILES ${AURORA}/lib/dolphin/gx/GXCpu2Efb.cpp)
# system/matrix.c has these functions for the NEON unit, and system/remainder.c has one of the C library.
set_source_files_properties(${AURORA}/lib/dolphin/mtx/mtx.c PROPERTIES COMPILE_DEFINITIONS
    "C_MTXCopy=aurora_MTXCopy;C_MTXConcat=aurora_MTXConcat;C_MTXConcatArray=aurora_MTXConcatArray")
set_source_files_properties(${AURORA}/lib/dolphin/mtx/mtxvec.c PROPERTIES COMPILE_DEFINITIONS
    "C_MTXMultVec=aurora_MTXMultVec;C_MTXMultVecSR=aurora_MTXMultVecSR")
# These are the functions behind the names that include/dolphin/mtx.h changes.
set_source_files_properties(${AURORA}/lib/dolphin/mtx/vec.c PROPERTIES COMPILE_DEFINITIONS VITA_PLAIN_VECTORS)
add_library(vita_aurora OBJECT ${VITA_AURORA_FILES} ${CMAKE_CURRENT_LIST_DIR}/system/matrix.c
    ${CMAKE_CURRENT_LIST_DIR}/system/remainder.c
    ${AURORA}/lib/gx/regs.cpp ${AURORA}/lib/gx/dl.cpp ${AURORA}/lib/gx/attr_fmt.cpp
    ${AURORA}/lib/io.cpp ${AURORA}/lib/time.cpp
    ${CMAKE_CURRENT_LIST_DIR}/system/nod.cpp ${CMAKE_CURRENT_LIST_DIR}/system/log.cpp ${CMAKE_CURRENT_LIST_DIR}/system/sampler.cpp
    ${CMAKE_CURRENT_LIST_DIR}/system/counters.cpp
    ${CMAKE_CURRENT_LIST_DIR}/system/host.cpp
    ${CMAKE_CURRENT_LIST_DIR}/system/movie.cpp ${VITA_GX_FILES})
target_link_libraries(vita_aurora PRIVATE vita_game_flags)
target_include_directories(vita_aurora PRIVATE ${CMAKE_CURRENT_LIST_DIR}/aurora
    ${CMAKE_CURRENT_LIST_DIR}/system/nod ${AURORA}/lib ${VITA_XXHASH_DIR})
target_compile_definitions(vita_aurora PRIVATE XXH_INLINE_ALL)
option(VITA_SAMPLER "Write profile.bin to ux0:data/dusklight_vita, for tools/profile.py" OFF)
if (VITA_SAMPLER)
    target_compile_definitions(vita_aurora PRIVATE VITA_SAMPLER)
endif ()
option(VITA_DRY_RUN "Draw nothing, but do all work of the processor for it. To measure in an emulator" OFF)
if (VITA_DRY_RUN)
    set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/gx/draw.cpp PROPERTIES COMPILE_DEFINITIONS VITA_DRY_RUN)
endif ()
option(VITA_CAPTURE "Write frames to ux0:data/dusklight_vita/frames, for tools/framereplay" OFF)
if (VITA_CAPTURE)
    target_compile_definitions(vita_aurora PRIVATE VITA_CAPTURE)
endif ()

# The hash containers of Abseil are not all in its headers.
add_library(vita_abseil STATIC ${VITA_ABSEIL_DIR}/absl/container/internal/raw_hash_set.cc
    ${VITA_ABSEIL_DIR}/absl/hash/internal/hash.cc ${VITA_ABSEIL_DIR}/absl/hash/internal/city.cc
    ${VITA_ABSEIL_DIR}/absl/hash/internal/low_level_hash.cc)
target_include_directories(vita_abseil PRIVATE ${VITA_ABSEIL_DIR})

add_executable(dusklight_vita)
target_link_libraries(dusklight_vita PRIVATE vita_game vita_dusk vita_aurora
    -Wl,--gc-sections -Wl,--no-enum-size-warning
    # vita-elf-create writes its tables behind the code, and fails if the data starts right there.
    -Wl,--defsym=__sce_headroom=0x4000
    -Wl,--start-group ${JSYSTEM_LIBRARIES} -Wl,--end-group vita_abseil
    fmt SDL3 z m
    # The C++ library asks for the thread functions by weak names, which alone do not link them.
    -Wl,--whole-archive -lpthread -Wl,--no-whole-archive
    SceShaccCgExt SceShaccCg_stub taihen_stub SceKernelThreadMgr_stub
    # Named by parts of SDL that the game never calls.
    SceAudioIn_stub SceCamera_stub SceCommonDialog_stub SceHid_stub SceIme_stub
    SceAudio_stub SceCtrl_stub SceDisplay_stub SceGxm_stub SceJpeg_stub_weak SceKernelDmacMgr_stub SceMotion_stub
    ScePerf_stub_weak ScePower_stub SceRtc_stub SceSysmodule_stub SceTouch_stub)

if (VITA_TRAINING)
    target_link_libraries(dusklight_vita PRIVATE gcov)
endif ()

# The package. It holds no game data: the game reads the disc image from ux0:data/dusklight_vita.
include("${VITASDK}/share/vita.cmake" REQUIRED)
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")  # 365 MiB of main memory
vita_create_self(dusklight_eboot.bin dusklight_vita UNSAFE)
# Which build a log is from.
execute_process(COMMAND git describe --always --dirty --exclude=* WORKING_DIRECTORY ${CMAKE_SOURCE_DIR} OUTPUT_VARIABLE VITA_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/system/main.cpp PROPERTIES COMPILE_DEFINITIONS "VITA_COMMIT=\"${VITA_COMMIT}\"")

set(VITA_SHADER_LIST "" CACHE FILEPATH "The shaders.list of consoles that played before, so that this one knows early what to compile")
set(VITA_PACKAGE_FILES FILE ${CMAKE_CURRENT_LIST_DIR}/../sceneviewer/sce_sys/icon0.png sce_sys/icon0.png)
if (VITA_SHADER_LIST)
    # With their texts, make_package.py can compile them on a PC. The program that writes these runs on this
    # computer, so it is a project of its own, with the compiler of this computer.
    include(ExternalProject)
    set(shadertext ${CMAKE_BINARY_DIR}/shadertext/shadertext)
    ExternalProject_Add(shadertext SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../tools/shadertext
        BINARY_DIR ${CMAKE_BINARY_DIR}/shadertext CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DXXHASH_DIR=${VITA_XXHASH_DIR}
        BUILD_ALWAYS ON BUILD_BYPRODUCTS ${shadertext} INSTALL_COMMAND "")
    add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/shaders.cg
        COMMAND ${shadertext} ${VITA_SHADER_LIST} ${CMAKE_BINARY_DIR}/shaders.cg
        DEPENDS shadertext ${shadertext} ${VITA_SHADER_LIST} VERBATIM)
    list(APPEND VITA_PACKAGE_FILES FILE ${VITA_SHADER_LIST} shaders.list FILE ${CMAKE_BINARY_DIR}/shaders.cg shaders.cg)
endif ()
set(VITA_MODS "" CACHE STRING "Mods (.dusk files, separated by ;) to put into the package")
foreach (mod IN LISTS VITA_MODS)
    get_filename_component(name ${mod} NAME)
    list(APPEND VITA_PACKAGE_FILES FILE ${mod} mods/${name})
endforeach ()
vita_create_vpk(dusklight_vita.vpk DUSKTP001 dusklight_eboot.bin
    VERSION "00.01"
    NAME "Dusklight Vita"
    ${VITA_PACKAGE_FILES})
