# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The KAAL-M engine (core/src/kaalm) as a static library, its tests (tests/kaalm) and the signal generator tool.
file(GLOB KM_SRC CONFIGURE_DEPENDS ${ONAIR_ROOT}/core/src/kaalm/*.cpp)
if(KM_SRC)
  add_library(kaalm STATIC ${KM_SRC})
  target_include_directories(kaalm PUBLIC ${ONAIR_ROOT}/core/include)
  include(${ONAIR_ROOT}/cmake/kava.cmake)
  target_link_libraries(kaalm PUBLIC kava)
  if(NOT MSVC)
    target_compile_options(kaalm PRIVATE -ffp-contract=off)   # deterministic float
  endif()
  file(GLOB KM_TESTS CONFIGURE_DEPENDS ${ONAIR_ROOT}/tests/kaalm/test_kaalm_*.cpp)
  foreach(src ${KM_TESTS})
    get_filename_component(stem ${src} NAME_WE)
    add_executable(${stem} ${src})
    target_link_libraries(${stem} PRIVATE kaalm)
    add_test(NAME ${stem} COMMAND ${stem})
    if(stem STREQUAL "test_kaalm_cellcount" OR stem STREQUAL "test_kaalm_stoponfail")   # fast: in the fast lane (quick.yml)
      set_tests_properties(${stem} PROPERTIES LABELS quick)
    endif()
  endforeach()
  if(EXISTS ${ONAIR_ROOT}/tools/kaalm_gen_cli.cpp)
    add_executable(kaalm_gen_cli ${ONAIR_ROOT}/tools/kaalm_gen_cli.cpp)
    target_link_libraries(kaalm_gen_cli PRIVATE kaalm)
  endif()
endif()
