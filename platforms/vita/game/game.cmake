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
# -fno-aggressive-loop-optimizations: some loops of the original walk past the end of one member
#   into the next. GCC may otherwise cut them short.
# -fsigned-char: like the original.
add_compile_options(-mtune=cortex-a9 -mfpu=neon -fno-short-enums -fsigned-char
    -fno-aggressive-loop-optimizations -ffunction-sections -fdata-sections -Wno-multichar
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-trigraphs> $<$<COMPILE_LANGUAGE:CXX>:-Wno-deprecated-declarations>)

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

foreach (library IN LISTS JSYSTEM_LIBRARIES)
    target_link_libraries(${library} PRIVATE vita_game_flags)
endforeach ()

# The console has its own entry point.
list(REMOVE_ITEM DOLZEL_FILES src/m_Do/m_Do_main.cpp)

add_library(vita_game OBJECT ${DOLZEL_FILES} ${Z2AUDIOLIB_FILES} ${SSYSTEM_FILES} ${REL_FILES} ${DOLPHIN_FILES})
target_link_libraries(vita_game PRIVATE vita_game_flags)
# These two name the disc reader of the desktop build, whose header needs the hash library.
set_source_files_properties(src/d/d_msg_object.cpp src/d/d_s_logo.cpp PROPERTIES
    INCLUDE_DIRECTORIES ${VITA_XXHASH_DIR})
target_precompile_headers(vita_game PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/include/dusk_pch.hpp>")

# What of src/dusk the game needs on the console. Left out: the menus of the desktop (RmlUi, ImGui),
# and what belongs to its network, mod loader and window.
set(VITA_DUSK_FILES src/d/actor/d_a_alink_dusk.cpp src/dusk/extras.c)
foreach (name IN ITEMS OSContext OSMutex OSReport OSThread asserts autosave config dvd_asset
        game_clock game_combos game_mode globals gyro hq_minimap io language layout menu_pointer settings
        speedrun stubs touch_camera utilities version audio/Adpcm audio/DspStub audio/DuskAudioSystem
        audio/DuskDsp audio/JASCriticalSection
        interp/camera interp/frame_interpolation interp/line interp/material interp/particle
        interp/samples interp/vertex mods/item_actor mods/item_checks mods/item_gives)
    list(APPEND VITA_DUSK_FILES src/dusk/${name}.cpp)
endforeach ()
foreach (name IN ITEMS batch offset_ptr string cast)
    list(APPEND VITA_DUSK_FILES src/helpers/${name}.cpp)
endforeach ()
file(GLOB VITA_SYSTEM_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/system/*.cpp)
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
    ${AURORA}/lib/card/*.cpp ${AURORA}/lib/dolphin/card.cpp)
list(REMOVE_ITEM VITA_AURORA_FILES ${AURORA}/lib/dolphin/gx/GXCpu2Efb.cpp)
add_library(vita_aurora OBJECT ${VITA_AURORA_FILES}
    ${AURORA}/lib/gx/regs.cpp ${AURORA}/lib/gx/dl.cpp ${AURORA}/lib/gx/attr_fmt.cpp)
target_link_libraries(vita_aurora PRIVATE vita_game_flags)
target_include_directories(vita_aurora PRIVATE ${CMAKE_CURRENT_LIST_DIR}/aurora ${VITA_XXHASH_DIR})
