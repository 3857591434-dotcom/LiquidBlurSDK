cmake_minimum_required(VERSION 3.22)
project(LiquidBlurSDK VERSION 0.3.0 LANGUAGES CXX)

option(LIQUIDBLUR_BUILD_SHARED "Build libliquidblur as a shared library" OFF)
option(LIQUIDBLUR_BUILD_DEMO "Build the host Vulkan demo (ignored on Android)" ON)
option(LIQUIDBLUR_BUILD_LIQUID_GLASS "Build the Liquid Glass On Vulcan plugin" ON)
set(LIQUIDBLUR_GLSLC "" CACHE FILEPATH "Path to glslc (Vulkan SDK or NDK shader-tools)")

# ---- Vulkan loader / headers -------------------------------------------------
if(ANDROID)
  find_library(LIQUIDBLUR_VULKAN_LIBRARY NAMES vulkan REQUIRED)
  set(LIQUIDBLUR_VULKAN_LINK ${LIQUIDBLUR_VULKAN_LIBRARY})
else()
  find_package(Vulkan REQUIRED)
  set(LIQUIDBLUR_VULKAN_LINK Vulkan::Vulkan)
endif()

# ---- glslc ------------------------------------------------------------------
set(_glslc_hints
    "$ENV{VULKAN_SDK}/bin"
    "$ENV{VULKAN_SDK}/Bin"
    "$ENV{ANDROID_NDK_HOME}/shader-tools/linux-x86_64"
    "$ENV{ANDROID_NDK_HOME}/shader-tools/darwin-x86_64"
    "$ENV{ANDROID_NDK_HOME}/shader-tools/windows-x86_64")
if(ANDROID AND CMAKE_ANDROID_NDK)
  file(GLOB _ndk_glslc "${CMAKE_ANDROID_NDK}/shader-tools/*/glslc")
  foreach(_path IN LISTS _ndk_glslc)
    get_filename_component(_dir "${_path}" DIRECTORY)
    list(APPEND _glslc_hints "${_dir}")
  endforeach()
endif()
if(NOT LIQUIDBLUR_GLSLC)
  find_program(LIQUIDBLUR_GLSLC NAMES glslc HINTS ${_glslc_hints})
endif()
if(NOT LIQUIDBLUR_GLSLC)
  message(FATAL_ERROR
    "glslc was not found. LiquidBlurSDK is Vulkan-only and its SPIR-V is compiled at build time.\n"
    "Set -DLIQUIDBLUR_GLSLC=/path/to/glslc (Vulkan SDK, or <NDK>/shader-tools/<host>/glslc).")
endif()
message(STATUS "LiquidBlurSDK: glslc = ${LIQUIDBLUR_GLSLC}")

# ---- SDK library -------------------------------------------------------------
set(LB_SOURCES src/BlurSDK.cpp)
if(LIQUIDBLUR_BUILD_SHARED)
  add_library(liquidblur SHARED ${LB_SOURCES})
else()
  add_library(liquidblur STATIC ${LB_SOURCES})
endif()
add_library(LiquidBlur::SDK ALIAS liquidblur)
set_target_properties(liquidblur PROPERTIES
    POSITION_INDEPENDENT_CODE ON)
target_compile_features(liquidblur PUBLIC cxx_std_17)
target_include_directories(liquidblur
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
  target_compile_options(liquidblur PRIVATE /W4)
  if(LIQUIDBLUR_BUILD_SHARED)
    target_compile_definitions(liquidblur PRIVATE LIQUIDBLUR_BUILD_SHARED=1)
  endif()
else()
  target_compile_options(liquidblur PRIVATE -Wall -Wextra -Wpedantic
      -fvisibility=hidden -fvisibility-inlines-hidden)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # Vulkan's C structs are conventionally initialized with {VK_STRUCTURE_TYPE_...};
    # the remaining members are value-initialized to zero by C++ aggregate init.
    target_compile_options(liquidblur PRIVATE -Wno-missing-field-initializers)
  endif()
endif()
if(ANDROID)
  # Android 15+ devices may use 16 KB pages; NDK r26+ can emit 16 KB-aligned
  # shared libraries while remaining compatible with 4 KB devices.
  target_link_options(liquidblur PRIVATE "-Wl,-z,max-page-size=16384")
endif()
if(LIQUIDBLUR_BUILD_SHARED AND NOT MSVC)
  # Keep statically linked libc++ / runtime symbols out of the dynamic symbol table.
  target_link_options(liquidblur PRIVATE "-Wl,--exclude-libs,ALL")
endif()
target_link_libraries(liquidblur PUBLIC ${LIQUIDBLUR_VULKAN_LINK})

find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")
set(LB_SHADER_HEADERS)
foreach(SHADER copy downsample gaussian)
  set(SPV "${GEN_DIR}/${SHADER}.spv")
  set(HEADER "${GEN_DIR}/${SHADER}_spv.h")
  add_custom_command(
    OUTPUT "${SPV}" "${HEADER}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${GEN_DIR}"
    COMMAND "${LIQUIDBLUR_GLSLC}"
            --target-env=vulkan1.1 -O
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SHADER}.comp"
            -o "${SPV}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bin2header.py"
            "${SPV}" "${HEADER}" "k${SHADER}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SHADER}.comp"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bin2header.py"
    VERBATIM)
  list(APPEND LB_SHADER_HEADERS "${HEADER}")
endforeach()
add_custom_target(liquidblur_shaders DEPENDS ${LB_SHADER_HEADERS})
target_sources(liquidblur PRIVATE ${LB_SHADER_HEADERS})
add_dependencies(liquidblur liquidblur_shaders)
target_include_directories(liquidblur PRIVATE "${GEN_DIR}")

message(STATUS "LiquidBlurSDK: Vulkan 1.1-only backend (SPIR-V target vulkan1.1)")

include(GNUInstallDirs)

# ---- Liquid Glass On Vulcan plugin -------------------------------------------
if(LIQUIDBLUR_BUILD_LIQUID_GLASS)
  add_subdirectory(plugins/liquid_glass)
endif()

# ---- Host demo ---------------------------------------------------------------
if(LIQUIDBLUR_BUILD_DEMO AND NOT ANDROID)
  add_subdirectory(demo)
endif()

# ---- Install ----------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS liquidblur
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES README.md VERSION LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
