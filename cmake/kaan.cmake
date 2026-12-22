# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis

# The prebuilt KAAN analog audio mode library (kaan/include/kaan/kaan.h, kaan/lib/<platform>/libkaan.a) and KAAN stereo (kaan/stereo.h,
# libkaanstereo.a), KAHY-TV (kaan/kahy_phy.h, libkahy.a: macOS arm64 only for now, linked by app/kaalapp/kaalapp.cmake; Windows and Linux are owed), KAAN-TV (kaan/tv.h, libkaantv.a), KASI (kaan/kasi.h, libkasi.a), LICENSE-KAAN. Defines the target `kaan`.
if(NOT TARGET kaan)
  if(APPLE AND (CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64" OR CMAKE_OSX_ARCHITECTURES STREQUAL "arm64"))
    set(KAAN_PLATFORM macos-arm64)
  elseif(WIN32 AND NOT MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(KAAN_PLATFORM windows-ucrt64)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    set(KAAN_PLATFORM linux-x86_64)
  else()
    message(FATAL_ERROR "No prebuilt KAAN library for this platform (${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}). There are builds for macOS arm64, Linux x86_64 and Windows UCRT64.")
  endif()
  add_library(kaan STATIC IMPORTED GLOBAL)
  set_target_properties(kaan PROPERTIES
    IMPORTED_LOCATION ${CMAKE_CURRENT_LIST_DIR}/../kaan/lib/${KAAN_PLATFORM}/libkaan.a
    INTERFACE_INCLUDE_DIRECTORIES ${CMAKE_CURRENT_LIST_DIR}/../kaan/include
    INTERFACE_LINK_LIBRARIES "${CMAKE_CURRENT_LIST_DIR}/../kaan/lib/${KAAN_PLATFORM}/libkaanstereo.a;${CMAKE_CURRENT_LIST_DIR}/../kaan/lib/${KAAN_PLATFORM}/libkaantv.a;${CMAKE_CURRENT_LIST_DIR}/../kaan/lib/${KAAN_PLATFORM}/libkasi.a;${CMAKE_CURRENT_LIST_DIR}/../kaan/lib/${KAAN_PLATFORM}/libkaanvoice.a;${CMAKE_CURRENT_LIST_DIR}/../kaan/lib/${KAAN_PLATFORM}/libkaanamst.a"
    IMPORTED_LINK_INTERFACE_LANGUAGES CXX)
endif()
