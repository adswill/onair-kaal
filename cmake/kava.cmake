# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The prebuilt KAVA audio codec library (kava/include/kava.h, kava/lib/<platform>/libkava.a, LICENSE-KAVA). Defines the target `kava`.
if(NOT TARGET kava)
  if(APPLE AND (CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64" OR CMAKE_OSX_ARCHITECTURES STREQUAL "arm64"))
    set(KAVA_PLATFORM macos-arm64)
  elseif(WIN32 AND NOT MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(KAVA_PLATFORM windows-ucrt64)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    set(KAVA_PLATFORM linux-x86_64)
  else()
    message(FATAL_ERROR "No prebuilt KAVA library for this platform (${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}). There are builds for macOS arm64, Linux x86_64 and Windows UCRT64.")
  endif()
  # Another library file to use instead, of the same version as the ones in kava/lib.
  set(KAVA_LIBRARY "" CACHE FILEPATH "libkava.a to use instead of the one in kava/lib")
  add_library(kava STATIC IMPORTED GLOBAL)
  if(KAVA_LIBRARY)
    set(KAVA_FILE ${KAVA_LIBRARY})
  else()
    set(KAVA_FILE ${CMAKE_CURRENT_LIST_DIR}/../kava/lib/${KAVA_PLATFORM}/libkava.a)
  endif()
  set_property(TARGET kava PROPERTY INTERFACE_COMPILE_DEFINITIONS KAVA_HAS_MUSIC4=1)   # the new sound (kaalm/music4.h)
  set_target_properties(kava PROPERTIES
    IMPORTED_LOCATION ${KAVA_FILE}
    INTERFACE_INCLUDE_DIRECTORIES ${CMAKE_CURRENT_LIST_DIR}/../kava/include
    IMPORTED_LINK_INTERFACE_LANGUAGES CXX)
endif()
