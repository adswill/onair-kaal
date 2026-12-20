# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

# The KAAL-M and KAAL-HF engines as static libraries: compiled once, for the program and for the tests of the engines, so the tests check the code that ships.
include_guard(GLOBAL)
include(${CMAKE_CURRENT_LIST_DIR}/kava.cmake)
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-fcx-limited-range KL_PLAIN_COMPLEX)   # complex products and quotients without the special handling of infinities: no library call for each
foreach(e kaalm kaalhf narrow kasa)
  file(GLOB src CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../core/src/${e}/*.cpp)
  add_library(${e} STATIC ${src})
  target_include_directories(${e} PUBLIC ${CMAKE_CURRENT_LIST_DIR}/../core/include)
  if(NOT MSVC)
    target_compile_options(${e} PRIVATE -ffp-contract=off)   # deterministic float
  endif()
  if(KL_PLAIN_COMPLEX)
    target_compile_options(${e} PRIVATE -fcx-limited-range)
  endif()
endforeach()
target_link_libraries(kaalm PUBLIC kava)
if(MINGW)   # the GCC runtime inside each program, as the app has it: test machines have no MSYS2, and a missing DLL stops a test at an error box until its timeout
  target_link_options(kaalm PUBLIC -static-libgcc -static-libstdc++)
endif()
target_link_libraries(kaalhf PUBLIC kaalm)
target_link_libraries(narrow PUBLIC kaalm)
target_link_libraries(kasa PUBLIC narrow)
