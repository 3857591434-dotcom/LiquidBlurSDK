cmake_minimum_required(VERSION 3.22)

# Liquid Glass On Vulcan — optional LiquidBlurSDK plugin.
# Expects the parent scope to provide:
#   LIQUIDBLUR_GLSLC, Python3_EXECUTABLE, LIQUIDBLUR_VULKAN_LINK,
#   LIQUIDBLUR_BUILD_SHARED, GEN_DIR

set(LIQUIDGLASS_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${LIQUIDGLASS_GEN_DIR}")

set(GLASS_SPV "${LIQUIDGLASS_GEN_DIR}/glass.spv")
set(GLASS_HEADER "${LIQUIDGLASS_GEN_DIR}/glass_spv.h")
add_custom_command(
  OUTPUT "${GLASS_SPV}" "${GLASS_HEADER}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${LIQUIDGLASS_GEN_DIR}"
  COMMAND "${LIQUIDBLUR_GLSLC}" --target-env=vulkan1.1 -O
          "${CMAKE_CURRENT_SOURCE_DIR}/shaders/glass.comp"
          -o "${GLASS_SPV}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/bin2header.py"
          "${GLASS_SPV}" "${GLASS_HEADER}" "kglass"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/glass.comp"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/bin2header.py"
  VERBATIM)
add_custom_target(liquidglass_shaders DEPENDS "${GLASS_HEADER}")

set(LIQUIDGLASS_SOURCES src/GlassSDK.cpp)
if(LIQUIDBLUR_BUILD_SHARED)
  add_library(liquidglass SHARED ${LIQUIDGLASS_SOURCES})
  target_compile_definitions(liquidglass PRIVATE LIQUIDGLASS_BUILD_SHARED=1)
else()
  add_library(liquidglass STATIC ${LIQUIDGLASS_SOURCES})
endif()
add_library(LiquidGlass::SDK ALIAS liquidglass)

target_sources(liquidglass PRIVATE "${GLASS_HEADER}")
add_dependencies(liquidglass liquidglass_shaders)
set_target_properties(liquidglass PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(liquidglass PUBLIC cxx_std_17)
target_include_directories(liquidglass
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${LIQUIDGLASS_GEN_DIR}")

if(MSVC)
  target_compile_options(liquidglass PRIVATE /W4)
else()
  target_compile_options(liquidglass PRIVATE -Wall -Wextra -Wpedantic
      -fvisibility=hidden -fvisibility-inlines-hidden
      -Wno-missing-field-initializers)
endif()
if(ANDROID)
  target_link_options(liquidglass PRIVATE "-Wl,-z,max-page-size=16384")
endif()
if(LIQUIDBLUR_BUILD_SHARED AND NOT MSVC)
  target_link_options(liquidglass PRIVATE "-Wl,--exclude-libs,ALL")
endif()
target_link_libraries(liquidglass PUBLIC ${LIQUIDBLUR_VULKAN_LINK})

install(TARGETS liquidglass
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/" DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
