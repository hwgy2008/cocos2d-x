cmake_minimum_required(VERSION 3.20)
project(ccshader LANGUAGES CXX)

# A program for the computer that builds the game, never for the device.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
# No runtime has to be installed next to it.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
option(CCSHADER_TESTS "Build the tests" ON)

set(BUILD_SHARED_LIBS OFF)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/glslang EXCLUDE_FROM_ALL)

add_library(ccshader-spirv-cross STATIC
    third_party/spirv-cross/spirv_cfg.cpp
    third_party/spirv-cross/spirv_cross.cpp
    third_party/spirv-cross/spirv_cross_parsed_ir.cpp
    third_party/spirv-cross/spirv_glsl.cpp
    third_party/spirv-cross/spirv_msl.cpp
    third_party/spirv-cross/spirv_parser.cpp)
target_include_directories(ccshader-spirv-cross SYSTEM PUBLIC third_party/spirv-cross)

# The engine reads what this tool writes, so both compile the same files.
set(PACKAGE_FOLDER ${CMAKE_CURRENT_SOURCE_DIR}/../../cocos/renderer/backend/shader)

find_package(Threads REQUIRED)
add_library(ccshader-core STATIC
    ${PACKAGE_FOLDER}/ShaderPackage.cpp ${PACKAGE_FOLDER}/ShaderPackage.h ${PACKAGE_FOLDER}/ShaderPrecision.h
    src/Builder.cpp src/Builder.h
    src/Diagnostics.h
    src/Discovery.cpp src/Discovery.h
    src/GlslEmitter.cpp src/GlslEmitter.h
    src/Preprocessor.cpp src/Preprocessor.h
    src/Shader.cpp src/Shader.h
    src/Spirv.cpp src/Spirv.h)
target_include_directories(ccshader-core PUBLIC src ${PACKAGE_FOLDER} PRIVATE third_party/glslang)
target_link_libraries(ccshader-core PRIVATE glslang SPIRV glslang-default-resource-limits ccshader-spirv-cross PUBLIC Threads::Threads)

add_executable(ccshader src/main.cpp)
target_link_libraries(ccshader PRIVATE ccshader-core)
foreach(target ccshader-core ccshader)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /permissive-)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endforeach()

if(CCSHADER_TESTS)
    enable_testing()
    add_executable(ccshader-tests tests/CcshaderTest.cpp)
    target_link_libraries(ccshader-tests PRIVATE ccshader-core)
    if(MSVC)
        target_compile_options(ccshader-tests PRIVATE /W4 /utf-8 /permissive-)
    endif()
    add_test(NAME ccshader-tests COMMAND ccshader-tests)
endif()
