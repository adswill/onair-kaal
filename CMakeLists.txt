# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# onair-kaal: the program, its tests and the KAAL-M engine.
#   cmake -S . -B build -G Ninja && cmake --build build -j3 && ctest --test-dir build
# (./build-kaal.sh does the same and checks your tools first.)
cmake_minimum_required(VERSION 3.20)
if(APPLE)
  project(onair-kaal VERSION 2.6 LANGUAGES C CXX OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 20)
else()
  project(onair-kaal VERSION 2.6 LANGUAGES C CXX)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(ONAIR_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
enable_testing()
add_compile_definitions(KAAL_APP_VERSION="${PROJECT_VERSION}")   # shown by About and --version (app/release/about.h)
include(${CMAKE_CURRENT_SOURCE_DIR}/app/kaalapp/kaalapp.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/kaalm.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/kaalhf.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/narrow.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/kasa.cmake)

# Where the program finds its FFmpeg libraries in a package: a macOS bundle (Contents/Frameworks), a Linux folder (lib/ next to the program) or, on
# Windows, the same folder as the .exe (nothing to set). tools/package.sh copies them there.
if(TARGET onair-kaal)
  if(APPLE)
    set_property(TARGET onair-kaal APPEND PROPERTY BUILD_RPATH "@executable_path/../Frameworks")
  elseif(UNIX)
    set_property(TARGET onair-kaal APPEND PROPERTY BUILD_RPATH "$ORIGIN/lib")
  endif()
endif()

# How long each test takes (tests/seconds.txt): ctest -j starts the long ones first, tools/ci_shares.sh splits them over the machines by it.
file(STRINGS tests/seconds.txt KAAL_SECONDS REGEX "^[a-z]")
foreach(line ${KAAL_SECONDS})
  string(REGEX MATCHALL "[^ ]+" part ${line})
  list(GET part 0 name)
  list(GET part 1 sec)
  if(TEST ${name})
    set_tests_properties(${name} PROPERTIES COST ${sec})
  endif()
endforeach()

# The fast lane builds only this (.github/workflows/quick.yml): the program, so every source still compiles, and the tests labelled quick.
add_custom_target(kaal_quick)
add_dependencies(kaal_quick ${KAAL_QUICK_TARGETS})
foreach(t onair-kaal test_kaalm_cellcount test_kaalm_stoponfail)
  if(TARGET ${t})
    add_dependencies(kaal_quick ${t})
  endif()
endforeach()
