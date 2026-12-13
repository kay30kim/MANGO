# memgov-studio: host viewer, recorder, policy solver and fallback controller for memgov on QNX 8.0.
#
#   cmake -S host/memgov-studio -B .build/studio -G "MinGW Makefiles"   (or Ninja / Unix Makefiles)
#   cmake --build .build/studio -j
#
# HiGHS (MIT) is fetched as source and built statically. For an offline build point CMake at a local
# HiGHS 1.16.0 source tree: -DFETCHCONTENT_SOURCE_DIR_HIGHS=<path>
cmake_minimum_required(VERSION 3.16)
project(memgov_studio VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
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

# The web UI and the scenario battery are compiled into the executable.
set(EMBED_CPP ${CMAKE_CURRENT_BINARY_DIR}/embedded.cpp)
add_custom_command(
  OUTPUT ${EMBED_CPP}
  COMMAND ${CMAKE_COMMAND} -DOUT=${EMBED_CPP}
          -DINDEX=${CMAKE_CURRENT_SOURCE_DIR}/web/index.html
          -DBATTERY=${CMAKE_CURRENT_SOURCE_DIR}/../../scenarios/battery.json
          -P ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html ${CMAKE_CURRENT_SOURCE_DIR}/../../scenarios/battery.json
          ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
  VERBATIM)

set(CORE_SOURCES
  src/json.cpp src/util.cpp src/sys.cpp src/optimizer.cpp src/solver.cpp src/control.cpp
  src/advisor.cpp src/ml_advisor.cpp src/openai_advisor.cpp src/session.cpp src/report.cpp
  src/scenario.cpp src/experiment.cpp src/capacity.cpp src/sdv.cpp src/evidence.cpp src/bench.cpp
  src/studio.cpp src/manual_advisor.cpp src/http.cpp ${EMBED_CPP})

add_library(studio_core STATIC ${CORE_SOURCES})
target_include_directories(studio_core PUBLIC src)
target_compile_definitions(studio_core PUBLIC STUDIO_VERSION="${PROJECT_VERSION}"
                           STUDIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(studio_core PUBLIC highs::highs)
if(MINGW)
  target_compile_definitions(studio_core PUBLIC __USE_MINGW_ANSI_STDIO=1)
endif()
if(WIN32)
  target_link_libraries(studio_core PUBLIC ws2_32 shell32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(studio_core PUBLIC Threads::Threads)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(studio_core PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(memgov-studio src/main.cpp)
target_link_libraries(memgov-studio PRIVATE studio_core)
if(MINGW)
  target_link_options(memgov-studio PRIVATE -static)
endif()

add_executable(studio_test tests/studio_test.cpp)
target_link_libraries(studio_test PRIVATE studio_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(studio_test PRIVATE -Wall -Wextra -Werror)
endif()
if(MINGW)
  target_link_options(studio_test PRIVATE -static)
endif()
