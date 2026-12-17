# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The tests of the KAAL-HF engine (tests/kaalhf) and its tools.
include(${ONAIR_ROOT}/cmake/engines.cmake)
if(TARGET kaalhf)
  file(GLOB KHF_TESTS CONFIGURE_DEPENDS ${ONAIR_ROOT}/tests/kaalhf/test_*.cpp)
  foreach(src ${KHF_TESTS})
    get_filename_component(stem ${src} NAME_WE)
    add_executable(${stem} ${src})
    target_link_libraries(${stem} PRIVATE kaalhf)
    add_test(NAME ${stem} COMMAND ${stem})
  endforeach()
  if(EXISTS ${ONAIR_ROOT}/tools/kaalhf_demo.cpp)
    add_executable(kaalhf_demo ${ONAIR_ROOT}/tools/kaalhf_demo.cpp)
    target_link_libraries(kaalhf_demo PRIVATE kaalhf)
  endif()
  if(EXISTS ${ONAIR_ROOT}/tools/kaalhf_rx.cpp)
    add_executable(kaalhf_rx ${ONAIR_ROOT}/tools/kaalhf_rx.cpp)
    target_link_libraries(kaalhf_rx PRIVATE kaalhf)
  endif()
endif()
