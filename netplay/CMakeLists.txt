# Standalone relay/protocol probes. This is NOT part of the game build and
# does not modify the game or its CMakeLists; it only compiles recomp-net (the
# exact protocol library the GBA netplay runtime links) plus a tiny driver.
#
#   cmake -S netplay -B netplay/build -G Ninja
#   cmake --build netplay/build
#   python3 netplay/session_relay_test.py netplay/build/session_probe
cmake_minimum_required(VERSION 3.16)
project(mf_netplay_relay_probe C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(RNET_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(RNET_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(RNET_ENABLE_ICE OFF CACHE BOOL "" FORCE)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../gbarecomp/external/recomp-net"
                 recomp-net EXCLUDE_FROM_ALL)

add_executable(session_probe session_probe.c)
target_link_libraries(session_probe PRIVATE recomp_net)
if(UNIX)
  target_compile_options(session_probe PRIVATE -Wall -Wextra)
endif()
