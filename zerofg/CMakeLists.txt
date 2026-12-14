cmake_minimum_required(VERSION 3.22)
project(larpfg_zerofg VERSION 0.2.0 LANGUAGES CXX)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "64-bit build required")
endif()
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(FetchContent)
# Vulkan-Headers v1.3.296. Use only the headers and the installed system loader.
FetchContent_Declare(vkh
  URL https://codeload.github.com/KhronosGroup/Vulkan-Headers/tar.gz/29f979ee5aa58b7b005f805ea8df7a855c39ff37
  URL_HASH SHA256=dfc96c55d7e481c42b917706ff52205d47c0f0957c8c2a60766ee781f16d18bd
  SOURCE_SUBDIR include)
FetchContent_MakeAvailable(vkh)
set(ZEROFG_VULKAN_HEADERS_DIR "${vkh_SOURCE_DIR}/include" CACHE PATH "" FORCE)
set(ZEROFG_PREBUILT_SHADERS ON CACHE STRING "" FORCE)
FetchContent_Declare(zerofg
  URL https://codeload.github.com/hy300leosquizz-ctrl/ZeroFG/tar.gz/1e4b887c535d68d94051a9603026d04f60994e0b
  URL_HASH SHA256=a7431054a0e3d9333b984c805c7008fcfe2d5bf156404b5cd5d542498f990f2a)
FetchContent_MakeAvailable(zerofg)
# Upstream records both clears inside Interpolate. A host barrier outside
# the call cannot order them. Compile a marked copy, leaving the fetch intact.
set(df "${zerofg_SOURCE_DIR}/src/df/df_context.cc")
file(SHA256 "${df}" df_hash)
if(NOT df_hash STREQUAL "e33446e1ec77e00103946366b800cc2707af75f9e222e1d4df82ec46b1536ce6")
  message(FATAL_ERROR "Review the ReallyZero cleanup barrier against this revision")
endif()
file(READ "${df}" original)
set(needle "dispatch_.cmd_fill_buffer(cmd, clean_.buffer(), 0, 64 +")
string(REPLACE "${needle}" [=[// LarpFG modification: order camera scratch use before cleanup clear.
      MemoryBarrier(cmd, kCompute | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                    VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
      dispatch_.cmd_fill_buffer(cmd, clean_.buffer(), 0, 64 +]=] fixed "${original}")
if(fixed STREQUAL original)
  message(FATAL_ERROR "Cleanup barrier was not applied")
endif()
set(copy "${CMAKE_CURRENT_BINARY_DIR}/larpfg_df_context.cc")
file(WRITE "${copy}" "// Modified by LarpFG under Apache-2.0. See NOTICE.\n${fixed}")
set_source_files_properties("${df}" TARGET_DIRECTORY zerofg PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(zerofg PRIVATE "${copy}")
add_executable(larpfg-zerofg main.cpp)
target_link_libraries(larpfg-zerofg PRIVATE zerofg::zerofg ${CMAKE_DL_LIBS})
target_compile_definitions(larpfg-zerofg PRIVATE VK_NO_PROTOTYPES NOMINMAX WIN32_LEAN_AND_MEAN)
if(WIN32)
  target_link_libraries(larpfg-zerofg PRIVATE d3d11 dxgi windowsapp user32)
endif()
if(MSVC)
  target_compile_options(larpfg-zerofg PRIVATE /bigobj /utf-8)
endif()
enable_testing()
add_test(NAME diagnostics COMMAND larpfg-zerofg --self-test)
add_test(NAME help COMMAND larpfg-zerofg --help)
install(TARGETS larpfg-zerofg RUNTIME DESTINATION .)
install(FILES README.md LICENSE NOTICE run-benchmark.bat run-live-preview.bat DESTINATION .)
install(FILES "${zerofg_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME ZeroFG-Apache-2.0.txt)
install(FILES "${zerofg_SOURCE_DIR}/ATTRIBUTION.md" DESTINATION licenses RENAME ZeroFG-ATTRIBUTION.md)
install(FILES "${vkh_SOURCE_DIR}/LICENSE.md" DESTINATION licenses RENAME Vulkan-Headers-LICENSE.md)

