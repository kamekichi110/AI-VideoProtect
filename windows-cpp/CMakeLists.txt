cmake_minimum_required(VERSION 3.20)
project(AI-VideoProtect VERSION 0.1.0 LANGUAGES CXX)

# AI-VideoProtect (Windows C++ version)
#   AI-VideoProtect.exe : GUI (Windows, GUI subsystem; CLI args also work)
#   aivideoprotect.exe  : CLI (console subsystem; scripts should use this)
# Both share the same core. On non-Windows both are plain CLI binaries,
# which is how the Linux test build exercises the exact same code paths
# (core, ffmpeg pipeline) minus the Win32 GUI/process layer.
# ffmpeg/ffprobe are external processes, never linked.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Static CRT on MSVC so the exe runs without the VC++ redistributable.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(aivp_core STATIC
  src/core.cpp
  src/sha256.cpp
  src/numpy_permutation.cpp
  src/process.cpp
  src/ffmpeg_runner.cpp
  src/selftest.cpp
)
target_include_directories(aivp_core PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(aivp_core PUBLIC Threads::Threads)

if(MSVC)
  target_compile_options(aivp_core PRIVATE /utf-8 /W4 /permissive-)
else()
  target_compile_options(aivp_core PRIVATE -Wall -Wextra)
endif()

# GUI binary (console CLI on non-Windows).
if(WIN32)
  add_executable(AI-VideoProtect WIN32 src/main.cpp src/gui_win32.cpp)
  target_link_libraries(AI-VideoProtect PRIVATE aivp_core
    comctl32 comdlg32 shell32)
  target_compile_definitions(AI-VideoProtect PRIVATE UNICODE _UNICODE)
else()
  add_executable(AI-VideoProtect src/main.cpp)
  target_link_libraries(AI-VideoProtect PRIVATE aivp_core)
endif()

# Console CLI binary.
add_executable(aivideoprotect src/main.cpp)
target_compile_definitions(aivideoprotect PRIVATE AIVP_CONSOLE_MAIN)
target_link_libraries(aivideoprotect PRIVATE aivp_core)
if(WIN32)
  target_compile_definitions(aivideoprotect PRIVATE UNICODE _UNICODE)
  target_link_libraries(aivideoprotect PRIVATE shell32)
endif()

if(MSVC)
  foreach(tgt AI-VideoProtect aivideoprotect)
    target_compile_options(${tgt} PRIVATE /utf-8 /W4 /permissive-)
  endforeach()
endif()

enable_testing()
add_test(NAME selftest COMMAND aivideoprotect --selftest)

install(TARGETS AI-VideoProtect aivideoprotect RUNTIME DESTINATION .)
