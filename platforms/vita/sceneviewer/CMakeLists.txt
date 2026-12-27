cmake_minimum_required(VERSION 3.20)

if (NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if (NOT DEFINED ENV{VITASDK})
        message(FATAL_ERROR "Set VITASDK to the folder of the Vita SDK")
    endif ()
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake")
endif ()

project(scene_viewer CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)

# Packs made by tools/scenepack from the user's own disc. A package with packs in it holds game
# data: it is for the user's own console only.
set(SCENE_PACKS "" CACHE STRING "Scene packs (.dvpk) to put into the package")
set(TITLE_ID "DUSK00001")

add_executable(scene_viewer src/main.cpp src/gxm_device.cpp src/log.cpp src/overlay.cpp src/scene.cpp src/shader_cache.cpp)
target_compile_features(scene_viewer PRIVATE cxx_std_20)
target_compile_options(scene_viewer PRIVATE -O2 -Wall -Wextra -mtune=cortex-a9 -mfpu=neon)
target_link_libraries(scene_viewer PRIVATE
    SceShaccCgExt SceShaccCg_stub taihen_stub
    SceGxm_stub SceDisplay_stub SceCtrl_stub ScePower_stub SceKernelDmacMgr_stub)

vita_create_self(eboot.bin scene_viewer UNSAFE)

set(FILES FILE sce_sys/icon0.png sce_sys/icon0.png)
foreach (pack IN LISTS SCENE_PACKS)
    get_filename_component(name "${pack}" NAME)
    list(APPEND FILES FILE "${pack}" "scenes/${name}")
endforeach ()
vita_create_vpk(scene_viewer.vpk ${TITLE_ID} eboot.bin
    VERSION "00.01"
    NAME "Dusklight Scene Viewer"
    ${FILES})
