cmake_minimum_required(VERSION 3.20)
project(scenepack CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif ()

add_executable(scenepack main.cpp disc.cpp j3d.cpp material_shader.cpp texture.cpp)
if (NOT MSVC)
    target_compile_options(scenepack PRIVATE -Wall -Wextra)
endif ()
