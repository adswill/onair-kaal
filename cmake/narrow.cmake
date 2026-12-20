# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The tests of the KA-NARROW engine (tests/narrow) and its tools.
include(${ONAIR_ROOT}/cmake/engines.cmake)
if(TARGET narrow)
  file(GLOB NARROW_TESTS CONFIGURE_DEPENDS ${ONAIR_ROOT}/tests/narrow/test_*.cpp)
  foreach(src ${NARROW_TESTS})
    get_filename_component(stem ${src} NAME_WE)
    add_executable(${stem} ${src})
    target_link_libraries(${stem} PRIVATE narrow)
    add_test(NAME ${stem} COMMAND ${stem})
  endforeach()
  foreach(tool kams_demo kams_sweep)
    if(EXISTS ${ONAIR_ROOT}/tools/${tool}.cpp)
      add_executable(${tool} ${ONAIR_ROOT}/tools/${tool}.cpp)
      target_link_libraries(${tool} PRIVATE narrow)
    endif()
  endforeach()
endif()
