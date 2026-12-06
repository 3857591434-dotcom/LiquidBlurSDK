cmake_minimum_required(VERSION 3.22)
project(liquidglassapp LANGUAGES CXX)

set(LIQUIDBLUR_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(LIQUIDBLUR_BUILD_LIQUID_GLASS ON CACHE BOOL "" FORCE)
set(LIQUIDBLUR_BUILD_SHARED OFF CACHE BOOL "" FORCE)

if(NOT LIQUIDBLUR_ROOT)
    message(FATAL_ERROR "LIQUIDBLUR_ROOT is not set. Pass -DLIQUIDBLUR_ROOT=/path/to/LiquidBlurSDK.")
endif()
if(NOT EXISTS "${LIQUIDBLUR_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "LIQUIDBLUR_ROOT does not point at LiquidBlurSDK: ${LIQUIDBLUR_ROOT}")
endif()

if(NOT LIQUIDBLUR_GLSLC)
    set(LIQUIDBLUR_GLSLC "${CMAKE_ANDROID_NDK}/shader-tools/linux-x86_64/glslc"
        CACHE FILEPATH "NDK glslc" FORCE)
endif()

add_subdirectory("${LIQUIDBLUR_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/liquidblur")

find_library(VULKAN_LIBRARY vulkan REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")
set(SHADER_HEADERS)
foreach(SHADER fullscreen.vert fullscreen.frag)
    string(REPLACE "." "_" SHADER_ID "${SHADER}")
    set(SPV "${GEN_DIR}/${SHADER_ID}.spv")
    set(HEADER "${GEN_DIR}/${SHADER_ID}_spv.h")
    add_custom_command(
        OUTPUT "${SPV}" "${HEADER}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GEN_DIR}"
        COMMAND "${LIQUIDBLUR_GLSLC}" --target-env=vulkan1.1 -O
                "${CMAKE_CURRENT_SOURCE_DIR}/${SHADER}" -o "${SPV}"
        COMMAND "${Python3_EXECUTABLE}" "${LIQUIDBLUR_ROOT}/cmake/bin2header.py"
                "${SPV}" "${HEADER}" "k${SHADER_ID}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${SHADER}"
                "${LIQUIDBLUR_ROOT}/cmake/bin2header.py"
        VERBATIM)
    list(APPEND SHADER_HEADERS "${HEADER}")
endforeach()
add_custom_target(liquidglassapp_shaders DEPENDS ${SHADER_HEADERS})

add_library(liquidglassapp SHARED native.cpp)
target_sources(liquidglassapp PRIVATE ${SHADER_HEADERS})
add_dependencies(liquidglassapp liquidglassapp_shaders)
target_include_directories(liquidglassapp PRIVATE "${GEN_DIR}")
target_compile_features(liquidglassapp PRIVATE cxx_std_17)
target_compile_options(liquidglassapp PRIVATE -Wall -Wextra -Wpedantic
        -Wno-missing-field-initializers)
target_link_options(liquidglassapp PRIVATE "-Wl,-z,max-page-size=16384")
target_link_libraries(liquidglassapp PRIVATE
        liquidblur liquidglass
        "${VULKAN_LIBRARY}" android log)
