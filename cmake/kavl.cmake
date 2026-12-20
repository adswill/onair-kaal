# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis

# KAVL (narrow-band AV1 video), the owner's own library, vendored in kavl/ (KAVL Source Licence: kavl/LICENSE, kavl/NOTICE). Defines the target kavlcore:
# the signal (frames, LDPC, transmitter, receiver, packet layer). It needs only threads.
if(NOT TARGET kavlcore)
  add_library(kavlcore STATIC
    ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_common.cpp ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_tables.cpp ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_ldpc.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_resampler.cpp ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_phy.cpp ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_rx.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_av.cpp ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_media.cpp ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_fec.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../kavl/src/kavl_station.cpp)
  target_include_directories(kavlcore PUBLIC ${CMAKE_CURRENT_LIST_DIR}/../kavl/include PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../kavl/src)
  find_package(Threads REQUIRED)
  target_link_libraries(kavlcore PUBLIC Threads::Threads)
  if(WIN32)
    target_compile_definitions(kavlcore PUBLIC _USE_MATH_DEFINES NOMINMAX)
  endif()
endif()

# The app side of KAVL (kavl/engine): the transmit and receive engines, the player (AV1 with dav1d, Opus with libopus), the sound of KAVA, the pictures.
# ffmpeg is not linked: the engine runs the user's own ffmpeg program (found next to the app, else on PATH). dav1d and libopus come from the system
# (pkg-config: Homebrew, apt libdav1d-dev libopus-dev, MSYS2 mingw-w64-ucrt-x86_64-dav1d / -opus).
if(NOT TARGET kavlengine)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(KAVL_DAV1D REQUIRED IMPORTED_TARGET dav1d)
  pkg_check_modules(KAVL_OPUS REQUIRED IMPORTED_TARGET opus)
  set(KAVL_ENGINE_DIR ${CMAKE_CURRENT_LIST_DIR}/../kavl/engine)
  add_library(kavlengine STATIC ${KAVL_ENGINE_DIR}/process.cpp ${KAVL_ENGINE_DIR}/tx_engine.cpp ${KAVL_ENGINE_DIR}/rx_engine.cpp ${KAVL_ENGINE_DIR}/player.cpp
    ${KAVL_ENGINE_DIR}/kava_sound.cpp ${KAVL_ENGINE_DIR}/station_image.cpp ${KAVL_ENGINE_DIR}/live_feed.cpp)
  target_include_directories(kavlengine PUBLIC ${KAVL_ENGINE_DIR})
  target_link_libraries(kavlengine PUBLIC kavlcore kava PkgConfig::KAVL_DAV1D PkgConfig::KAVL_OPUS)
endif()
