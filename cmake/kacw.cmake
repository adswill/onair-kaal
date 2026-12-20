# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# KACW (Morse with two bits a blip): the engine as a static library, and its tests (tests/kacw).
include_guard(GLOBAL)
file(GLOB KACW_SRC CONFIGURE_DEPENDS ${ONAIR_ROOT}/core/src/kacw/*.cpp)
add_library(kacw STATIC ${KACW_SRC})
target_include_directories(kacw PUBLIC ${ONAIR_ROOT}/core/include)
if(NOT MSVC)
  target_compile_options(kacw PRIVATE -ffp-contract=off)
endif()
file(GLOB KACW_TESTS CONFIGURE_DEPENDS ${ONAIR_ROOT}/tests/kacw/test_*.cpp)
foreach(src ${KACW_TESTS})
  get_filename_component(stem ${src} NAME_WE)
  add_executable(${stem} ${src})
  target_link_libraries(${stem} PRIVATE kacw)
  add_test(NAME ${stem} COMMAND ${stem})
endforeach()
add_executable(kacw_bench ${ONAIR_ROOT}/tests/kacw/bench_kacw.cpp)
target_link_libraries(kacw_bench PRIVATE kacw)
add_executable(kacw_demo ${ONAIR_ROOT}/tests/kacw/demo_kacw.cpp)
target_link_libraries(kacw_demo PRIVATE kacw)
add_test(NAME kacw_sweep COMMAND kacw_bench 20 6 quick)
set_tests_properties(kacw_sweep PROPERTIES LABELS slow TIMEOUT 1200)
