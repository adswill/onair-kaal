# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The tests of the KAAL-M engine (tests/kaalm) and the signal generator tool.
include(${ONAIR_ROOT}/cmake/engines.cmake)
if(TARGET kaalm)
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
  if(EXISTS ${ONAIR_ROOT}/tests/kaalm/kaalm_papr_bench.cpp)   # peak (PAPR) bench, run by hand: not a test
    add_executable(kaalm_papr_bench ${ONAIR_ROOT}/tests/kaalm/kaalm_papr_bench.cpp)
    target_link_libraries(kaalm_papr_bench PRIVATE kaalm)
    if(NOT MSVC)
      target_compile_options(kaalm_papr_bench PRIVATE -ffp-contract=off)
    endif()
  endif()
  if(EXISTS ${ONAIR_ROOT}/tools/kaalm_gen_cli.cpp)
    add_executable(kaalm_gen_cli ${ONAIR_ROOT}/tools/kaalm_gen_cli.cpp)
    target_link_libraries(kaalm_gen_cli PRIVATE kaalm)
  endif()
endif()
