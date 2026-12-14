cmake_minimum_required(VERSION 3.20)
project(larpfg_hlsl LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/flow.hlsl")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/flow.hlsl" FLOW_SOURCE)
configure_file(shader_source.h.in shader_source.h @ONLY)
add_library(larpfg_hlsl SHARED engine.cpp)
add_executable(shader_check shader_check.cpp)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/compiled_shaders.h"
  COMMAND $<TARGET_FILE:shader_check> "${CMAKE_CURRENT_BINARY_DIR}/compiled_shaders.h"
  DEPENDS shader_check "${CMAKE_CURRENT_SOURCE_DIR}/flow.hlsl"
  VERBATIM)
add_custom_target(compile_shaders DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/compiled_shaders.h")
add_dependencies(larpfg_hlsl compile_shaders)
foreach(target larpfg_hlsl shader_check)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(${target} PRIVATE d3dcompiler)
endforeach()
target_link_libraries(larpfg_hlsl PRIVATE d3d11 dxgi dcomp dwmapi user32)

# Standalone software-renderer regression executable, never in the release ZIP.
add_executable(shader_test shader_test.cpp)
add_dependencies(shader_test compile_shaders)
target_include_directories(shader_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(shader_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(shader_test PRIVATE d3d11 d3dcompiler)

# Isolated compute only. No WGC, overlay window or frame readback.
add_executable(larpfg-benchmark benchmark.cpp)
add_dependencies(larpfg-benchmark compile_shaders)
target_include_directories(larpfg-benchmark PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(larpfg-benchmark PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(larpfg-benchmark PRIVATE d3d11 dxgi)
