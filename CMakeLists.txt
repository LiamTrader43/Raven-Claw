cmake_minimum_required(VERSION 3.20)
project(fireteam C CXX)

# The loader calls into Linux (System V ABI) code, so every function the game
# calls must be compiled with __attribute__((sysv_abi)). Only Clang supports
# that on Windows; MSVC's cl.exe does not.
if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR "Build with clang-cl (see build.ps1); MSVC cl.exe cannot compile sysv_abi functions.")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Dear ImGui (third_party/imgui, MIT) for the settings overlay.
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
set(IMGUI_SOURCES
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp ${IMGUI_DIR}/backends/imgui_impl_win32.cpp)

file(GLOB FIRETEAM_SOURCES CONFIGURE_DEPENDS src/*.c src/*.cpp src/shim/*.c)
add_executable(fireteam ${FIRETEAM_SOURCES} ${IMGUI_SOURCES})
target_include_directories(fireteam PRIVATE src ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(fireteam PRIVATE
  WIN32_LEAN_AND_MEAN NOMINMAX _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE UNICODE _UNICODE)
target_compile_options(fireteam PRIVATE
  -Wno-unused-parameter -Wno-unused-function -Wno-gnu-zero-variadic-macro-arguments -Wno-microsoft-anon-tag
  $<$<COMPILE_LANGUAGE:C>:-Wno-incompatible-pointer-types-discards-qualifiers>
  $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
target_link_libraries(fireteam PRIVATE ws2_32 iphlpapi opengl32 winmm synchronization shell32 bcrypt advapi32
  user32 gdi32 dwmapi imm32)

# The game is a non-PIE Linux executable linked at 0x400000. Keep this program
# far away from that range. (No large /STACK: Windows would put the main
# thread stack at 0x400000. The game runs on its own committed-stack thread.)
# High-entropy ASLR also keeps Windows from placing heaps and stacks in the
# low 4 GiB bottom-up, which is where the game must be mapped.
target_link_options(fireteam PRIVATE /DYNAMICBASE /HIGHENTROPYVA /LARGEADDRESSAWARE)

# fireteam-online.exe: opens the online player (fireteam.exe --join)
# without a console window, for players who only join games.
add_executable(join_online WIN32 src/launcher/join_online.c)
set_target_properties(join_online PROPERTIES OUTPUT_NAME "fireteam-online")
target_compile_definitions(join_online PRIVATE WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(join_online PRIVATE user32)
