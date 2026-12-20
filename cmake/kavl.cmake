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
