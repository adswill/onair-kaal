# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The tests of KASA (tests/kasa).
include(${ONAIR_ROOT}/cmake/engines.cmake)
if(TARGET kasa)
  file(GLOB KASA_TESTS CONFIGURE_DEPENDS ${ONAIR_ROOT}/tests/kasa/test_*.cpp)
  foreach(src ${KASA_TESTS})
    get_filename_component(stem ${src} NAME_WE)
    add_executable(${stem} ${src})
    target_link_libraries(${stem} PRIVATE kasa)
    add_test(NAME ${stem} COMMAND ${stem})
  endforeach()
  foreach(tool kasa_demo kasa_sweep)
    if(EXISTS ${ONAIR_ROOT}/tools/${tool}.cpp)
      add_executable(${tool} ${ONAIR_ROOT}/tools/${tool}.cpp)
      target_link_libraries(${tool} PRIVATE kasa)
    endif()
  endforeach()
endif()
