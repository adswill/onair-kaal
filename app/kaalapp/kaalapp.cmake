# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis

# onair-kaal: the lean build. Only the KAAL core, the audio input and output, the network sink to SimTX, ImGui and the platform layer: not the whole
# OnAir app and none of the 400 modes. Included by the main CMakeLists.txt (option ONAIR_KAAL_APP) and by app/kaalapp/CMakeLists.txt (a build of just this program:
#   cmake -S app/kaalapp -B build-kaal -G Ninja && cmake --build build-kaal -j3 ).
# Expects ONAIR_ROOT; defines the targets kaal_lean (library), onair-kaal (program) and the kaalapp tests.

set(KL ${ONAIR_ROOT})
file(GLOB KL_KAAL_SRC CONFIGURE_DEPENDS ${KL}/core/src/kaal/*.cpp)
include(${KL}/cmake/engines.cmake)   # kaalm, kaalhf (and kava)
include(${KL}/cmake/kaan.cmake)
include(${KL}/cmake/kavl.cmake)   # KAVL narrow-band video (kavl/)
set(KL_CORE_SRC
  ${KL}/core/src/common/diag.cpp ${KL}/core/src/common/inflate.cpp ${KL}/core/src/dsp/resampler.cpp ${KL}/core/src/dsp/dsp_compat.cpp
  ${KL}/core/src/tx/tx_netsink.cpp ${KL}/core/src/tx/tx_iqstream.cpp
  ${KL}/core/src/net/netgate.cpp
  ${KL}/core/src/audio/audioout.cpp ${KL}/core/src/audio/audioin.cpp ${KL}/core/src/audio/clip_ring.cpp ${KL}/core/src/audio/audio_mirror.cpp
  ${KL}/core/src/audio/audio_rec.cpp ${KL}/core/src/audio/bitstream_out.cpp ${KL}/core/src/audio/audio_cleanup.cpp ${KL}/core/src/audio/audio_control.cpp
  ${KL}/core/src/audio/voice_inversion.cpp ${KL}/core/src/codec/codec_paths.cpp ${KL}/core/src/transcribe/audio_tap.cpp ${KL}/core/src/tones/tones_proto.cpp ${KL}/core/src/audio/neural_nr.cpp
  ${KL}/app/kaalapp/lean_stubs.cpp ${KL}/app/kaalapp/lean_source.cpp ${KL}/core/src/source/source_rtltcp.cpp)
if(APPLE)
  list(APPEND KL_CORE_SRC ${KL}/core/src/tx/tx_activity_apple.mm)
  set_source_files_properties(${KL}/core/src/tx/tx_activity_apple.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  list(APPEND KL_CORE_SRC ${KL}/core/src/audio/audioout_coreaudio.mm ${KL}/core/src/audio/audioin_coreaudio.mm ${KL}/core/src/audio/bitstream_out_coreaudio.mm)
else()
  list(APPEND KL_CORE_SRC ${KL}/core/src/tx/tx_activity_other.cpp ${KL}/core/src/audio/audioout_native.cpp ${KL}/core/src/audio/audioout_miniaudio.cpp ${KL}/core/src/audio/audioin_miniaudio.cpp)
endif()
add_library(kaal_lean STATIC ${KL_KAAL_SRC} ${KL}/app/kaalapp/hf_lane.cpp ${KL}/app/kaalapp/kams_lane.cpp ${KL}/app/kaalapp/kaps_lane.cpp ${KL}/app/kaalapp/kasi_lane.cpp ${KL}/app/kaalapp/kvoice_lane.cpp ${KL}/app/kaalapp/kaanam_lane.cpp ${KL}/app/kaalapp/kavl_lane.cpp ${KL}/app/kaalapp/kasa_lane.cpp ${KL}/app/kaalapp/kacw_lane.cpp ${KL}/app/kaalapp/lite_lane.cpp ${KL}/app/kaalapp/lite_tx.cpp ${KL}/app/kaalapp/lite_hf_lane.cpp ${KL}/app/kaalapp/lite_hf_tx.cpp ${KL}/app/kaalapp/kaalm_rx.cpp ${KL}/app/kaalapp/auto_rx.cpp ${KL}/app/kaalapp/kaalm_tx.cpp ${KL}/app/kaalapp/kaalm_tx_settings.cpp ${KL}/app/kaalapp/station_info.cpp ${KL}/app/kaalapp/cover_art.cpp ${KL_CORE_SRC} ${KL}/app/kaalapp/settings.cpp ${KL}/app/kaalapp/stations_logic.cpp ${KL}/app/kaalapp/playlist.cpp ${KL}/app/kaalapp/playlist_source.cpp ${KL}/app/kaalapp/aac_linux.cpp ${KL}/app/kaalapp/live_audio_source.cpp ${KL}/app/kaalapp/rig_control.cpp ${KL}/app/kaalapp/rig_tx.cpp ${KL}/app/kaalapp/rig_settings.cpp ${KL}/app/kaalapp/rig_rx.cpp)
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-fcx-limited-range KL_PLAIN_COMPLEX)   # complex products and quotients without the special handling of infinities: no library call for each
if(KL_PLAIN_COMPLEX)
  target_compile_options(kaal_lean PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fcx-limited-range>)
endif()
target_sources(kaal_lean PRIVATE ${KL}/app/kaalapp/width_detect.cpp ${KL}/app/kaalapp/overview.cpp ${KL}/app/kaalapp/picture_prep.cpp ${KL}/app/kaalapp/picture_settings.cpp ${KL}/app/kaalapp/update_check.cpp ${KL}/app/kaalapp/updater.cpp ${KL}/app/kaalapp/aac_mf.cpp ${KL}/app/kaalapp/now_playing.cpp ${KL}/app/kaalapp/remote.cpp ${KL}/app/kaalapp/api_settings.cpp ${KL}/app/kaalapp/app_log.cpp ${KL}/app/kaalapp/data_link.cpp ${KL}/app/kaalapp/web_source.cpp ${KL}/app/kaalapp/kaal_am.cpp ${KL}/app/kaalapp/kaal_fm.cpp ${KL}/app/kaalapp/kaan_wide.cpp ${KL}/app/kaalapp/kaan_data.cpp ${KL}/app/kaalapp/tv_link.cpp ${KL}/app/kaalapp/video_file.cpp ${KL}/app/kaalapp/kaal_link.cpp
  ${KL}/third_party/kalink/src/platform.cpp ${KL}/third_party/kalink/src/json.cpp ${KL}/third_party/kalink/src/conn.cpp ${KL}/third_party/kalink/src/iq.cpp ${KL}/third_party/kalink/src/server.cpp ${KL}/third_party/kalink/src/client.cpp)
if(APPLE)   # KAAN-TV videos through the system's decoders
  target_sources(kaal_lean PRIVATE ${KL}/app/kaalapp/video_file_mac.mm)
  set_source_files_properties(${KL}/app/kaalapp/video_file_mac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_link_libraries(kaal_lean PUBLIC "-framework CoreMedia" "-framework CoreVideo")
elseif(WIN32)
  target_sources(kaal_lean PRIVATE ${KL}/app/kaalapp/video_file_win.cpp)
endif()
target_sources(kaal_lean PRIVATE ${KL}/app/kaalapp/kavl_tx.cpp ${KL}/app/kaalapp/kavl_rx.cpp)
# KAHY-TV (kaan/kahy.h, libkahy.a): where the prebuilt library exists (macOS arm64, Windows UCRT64, Linux x86_64). dav1d comes through kavlengine (pkg-config).
set(KAHY_LIB "")
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
  set(KAHY_LIB ${KL}/kaan/lib/macos-arm64/libkahy.a)
elseif(WIN32)
  set(KAHY_LIB ${KL}/kaan/lib/windows-ucrt64/libkahy.a)
elseif(UNIX AND NOT APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  set(KAHY_LIB ${KL}/kaan/lib/linux-x86_64/libkahy.a)
endif()
if(KAHY_LIB AND EXISTS ${KAHY_LIB})
  target_sources(kaal_lean PRIVATE ${KL}/app/kaalapp/kahy_tx.cpp ${KL}/app/kaalapp/kahy_lane.cpp)
  target_link_libraries(kaal_lean PUBLIC ${KAHY_LIB})
  target_compile_definitions(kaal_lean PUBLIC KAAL_HAVE_KAHY=1)
  target_include_directories(kaal_lean PRIVATE ${KL}/kavl/engine)
  # The tests need ffmpeg and SvtAv1EncApp: without them they exit 77 with a loud SKIP line (ctest shows "Skipped", never "Passed").
  add_executable(test_kaalapp_kahy_tv ${KL}/tests/kaalapp/test_kaalapp_kahy_tv.cpp)
  target_link_libraries(test_kaalapp_kahy_tv PRIVATE kaal_lean)
  target_include_directories(test_kaalapp_kahy_tv PRIVATE ${KL}/tests/kaalapp)
  add_test(NAME kaalapp_kahy_tv COMMAND test_kaalapp_kahy_tv)
  set_tests_properties(kaalapp_kahy_tv PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
  add_executable(test_kaalapp_kahy_rx ${KL}/tests/kaalapp/test_kaalapp_kahy_rx.cpp)
  target_link_libraries(test_kaalapp_kahy_rx PRIVATE kaal_lean)
  target_include_directories(test_kaalapp_kahy_rx PRIVATE ${KL}/tests/kaalapp)
  add_test(NAME kaalapp_kahy_rx COMMAND test_kaalapp_kahy_rx)
  set_tests_properties(kaalapp_kahy_rx PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()   # KAVL video over IQ (kavl/engine)
target_include_directories(kaal_lean PUBLIC ${KL}/core/include ${KL}/core/src ${KL}/app/kaalapp ${KL}/third_party/kalink/include)
target_include_directories(kaal_lean PRIVATE ${KL}/third_party/kalink/src)
target_include_directories(kaal_lean PRIVATE ${KL}/third_party/miniaudio ${KL}/third_party/stb)
if(APPLE)
  target_link_libraries(kaal_lean PUBLIC "-framework AudioToolbox" "-framework CoreAudio" "-framework AVFoundation" "-framework Foundation")
endif()
if(WIN32)
  target_link_libraries(kaal_lean PUBLIC shell32)
endif()
if(APPLE)
  target_link_libraries(kaal_lean PUBLIC "-framework Accelerate" "-framework CoreFoundation")
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(KL_FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswresample)   # AudioIn decodes WAV / MP3 files with it, as in the main app
target_link_libraries(kaal_lean PUBLIC PkgConfig::KL_FFMPEG)
find_package(Threads REQUIRED)
target_link_libraries(kaal_lean PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_link_libraries(kaal_lean PUBLIC kaalhf kaalm kava kaan narrow kasa kacw kavlcore kavlengine)
if(WIN32)   # sockets (SimTX link, rtl_tcp), the sound back end, the settings folder; as in the main app
  target_link_libraries(kaal_lean PUBLIC ws2_32 iphlpapi shell32 crypt32 winhttp advapi32 winmm ole32 oleaut32 bcrypt wtsapi32 mfplat mfuuid mfreadwrite)   # mfplat: AAC through Media Foundation (aac_mf.cpp); mfreadwrite: KAAN-TV videos (video_file_win.cpp)
  target_compile_definitions(kaal_lean PUBLIC _USE_MATH_DEFINES NOMINMAX)
  if(MINGW)
    target_link_options(kaal_lean PUBLIC -static-libgcc -static-libstdc++)   # fewer DLLs to ship
  endif()
endif()

# the KAVL receive benchmark (a tool, not a test: not in ctest, not in all): cmake --build <dir> --target kavl_bench
add_executable(kavl_bench EXCLUDE_FROM_ALL ${KL}/tools/kavl_bench.cpp)
target_link_libraries(kavl_bench PRIVATE kaal_lean)

# the pure-logic tests: no GUI, no sound, no network
foreach(t autorx_lazy updater reserve aac webopen fadingwidth sweepid cleanup settings link rtl view playlist skip picture kaalm_tx m2 m2_auto newsound samesound highrate stations_ui kaalm_rx live locktime rxchannel autorx_wide async snapshot overview rowsweep rxchain txstall slowlink rxfreeze widthswitch neighbour levels newer offsets livetx webtx update remote info sound cover art lyrics qr links sendfile log datalink web kaalam kaalam_block kaalam_tx kaan_tx kaan_stereo_tx kaan_tv kaan_tv_mask pool slides kaan_rx kaan_wide kaan_data alert kaalhf kamslane kaps kapslane kamstx kasa_lane kasa_tx lite lite_tx lite_rx lite_hf lite_delay gapfree kacw kasi_lane kavl_core kavl_loop kavl_sound kavl_tx kavl_rx kavl_live kaalam_rx kaalfm kaalfmauto nowplaying version kalink kalinkrules kalinkframes rig rigrx kvoice kaanam)
  add_executable(test_kaalapp_${t} ${KL}/tests/kaalapp/test_kaalapp_${t}.cpp)
  if(t STREQUAL "view")
    target_sources(test_kaalapp_view PRIVATE ${KL}/app/kaalapp/rx_view_logic.cpp)
  endif()
  target_link_libraries(test_kaalapp_${t} PRIVATE kaal_lean)
  if(t STREQUAL "aac" OR t STREQUAL "webopen")
    target_compile_definitions(test_kaalapp_${t} PRIVATE KAAL_AAC_DATA="${KL}/tests/kaalapp/data/aac")
  endif()
  if(t STREQUAL "kaalm_tx")   # the slowest test: its parts run side by side
    foreach(part wav clicks net variants link rows rx levels lag)
      add_test(NAME kaalapp_kaalm_tx_${part} COMMAND test_kaalapp_kaalm_tx ${part})
    endforeach()
    set_tests_properties(kaalapp_kaalm_tx_lag PROPERTIES RUN_SERIAL TRUE)
  elseif(t STREQUAL "newsound")
    foreach(part file slow live)
      add_test(NAME kaalapp_newsound_${part} COMMAND test_kaalapp_newsound ${part})
    endforeach()
  elseif(t STREQUAL "highrate")
    foreach(part one several lost)
      add_test(NAME kaalapp_highrate_${part} COMMAND test_kaalapp_highrate ${part})
    endforeach()
    foreach(i RANGE 3)
      add_test(NAME kaalapp_highrate_pace${i} COMMAND test_kaalapp_highrate pace${i})
      set_tests_properties(kaalapp_highrate_pace${i} PROPERTIES RUN_SERIAL TRUE LABELS soak)   # it keeps to the clock
    endforeach()
  elseif(t MATCHES "^(widthswitch|neighbour|levels|offsets|rxchannel|autorx_wide|m2_auto)$")   # many independent scenarios: slices side by side (tests/kaalapp/shard.h)
    if(t STREQUAL "autorx_wide")
      set(slices 4)
    elseif(t STREQUAL "rxchannel")
      set(slices 5)
    else()
      set(slices 7)
    endif()
    math(EXPR last "${slices} - 1")
    foreach(i RANGE ${last})
      add_test(NAME kaalapp_${t}_${i} COMMAND test_kaalapp_${t} shard=${i}/${slices})
    endforeach()
    if(t STREQUAL "levels")   # the first scenario alone: a smoke test for the fast tier (the shards above still run them all)
      add_test(NAME kaalapp_levels_smoke COMMAND test_kaalapp_levels shard=0/999)
    endif()
  elseif(t STREQUAL "gapfree")   # a far end that runs by the wall clock: alone on the machine
    foreach(part kaalm lite kavl am fm hf kaan kaanst tv cw kams kaps kasa kasi)
      add_test(NAME kaalapp_gapfree_${part} COMMAND test_kaalapp_gapfree ${part})
      set_tests_properties(kaalapp_gapfree_${part} PROPERTIES RUN_SERIAL TRUE)
      if(WIN32)   # the far end's clock is one more sleeping thread of the cloud machine: a few ms late now and then, so CI gives it the soak tests' three tries
        set_tests_properties(kaalapp_gapfree_${part} PROPERTIES LABELS soak)
      endif()
    endforeach()
  elseif(t STREQUAL "txstall")
    foreach(part lead deep bare small smallstuck stuck)
      add_test(NAME kaalapp_txstall_${part} COMMAND test_kaalapp_txstall ${part})
      set_tests_properties(kaalapp_txstall_${part} PROPERTIES RUN_SERIAL TRUE LABELS soak)   # it times the transmitter to the millisecond: nothing else may run beside it
    endforeach()
  else()
    add_test(NAME kaalapp_${t} COMMAND test_kaalapp_${t})
  endif()
endforeach()
# OnAir's KA Link client (third_party/onair-kalink-client, GPL-3.0, test only) against this app's own server
set(OAK ${KL}/third_party/onair-kalink-client)
add_executable(test_kaalapp_kalink_interop ${OAK}/test_kalink_interop.cpp ${OAK}/src/kalink/discovery.cpp ${OAK}/src/kalink/frame.cpp ${OAK}/src/kalink/hub.cpp ${OAK}/src/kalink/link.cpp ${OAK}/src/mcp/mcp_json.cpp)
target_include_directories(test_kaalapp_kalink_interop PRIVATE ${OAK}/include)
target_link_libraries(test_kaalapp_kalink_interop PRIVATE kaal_lean)
add_test(NAME kaalapp_kalink_interop COMMAND test_kaalapp_kalink_interop)
# real-time pacing (the far end must not run dry for 50 ms): alone on the machine, not beside the other tests
set_tests_properties(kaalapp_slowlink PROPERTIES RUN_SERIAL TRUE)
set_tests_properties(kaalapp_kavl_live PROPERTIES RUN_SERIAL TRUE)   # it encodes video in real time and measures the delay
# The real-time soak tests: they wait on the clock (26 to 58 s each, three of them alone on the machine), so a local run leaves them out
# (tools/kaal_test.sh, ctest -LE soak) and CI runs them.
set_tests_properties(kaalapp_slowlink kaalapp_kaalm_tx_lag kaalapp_livetx kaalapp_webtx PROPERTIES LABELS soak)
# The fast lane (.github/workflows/quick.yml, every push): the logic tests that take a second or two, plus the ones that guard the
# window against waits (rxfreeze), the decode threads (async) and the snapshot the window reads. About 30 s on one machine with -j 4.
# Everything else (the radio simulations, 15 s to 2 min each) runs in the full run on all three systems (release.yml).
set(KAAL_QUICK_TESTS settings reserve webopen fadingwidth link rtl view playlist picture stations_ui live update remote info sound cover lyrics qr links sendfile log web kaalam kaalfm kaalfmauto nowplaying rig rigrx
    rxfreeze async snapshot)
set(KAAL_QUICK_TARGETS)
foreach(t ${KAAL_QUICK_TESTS})
  set_tests_properties(kaalapp_${t} PROPERTIES LABELS quick)
  list(APPEND KAAL_QUICK_TARGETS test_kaalapp_${t})
endforeach()
# The tiers are set in the top CMakeLists.txt (labels fast and slow).
# the noise reducer of the audio input chain (RNNoise, BSD-3, credited in THIRD_PARTY.md)
add_library(kaal_rnnoise STATIC ${KL}/third_party/rnnoise/src/denoise.c ${KL}/third_party/rnnoise/src/rnn.c ${KL}/third_party/rnnoise/src/rnn_data.c
  ${KL}/third_party/rnnoise/src/pitch.c ${KL}/third_party/rnnoise/src/kiss_fft.c ${KL}/third_party/rnnoise/src/celt_lpc.c)
target_include_directories(kaal_rnnoise PUBLIC ${KL}/third_party/rnnoise/include PRIVATE ${KL}/third_party/rnnoise/src)
set_target_properties(kaal_rnnoise PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
target_compile_options(kaal_rnnoise PRIVATE -w -fno-fast-math)
target_link_libraries(kaal_lean PUBLIC kaal_rnnoise)

# the program: ImGui + the main app's graphics back end (app/gfx) + GLFW
if(NOT ONAIR_KAAL_NO_GUI)
  pkg_check_modules(KL_GLFW REQUIRED IMPORTED_TARGET glfw3)
  set(KL_IMGUI_SRC ${KL}/third_party/imgui/imgui.cpp ${KL}/third_party/imgui/imgui_draw.cpp ${KL}/third_party/imgui/imgui_tables.cpp
    ${KL}/third_party/imgui/imgui_widgets.cpp ${KL}/third_party/imgui/backends/imgui_impl_glfw.cpp)
  set(KL_GFX_SRC ${KL}/app/gfx/gfx_png.cpp)
  if(APPLE)
    list(APPEND KL_IMGUI_SRC ${KL}/third_party/imgui/backends/imgui_impl_metal.mm)
    list(APPEND KL_GFX_SRC ${KL}/app/gfx/gfx_metal.mm)
  else()
    list(APPEND KL_IMGUI_SRC ${KL}/third_party/imgui/backends/imgui_impl_opengl3.cpp)
    list(APPEND KL_GFX_SRC ${KL}/app/gfx/gfx_gl.cpp ${KL}/app/platform/power.cpp ${KL}/app/release/lean_gl_stubs.cpp)   # the OpenGL back end's own helpers (battery, session, frame statistics)
  endif()
  add_library(kaal_imgui STATIC ${KL_IMGUI_SRC})
  target_include_directories(kaal_imgui PUBLIC ${KL}/third_party/imgui ${KL}/third_party/imgui/backends)
  target_link_libraries(kaal_imgui PUBLIC PkgConfig::KL_GLFW)
  if(APPLE)
    target_link_libraries(kaal_imgui PUBLIC "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework QuartzCore" "-framework Metal" "-framework MetalKit")
    target_compile_options(kaal_imgui PRIVATE -fobjc-arc)
  elseif(WIN32)
    target_link_libraries(kaal_imgui PUBLIC opengl32 gdi32 imm32)
    target_compile_definitions(kaal_imgui PUBLIC _USE_MATH_DEFINES NOMINMAX)
  else()
    target_link_libraries(kaal_imgui PUBLIC ${CMAKE_DL_LIBS})
  endif()
  # the window's code, compiled once for the program and the two tests that draw it
  add_library(kaal_ui OBJECT
    ${KL}/app/kaalapp/ui.cpp ${KL}/app/kaalapp/api_run.cpp ${KL}/app/kaalapp/rig_api.cpp ${KL}/app/kaalapp/rig_ui.cpp ${KL}/app/kaalapp/tx_runner.cpp ${KL}/app/kaalapp/slot_ui.cpp
    ${KL}/app/kaalapp/kaalm_tx_ui.cpp ${KL}/app/kaalapp/link_ui.cpp ${KL}/app/kaalapp/live_audio_ui.cpp ${KL}/app/kaalapp/rx_panel.cpp ${KL}/app/kaalapp/kams_ui.cpp ${KL}/app/kaalapp/kaps_ui.cpp ${KL}/app/kaalapp/kaalm_rx_ui.cpp
    ${KL}/app/kaalapp/christmas.cpp ${KL}/app/kaalapp/guide_ui.cpp ${KL}/app/kaalapp/overview_ui.cpp ${KL}/app/kaalapp/stations_ui.cpp
    ${KL}/app/kaalapp/rx_view.cpp ${KL}/app/kaalapp/rx_view_logic.cpp ${KL}/app/kaalapp/kaal_style.cpp ${KL}/app/kaalapp/picture_ui.cpp ${KL}/app/kaalapp/tv_screen.cpp
    ${KL_GFX_SRC})
  target_include_directories(kaal_ui PRIVATE ${KL}/app ${KL}/app/kaalapp ${KL}/third_party/stb)
  target_link_libraries(kaal_ui PRIVATE kaal_lean kaal_imgui)
  add_executable(onair-kaal ${KL}/app/kaalapp/main.cpp ${KL}/app/kaalapp/gl_fallback.cpp $<TARGET_OBJECTS:kaal_ui>)
  if(APPLE)
    target_sources(onair-kaal PRIVATE ${KL}/app/kaalapp/file_dialog_mac.mm ${KL}/app/kaalapp/file_dialog_images_mac.mm)
  elseif(WIN32)
    target_sources(onair-kaal PRIVATE ${KL}/app/kaalapp/file_dialog_win.cpp)
    target_link_libraries(onair-kaal PRIVATE ole32 uuid shell32)
  else()
    target_sources(onair-kaal PRIVATE ${KL}/app/kaalapp/file_dialog_linux.cpp)
  endif()
  target_include_directories(onair-kaal PRIVATE ${KL}/app ${KL}/app/kaalapp ${KL}/third_party/stb)
  target_link_libraries(onair-kaal PRIVATE kaal_lean kaal_imgui)
  if(APPLE)
    set_source_files_properties(${KL}/app/gfx/gfx_metal.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  endif()
  # draws every tab headless for a few frames and fails on a duplicate Dear ImGui ID (its own ImGui copy, built with the conflict tracking on)
  add_executable(test_kaalapp_ui_ids ${KL}/tests/kaalapp/test_kaalapp_ui_ids.cpp ${KL_IMGUI_SRC} $<TARGET_OBJECTS:kaal_ui>   # (no file of the window's code includes imgui_internal.h, the only header this definition changes)
    ${KL}/app/kaalapp/file_dialog_stub.cpp ${KL}/app/kaalapp/file_dialog_images_stub.cpp)
  target_compile_definitions(test_kaalapp_ui_ids PRIVATE IMGUI_DEBUG_HIGHLIGHT_ALL_ID_CONFLICTS)
  target_include_directories(test_kaalapp_ui_ids PRIVATE ${KL}/third_party/stb ${KL}/app ${KL}/app/kaalapp ${KL}/third_party/imgui ${KL}/third_party/imgui/backends)
  target_link_libraries(test_kaalapp_ui_ids PRIVATE kaal_lean PkgConfig::KL_GLFW)
  if(APPLE)
    target_link_libraries(test_kaalapp_ui_ids PRIVATE "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework QuartzCore" "-framework Metal" "-framework MetalKit")
    target_compile_options(test_kaalapp_ui_ids PRIVATE -fobjc-arc)
  elseif(WIN32)
    target_link_libraries(test_kaalapp_ui_ids PRIVATE opengl32 gdi32 imm32)
  else()
    target_link_libraries(test_kaalapp_ui_ids PRIVATE ${CMAKE_DL_LIBS})
  endif()
  add_test(NAME kaalapp_ui_ids COMMAND test_kaalapp_ui_ids)
  # the API against the window side of the program, over real connections (fails for a saved setting the API does not have)
  add_executable(test_kaalapp_api ${KL}/tests/kaalapp/test_kaalapp_api.cpp $<TARGET_OBJECTS:kaal_ui> ${KL}/app/kaalapp/file_dialog_stub.cpp ${KL}/app/kaalapp/file_dialog_images_stub.cpp)
  target_include_directories(test_kaalapp_api PRIVATE ${KL}/third_party/stb ${KL}/app ${KL}/app/kaalapp)
  target_link_libraries(test_kaalapp_api PRIVATE kaal_lean kaal_imgui)
  add_test(NAME kaalapp_api COMMAND test_kaalapp_api)
  # KA Link in the real program (hidden): the manifest is written and removed
  add_executable(test_kaalapp_linkapp ${KL}/tests/kaalapp/test_kaalapp_linkapp.cpp)
  target_compile_definitions(test_kaalapp_linkapp PRIVATE KAAL_APP_BIN="$<TARGET_FILE:onair-kaal>")
  target_link_libraries(test_kaalapp_linkapp PRIVATE kaal_lean)
  add_dependencies(test_kaalapp_linkapp onair-kaal)
  foreach(part on off tx)   # three apps side by side; each closes through its own API when its checks are done (not on a timer)
    add_test(NAME kaalapp_linkapp_${part} COMMAND test_kaalapp_linkapp ${part})
  endforeach()
endif()
# developer tool: a fake rtl_tcp server with several synthetic KAAL stations (tests/kaalapp/kaal_fake_rtl.cpp)
add_executable(kaal_fake_rtl ${KL}/tests/kaalapp/kaal_fake_rtl.cpp)
target_link_libraries(kaal_fake_rtl PRIVATE kaal_lean)

# developer tool: a fake rtl_tcp server that plays one KAAL-M rate-list row the way a tuner delivers it (tests/kaalapp/kaalm_fake_rtl.cpp)
add_executable(kaalm_fake_rtl ${KL}/tests/kaalapp/kaalm_fake_rtl.cpp)
target_link_libraries(kaalm_fake_rtl PRIVATE kaal_lean)

# developer tool: lock latency and real-time factor of the receive chain per rate-list row (tests/kaalapp/kaalm_rx_bench.cpp)
add_executable(kaalm_rx_bench ${KL}/tests/kaalapp/kaalm_rx_bench.cpp)
target_link_libraries(kaalm_rx_bench PRIVATE kaal_lean)
# developer tool: tune-in time (sync, first superframe, first audio, name, picture) per profile (tests/kaalapp/kaalm_tunein_bench.cpp)
add_executable(kaalm_tunein_bench ${KL}/tests/kaalapp/kaalm_tunein_bench.cpp)
target_link_libraries(kaalm_tunein_bench PRIVATE kaal_lean)

# developer tool: how heavy the receive path is while decoding (tests/kaalapp/kaal_perf_bench.cpp)
add_executable(kaal_perf_bench ${KL}/tests/kaalapp/kaal_perf_bench.cpp)
target_link_libraries(kaal_perf_bench PRIVATE kaal_lean)

# developer tool: CPU per Listen mode, idle and decoding (tests/kaalapp/kaal_mode_bench.cpp)
add_executable(kaal_mode_bench ${KL}/tests/kaalapp/kaal_mode_bench.cpp)
target_link_libraries(kaal_mode_bench PRIVATE kaal_lean)

# developer tool: KAAL-Lite CPU, tx and rx (tests/kaalapp/lite_bench.cpp)
add_executable(lite_bench ${KL}/tests/kaalapp/lite_bench.cpp)
target_link_libraries(lite_bench PRIVATE kaal_lean)

# developer tool: how fast the transmit side makes its signal (tests/kaalapp/kaal_tx_bench.cpp)
add_executable(kaal_tx_bench ${KL}/tests/kaalapp/kaal_tx_bench.cpp)
target_link_libraries(kaal_tx_bench PRIVATE kaal_lean)

# developer tool: the KAVL send path stage by stage (tests/kaalapp/kavl_tx_bench.cpp)
if(NOT WIN32)   # it reads the processor time with getrusage
  add_executable(kavl_tx_bench ${KL}/tests/kaalapp/kavl_tx_bench.cpp)
  target_link_libraries(kavl_tx_bench PRIVATE kaal_lean)
endif()

# developer tool: a KAVL transmission as an I/Q WAV, to play through kaalm_fake_rtl (tests/kaalapp/kavl_make_wav.cpp)
add_executable(kavl_make_wav ${KL}/tests/kaalapp/kavl_make_wav.cpp)
target_link_libraries(kavl_make_wav PRIVATE kaal_lean)

# developer tool: the KAAL-FM generator's cost stage by stage (tests/kaalapp/kaal_fm_bench.cpp)
add_executable(kaal_fm_bench ${KL}/tests/kaalapp/kaal_fm_bench.cpp)
target_link_libraries(kaal_fm_bench PRIVATE kaal_lean)

# developer tool: the transmit controller against a loopback stand-in for SimTX: starvation, arrival gaps, envelope dips (tests/kaalapp/kaal_tx_soak.cpp)
add_executable(kaal_tx_soak ${KL}/tests/kaalapp/kaal_tx_soak.cpp)
target_link_libraries(kaal_tx_soak PRIVATE kaal_lean)
