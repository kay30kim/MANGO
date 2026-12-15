# MANGO host and Studio.
#   mango-host    headless: policy solver, recorder, fallback ladder, link to the target, HTTP API.
#   mango-studio  the web UI only; it relays /api/* to a mango-host (no solver, no HiGHS).
#
#   cmake -S host/memgov-studio -B .build/studio -G "MinGW Makefiles"   (or Ninja / Unix Makefiles)
#   cmake --build .build/studio -j
#
# HiGHS (MIT) is fetched as source and built statically. For an offline build point CMake at a local
# HiGHS 1.16.0 source tree: -DFETCHCONTENT_SOURCE_DIR_HIGHS=<path>
cmake_minimum_required(VERSION 3.16)
project(mango_host VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# QNX hides its POSIX declarations (read, pipe, fcntl, ...) in strict ISO mode; gnu++17 defines _QNX_SOURCE.
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  set(CMAKE_CXX_EXTENSIONS ON)
else()
  set(CMAKE_CXX_EXTENSIONS OFF)
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(FetchContent)
set(FAST_BUILD ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_CXX_EXE OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZLIB OFF CACHE BOOL "" FORCE)
FetchContent_Declare(highs SYSTEM
  URL https://github.com/ERGO-Code/HiGHS/archive/refs/tags/v1.16.0.tar.gz
  URL_HASH SHA256=0fa9da512955fb08c6cca7bfb274ca12e8a0e8a12e44189bd6e0c355ce7701bc)
FetchContent_MakeAvailable(highs)

# The scenario battery is compiled into mango-host, the web UI into mango-studio.
set(EMBED_CPP ${CMAKE_CURRENT_BINARY_DIR}/embedded.cpp)
add_custom_command(
  OUTPUT ${EMBED_CPP}
  COMMAND ${CMAKE_COMMAND} -DOUT=${EMBED_CPP}
          -DBATTERY=${CMAKE_CURRENT_SOURCE_DIR}/../../scenarios/battery.json
          -P ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../../scenarios/battery.json ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
  VERBATIM)
set(EMBED_UI_CPP ${CMAKE_CURRENT_BINARY_DIR}/embedded_ui.cpp)
add_custom_command(
  OUTPUT ${EMBED_UI_CPP}
  COMMAND ${CMAKE_COMMAND} -DOUT=${EMBED_UI_CPP}
          -DINDEX=${CMAKE_CURRENT_SOURCE_DIR}/web/index.html
          -P ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
  VERBATIM)

# Shared by both programs: sockets, processes, strings, the HTTP header helpers and the UI relay.
add_library(ui_core STATIC src/sys.cpp src/util.cpp src/httpx.cpp src/ui.cpp)
target_include_directories(ui_core PUBLIC src)
if(MINGW)
  target_compile_definitions(ui_core PUBLIC __USE_MINGW_ANSI_STDIO=1)
endif()
if(WIN32)
  target_link_libraries(ui_core PUBLIC ws2_32 shell32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(ui_core PUBLIC Threads::Threads)
  if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    target_link_libraries(ui_core PUBLIC socket)
  endif()
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(ui_core PRIVATE -Wall -Wextra -Werror)
endif()

set(CORE_SOURCES
  src/json.cpp src/optimizer.cpp src/solver.cpp src/control.cpp
  src/ml_advisor.cpp src/sha256.cpp src/session.cpp src/report.cpp
  src/scenario.cpp src/experiment.cpp src/capacity.cpp src/sdv.cpp src/evidence.cpp src/bench.cpp
  src/studio.cpp src/http.cpp ${EMBED_CPP})

add_library(studio_core STATIC ${CORE_SOURCES})
target_compile_definitions(studio_core PUBLIC STUDIO_VERSION="${PROJECT_VERSION}"
                           STUDIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(studio_core PUBLIC highs::highs ui_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(studio_core PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(mango-host src/host_main.cpp)
target_link_libraries(mango-host PRIVATE studio_core)
if(MINGW)
  target_link_options(mango-host PRIVATE -static)
endif()

add_executable(mango-studio src/studio_main.cpp ${EMBED_UI_CPP})
target_link_libraries(mango-studio PRIVATE ui_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(mango-studio PRIVATE -Wall -Wextra -Werror)
endif()
if(MINGW)
  target_link_options(mango-studio PRIVATE -static)
endif()

add_executable(studio_test tests/studio_test.cpp)
target_link_libraries(studio_test PRIVATE studio_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(studio_test PRIVATE -Wall -Wextra -Werror)
endif()
if(MINGW)
  target_link_options(studio_test PRIVATE -static)
endif()
