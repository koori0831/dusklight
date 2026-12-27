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
foreach (name IN ITEMS ABSEIL JSON TRACY)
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
target_precompile_headers(vita_game PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/include/dusk_pch.hpp>")

# What of src/dusk the game needs on the console.
add_library(vita_dusk OBJECT ${DUSK_FILES})
target_link_libraries(vita_dusk PRIVATE vita_game_flags)
target_precompile_headers(vita_dusk PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/include/dusk_pch.hpp>")
