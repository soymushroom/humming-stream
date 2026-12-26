cmake_minimum_required(VERSION 3.24)
project(humming_stream_backend VERSION 0.1.0 LANGUAGES C CXX)

include(FetchContent)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(BUILD_TESTING ON)

set(JUCE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JUCE_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(JUCE_BUILD_NETWORKING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  juce
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 3af3ce009f6a02f6fa651008fffb5b41743a9fab
)
FetchContent_MakeAvailable(juce)

set(USE_TLS OFF CACHE BOOL "" FORCE)
set(USE_OPEN_SSL OFF CACHE BOOL "" FORCE)
set(USE_MBED_TLS OFF CACHE BOOL "" FORCE)
set(USE_ZLIB OFF CACHE BOOL "" FORCE)
set(IXWEBSOCKET_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(IXWEBSOCKET_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  ixwebsocket
  GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git
  GIT_TAG c5a02f1066fb0fde48f80f51178429a27f689a39
)
FetchContent_MakeAvailable(ixwebsocket)

set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(YAML_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  yaml_cpp
  GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
  GIT_TAG f7320141120f720aecc4c32be25586e7da9eb978
)
FetchContent_MakeAvailable(yaml_cpp)

FetchContent_Declare(
  sqlite
  URL https://www.sqlite.org/2024/sqlite-amalgamation-3460100.zip
  URL_HASH SHA256=77823CB110929C2BCB0F5D48E4833B5C59A8A6E40CDEA3936B99E199DBBE5784
)
FetchContent_GetProperties(sqlite)
if(NOT sqlite_POPULATED)
  FetchContent_Populate(sqlite)
endif()
add_library(sqlite3 STATIC "${sqlite_SOURCE_DIR}/sqlite3.c")
target_include_directories(sqlite3 PUBLIC "${sqlite_SOURCE_DIR}")
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1)

add_library(humming_score_types STATIC src/score_types.cpp)
target_include_directories(humming_score_types PUBLIC src)

add_library(humming_hummingbird_midi STATIC src/hummingbird_midi.cpp src/hummingbird_profile.cpp)
target_link_libraries(humming_hummingbird_midi PUBLIC humming_score_types PRIVATE yaml-cpp)

add_library(humming_midi_schedule STATIC src/midi_schedule.cpp)
target_link_libraries(humming_midi_schedule PUBLIC humming_hummingbird_midi)

add_library(humming_playback_state STATIC src/playback_state.cpp)
target_link_libraries(humming_playback_state PUBLIC humming_score_types)

add_library(humming_realtime_voices STATIC src/realtime_voices.cpp)
target_link_libraries(humming_realtime_voices PUBLIC humming_hummingbird_midi humming_playback_state)

add_library(humming_realtime_midi STATIC src/realtime_midi.cpp)
target_link_libraries(humming_realtime_midi PUBLIC humming_realtime_voices humming_midi_schedule)

add_library(humming_score_stream STATIC src/score_stream.cpp src/score_migration.cpp)
target_link_libraries(humming_score_stream PUBLIC humming_score_types sqlite3 PRIVATE bcrypt)

set(MCP_TOOLS_SCHEMA "${CMAKE_CURRENT_SOURCE_DIR}/schemas/mcp-tools.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MCP_TOOLS_SCHEMA}")
file(READ "${MCP_TOOLS_SCHEMA}" MCP_TOOLS_JSON)
string(LENGTH "${MCP_TOOLS_JSON}" MCP_TOOLS_JSON_LENGTH)
set(MCP_TOOLS_JSON_OFFSET 0)
set(MCP_TOOLS_JSON_LITERAL "")
while(MCP_TOOLS_JSON_OFFSET LESS MCP_TOOLS_JSON_LENGTH)
  math(EXPR MCP_TOOLS_JSON_REMAINING "${MCP_TOOLS_JSON_LENGTH} - ${MCP_TOOLS_JSON_OFFSET}")
  if(MCP_TOOLS_JSON_REMAINING GREATER 12000)
    set(MCP_TOOLS_JSON_CHUNK_LENGTH 12000)
  else()
    set(MCP_TOOLS_JSON_CHUNK_LENGTH ${MCP_TOOLS_JSON_REMAINING})
  endif()
  string(SUBSTRING "${MCP_TOOLS_JSON}" ${MCP_TOOLS_JSON_OFFSET} ${MCP_TOOLS_JSON_CHUNK_LENGTH} MCP_TOOLS_JSON_CHUNK)
  string(APPEND MCP_TOOLS_JSON_LITERAL "R\"mcpjson(${MCP_TOOLS_JSON_CHUNK})mcpjson\"\n")
  math(EXPR MCP_TOOLS_JSON_OFFSET "${MCP_TOOLS_JSON_OFFSET} + ${MCP_TOOLS_JSON_CHUNK_LENGTH}")
endwhile()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(
  src/mcp_tools_json.h.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/mcp_tools_json.h"
  @ONLY
)

add_library(humming_held_notes STATIC src/held_notes.cpp)
target_link_libraries(humming_held_notes PUBLIC humming_score_stream juce::juce_core)
target_compile_definitions(humming_held_notes PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)

add_library(humming_tempo_timeline STATIC src/tempo_timeline.cpp)
target_link_libraries(humming_tempo_timeline PUBLIC humming_score_stream juce::juce_core)
target_compile_definitions(humming_tempo_timeline PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)

add_library(humming_restoration_schedule STATIC src/restoration_schedule.cpp)
target_link_libraries(humming_restoration_schedule PUBLIC humming_midi_schedule humming_tempo_timeline)

add_library(humming_score_playback_control STATIC src/score_playback_control.cpp)
target_link_libraries(humming_score_playback_control PUBLIC humming_held_notes humming_playback_state)

add_library(humming_pcm STATIC src/pcm_stream.cpp)
target_include_directories(humming_pcm PUBLIC src)
target_link_libraries(humming_pcm PUBLIC juce::juce_audio_basics)
target_compile_definitions(humming_pcm PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)

add_library(humming_score_commands STATIC src/score_commands.cpp src/score_schedule_validation.cpp src/mcp_adapter.cpp src/local_api.cpp)
target_include_directories(humming_score_commands PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(humming_score_commands PUBLIC humming_score_stream humming_hummingbird_midi humming_held_notes juce::juce_core ixwebsocket)
target_compile_definitions(humming_score_commands PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)

add_library(humming_playback_boundary STATIC src/playback_boundary.cpp)
target_link_libraries(humming_playback_boundary PUBLIC humming_score_commands humming_score_playback_control humming_tempo_timeline)

add_library(humming_playback_install STATIC src/score_playback_install.cpp)
target_link_libraries(humming_playback_install PUBLIC humming_realtime_midi)

add_library(humming_score_playback_plan STATIC src/score_playback_plan.cpp)
target_link_libraries(humming_score_playback_plan PUBLIC humming_held_notes humming_tempo_timeline humming_realtime_midi)

add_library(humming_playback_runtime STATIC src/playback_runtime.cpp)
target_link_libraries(humming_playback_runtime PUBLIC humming_playback_boundary humming_score_playback_plan humming_playback_install)
target_link_libraries(humming_score_commands PUBLIC humming_pcm)

add_library(humming_server_composition STATIC src/server_composition.cpp)
target_link_libraries(humming_server_composition PUBLIC humming_playback_runtime)

add_executable(humming_stream_server src/main.cpp)
target_link_libraries(humming_stream_server PRIVATE humming_server_composition)

add_executable(humming_score_tempo_migration src/score_tempo_migration_main.cpp)
target_link_libraries(humming_score_tempo_migration PRIVATE humming_score_stream)

add_library(humming_plugin_render STATIC src/plugin_render.cpp src/plugin_state.cpp src/plugin_state_coordinator.cpp src/plugin_state_lock.cpp)
target_include_directories(humming_plugin_render PUBLIC src)
target_link_libraries(humming_plugin_render PUBLIC juce::juce_audio_processors humming_playback_runtime)
target_compile_definitions(humming_plugin_render PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_VST3=1)

add_executable(humming_vst_host WIN32 src/vst_host_main.cpp)
target_link_libraries(humming_vst_host PRIVATE humming_plugin_render humming_server_composition juce::juce_gui_extra)

add_library(humming_recovery_intent STATIC src/recovery_intent.cpp)
target_include_directories(humming_recovery_intent PUBLIC src)
target_link_libraries(humming_recovery_intent PRIVATE bcrypt)
target_link_libraries(humming_plugin_render PRIVATE humming_recovery_intent)

include(CTest)
if(BUILD_TESTING)
  add_executable(humming_transport_session_test tests/transport_session.cpp)
  target_include_directories(humming_transport_session_test PRIVATE src)
  add_test(NAME humming_transport_session COMMAND humming_transport_session_test)
  add_executable(humming_capture_gate_test tests/capture_gate.cpp)
  target_include_directories(humming_capture_gate_test PRIVATE src)
  add_test(NAME humming_capture_gate COMMAND humming_capture_gate_test)
  add_executable(humming_vst_test_host WIN32 src/vst_host_main.cpp src/plugin_state_coordinator.cpp)
  target_link_libraries(humming_vst_test_host PRIVATE humming_plugin_render humming_server_composition juce::juce_gui_extra)
  target_compile_definitions(humming_vst_test_host PRIVATE HUMMING_HOST_TESTING=1 HUMMING_STATE_TESTING=1)
  target_compile_definitions(humming_vst_test_host PRIVATE
    HUMMING_TEST_DEFAULT_PLUGIN="${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3")
  add_executable(humming_recovery_intent_test tests/recovery_intent.cpp src/recovery_intent.cpp)
  target_include_directories(humming_recovery_intent_test PRIVATE src)
  target_compile_definitions(humming_recovery_intent_test PRIVATE HUMMING_RECOVERY_TESTING=1)
  target_link_libraries(humming_recovery_intent_test PRIVATE bcrypt)
  add_test(NAME humming_recovery_intent COMMAND humming_recovery_intent_test)
  add_executable(humming_pcm_stream_test tests/pcm_stream.cpp)
  target_link_libraries(humming_pcm_stream_test PRIVATE humming_pcm)
  add_test(NAME humming_pcm_stream COMMAND humming_pcm_stream_test)
  set_tests_properties(humming_pcm_stream PROPERTIES TIMEOUT 60)
  add_executable(humming_pcm_websocket_test tests/pcm_websocket.cpp)
  target_link_libraries(humming_pcm_websocket_test PRIVATE humming_score_commands)
  add_test(NAME humming_pcm_websocket COMMAND humming_pcm_websocket_test)
  set_tests_properties(humming_pcm_websocket PROPERTIES TIMEOUT 60)
  add_executable(humming_pcm_backpressure_test tests/pcm_backpressure.cpp)
  target_link_libraries(humming_pcm_backpressure_test PRIVATE humming_score_commands ws2_32)
  add_test(NAME humming_pcm_backpressure COMMAND humming_pcm_backpressure_test)
  set_tests_properties(humming_pcm_backpressure PROPERTIES TIMEOUT 90)
  juce_add_plugin(humming_synthetic_vst
    COMPANY_NAME HummingSynthetic
    PLUGIN_MANUFACTURER_CODE Hsyn
    PLUGIN_CODE Hst1
    FORMATS VST3
    PRODUCT_NAME "Humming Synthetic"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE)
  target_sources(humming_synthetic_vst PRIVATE tests/synthetic_vst.cpp)
  target_link_libraries(humming_synthetic_vst PRIVATE juce::juce_audio_processors juce::juce_audio_utils)
  target_compile_definitions(humming_synthetic_vst PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
  add_executable(humming_vst_process_test tests/vst_process.cpp)
  target_link_libraries(humming_vst_process_test PRIVATE ws2_32)
  target_compile_definitions(humming_vst_process_test PRIVATE
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml")
  add_dependencies(humming_vst_process_test humming_vst_host humming_vst_test_host humming_synthetic_vst_VST3)
  add_executable(humming_vst_profile_process_test tests/vst_profile_process.cpp)
  target_compile_definitions(humming_vst_profile_process_test PRIVATE
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml")
  add_dependencies(humming_vst_profile_process_test humming_vst_host humming_vst_test_host humming_synthetic_vst_VST3)
  add_test(NAME humming_vst_profile_process COMMAND humming_vst_profile_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>")
  set_tests_properties(humming_vst_profile_process PROPERTIES TIMEOUT 150)
  add_executable(humming_vst_default_startup_test tests/vst_default_startup.cpp)
  target_link_libraries(humming_vst_default_startup_test PRIVATE juce::juce_audio_processors ws2_32)
  target_compile_definitions(humming_vst_default_startup_test PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_VST3=1 JUCE_MODAL_LOOPS_PERMITTED=1)
  add_dependencies(humming_vst_default_startup_test humming_vst_test_host humming_synthetic_vst_VST3)
  add_test(NAME humming_vst_default_startup COMMAND humming_vst_default_startup_test
    "$<TARGET_FILE:humming_vst_test_host>" "${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3")
  add_executable(humming_vst_state_validation_test tests/vst_state_validation.cpp)
  target_link_libraries(humming_vst_state_validation_test PRIVATE humming_plugin_render)
  add_test(NAME humming_vst_state_validation COMMAND humming_vst_state_validation_test)
  add_executable(humming_vst_safe_transport_test tests/vst_safe_transport.cpp)
  target_link_libraries(humming_vst_safe_transport_test PRIVATE humming_score_commands)
  target_compile_definitions(humming_vst_safe_transport_test PRIVATE
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml")
  add_dependencies(humming_vst_safe_transport_test humming_vst_test_host humming_synthetic_vst_VST3)
  add_test(NAME humming_vst_safe_transport COMMAND humming_vst_safe_transport_test
    "$<TARGET_FILE:humming_vst_test_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3")
  add_executable(humming_vst_pcm_save_test tests/vst_pcm_save.cpp)
  target_link_libraries(humming_vst_pcm_save_test PRIVATE humming_score_commands humming_plugin_render)
  target_compile_definitions(humming_vst_pcm_save_test PRIVATE
    JUCE_MODAL_LOOPS_PERMITTED=1
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml")
  add_dependencies(humming_vst_pcm_save_test humming_vst_test_host humming_synthetic_vst_VST3)
  add_test(NAME humming_vst_pcm_save COMMAND humming_vst_pcm_save_test
    "$<TARGET_FILE:humming_vst_test_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3")
  set_tests_properties(humming_vst_pcm_save PROPERTIES TIMEOUT 90)
  add_test(NAME humming_vst_process COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>")
  add_test(NAME humming_vst_mcp_output COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --mcp-output)
  add_test(NAME humming_vst_safe_process COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --safe-host)
  add_test(NAME humming_vst_chord_preroll COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --chord-preroll)
  add_test(NAME humming_vst_safe_gui COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --safe-gui)
  add_test(NAME humming_vst_editor_resize COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --editor-resize)
  add_test(NAME humming_vst_reentrant_close COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --reentrant-close)
  add_test(NAME humming_vst_safe_gui_recovery COMMAND humming_vst_process_test
    "$<TARGET_FILE:humming_vst_host>"
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    "$<TARGET_FILE:humming_vst_test_host>" --safe-gui-recovery)
  add_executable(humming_vst_playback_integration_test tests/vst_playback_integration.cpp)
  target_link_libraries(humming_vst_playback_integration_test PRIVATE humming_plugin_render humming_server_composition)
  target_compile_definitions(humming_vst_playback_integration_test PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
  add_dependencies(humming_vst_playback_integration_test humming_synthetic_vst_VST3)
  add_test(NAME humming_vst_playback_integration COMMAND humming_vst_playback_integration_test
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3")
  add_test(NAME humming_vst_following_piece_tempo COMMAND humming_vst_playback_integration_test
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3"
    --following-piece-tempo)
  add_executable(humming_vst_concurrent_capture_test tests/vst_concurrent_capture.cpp)
  target_link_libraries(humming_vst_concurrent_capture_test PRIVATE humming_plugin_render)
  target_compile_definitions(humming_vst_concurrent_capture_test PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
  add_dependencies(humming_vst_concurrent_capture_test humming_synthetic_vst_VST3)
  add_test(NAME humming_vst_concurrent_capture COMMAND humming_vst_concurrent_capture_test
    "${CMAKE_CURRENT_BINARY_DIR}/humming_synthetic_vst_artefacts/$<CONFIG>/VST3/Humming Synthetic.vst3")
  add_executable(humming_plugin_host_test tests/plugin_host.cpp src/plugin_state_coordinator.cpp)
  target_link_libraries(humming_plugin_host_test PRIVATE humming_plugin_render)
  target_compile_definitions(humming_plugin_host_test PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1 HUMMING_STATE_TESTING=1)
  add_test(NAME humming_plugin_host COMMAND humming_plugin_host_test)
  add_test(NAME humming_plugin_waiting_delete_audio COMMAND humming_plugin_host_test --waiting-delete-audio)
  add_test(NAME humming_plugin_receipt COMMAND humming_plugin_host_test --receipt)
  add_test(NAME humming_plugin_tail_partial COMMAND humming_plugin_host_test --tail-partial)
  add_test(NAME humming_plugin_continuous_partial COMMAND humming_plugin_host_test --partial-continuous)
  add_test(NAME humming_plugin_status_partial COMMAND humming_plugin_host_test --partial-status)
  add_test(NAME humming_plugin_worker_ownership COMMAND humming_plugin_host_test --continuous-worker-ownership)
  add_test(NAME humming_plugin_fractional_continuous COMMAND humming_plugin_host_test --fractional-continuous)
  add_test(NAME humming_plugin_stop_receipt COMMAND humming_plugin_host_test --stop-receipt)
  add_test(NAME humming_plugin_non_silent_save COMMAND humming_plugin_host_test --non-silent-save)
  add_test(NAME humming_plugin_safe_capture COMMAND humming_plugin_host_test --safe-capture)
  add_test(NAME humming_plugin_pcm_save COMMAND humming_plugin_host_test --pcm-save)
  set_tests_properties(humming_plugin_pcm_save PROPERTIES TIMEOUT 90)
  add_test(NAME humming_plugin_close_receipt COMMAND humming_plugin_host_test --close-receipt)
  add_test(NAME humming_plugin_state_lock COMMAND humming_plugin_host_test --state-lock)
  add_test(NAME humming_plugin_capture_silent_pcm COMMAND humming_plugin_host_test --require-continuous)
  add_test(NAME humming_plugin_async_write COMMAND humming_plugin_host_test --async-write)
  add_test(NAME humming_plugin_failure_during_write COMMAND humming_plugin_host_test --failure-during-write)
  add_test(NAME humming_plugin_failure_quit_gate COMMAND humming_plugin_host_test --failure-quit-gate)
  add_test(NAME humming_plugin_close_warning COMMAND humming_plugin_host_test --close-warning)
  add_executable(humming_failure_close_test tests/failure_close.cpp)
  target_include_directories(humming_failure_close_test PRIVATE src)
  add_test(NAME humming_failure_close COMMAND humming_failure_close_test)
  add_executable(humming_playback_runtime_test tests/playback_runtime.cpp)
  target_link_libraries(humming_playback_runtime_test PRIVATE humming_server_composition)
  target_compile_definitions(humming_playback_runtime_test PRIVATE
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml"
    VERIFICATION_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../diagnostics/issue-110/verification.yaml")
  add_test(NAME humming_playback_runtime COMMAND humming_playback_runtime_test)
  add_test(NAME humming_playback_multi_measure_repair COMMAND humming_playback_runtime_test --multi-measure-repair)
  add_test(NAME humming_playback_current_tempo COMMAND humming_playback_runtime_test --current-tempo)
  add_test(NAME humming_playback_waiting_append_tempo_event COMMAND humming_playback_runtime_test --waiting-append-tempo-event)
  add_test(NAME humming_playback_dense_tempo COMMAND humming_playback_runtime_test --dense-tempo)
  add_test(NAME humming_playback_cross_measure_connections COMMAND humming_playback_runtime_test --cross-measure-connections)
  add_test(NAME humming_playback_skip_past_tail COMMAND humming_playback_runtime_test --skip-past-tail)
  add_test(NAME humming_playback_waiting_rewind COMMAND humming_playback_runtime_test --waiting-rewind)
  add_test(NAME humming_playback_delete_played COMMAND humming_playback_runtime_test --delete-played)
  add_test(NAME humming_playback_delete_future COMMAND humming_playback_runtime_test --delete-future)
  add_test(NAME humming_playback_delete_boundary COMMAND humming_playback_runtime_test --delete-boundary)
  add_test(NAME humming_playback_delete_waiting COMMAND humming_playback_runtime_test --delete-waiting)
  add_test(NAME humming_playback_paused_empty_waiting_conflict COMMAND humming_playback_runtime_test --paused-empty-waiting-conflict)
  add_test(NAME humming_playback_paused_waiting_current COMMAND humming_playback_runtime_test --paused-waiting-current)
  add_test(NAME humming_playback_private_play_key COMMAND humming_playback_runtime_test --private-play-key)
  add_test(NAME humming_playback_private_candidates COMMAND humming_playback_runtime_test --private-candidates)
  add_test(NAME humming_playback_released_chord COMMAND humming_playback_runtime_test --released-chord)
  add_test(NAME humming_playback_released_chord_minimal COMMAND humming_playback_runtime_test --released-chord-minimal)
  add_test(NAME humming_playback_skip_confirmation COMMAND humming_playback_runtime_test --skip-confirmation)
  add_test(NAME humming_playback_continuation_failure_confirmation COMMAND humming_playback_runtime_test --continuation-failure-confirmation)
  add_test(NAME humming_playback_failure_confirmation_exception COMMAND humming_playback_runtime_test --failure-confirmation-exception)
  add_test(NAME humming_playback_read_ahead_boundary COMMAND humming_playback_runtime_test --read-ahead-boundary)
  add_test(NAME humming_playback_short_window_lead COMMAND humming_playback_runtime_test --short-window-lead)
  add_test(NAME humming_playback_pause_selection COMMAND humming_playback_runtime_test --pause-selection)
  add_test(NAME humming_playback_seek_contract COMMAND humming_playback_runtime_test --seek-playback)
  add_test(NAME humming_playback_mixed_boundary COMMAND humming_playback_runtime_test --mixed-boundary)
  add_test(NAME humming_playback_fractional_continuous COMMAND humming_playback_runtime_test --fractional-continuous)
  add_test(NAME humming_playback_tail_receipt_pause_tempo COMMAND humming_playback_runtime_test --tail-receipt-pause-tempo)
  add_test(NAME humming_playback_tail_fractional_receipt_tempo COMMAND humming_playback_runtime_test --tail-fractional-receipt-tempo)
  add_test(NAME humming_playback_tail_rounded_worker_delay COMMAND humming_playback_runtime_test --tail-rounded-worker-delay)
  add_test(NAME humming_playback_tail_rounded_inflight_tempo COMMAND humming_playback_runtime_test --tail-rounded-inflight-tempo)
  add_test(NAME humming_playback_tail_rounded_boundary_tempo COMMAND humming_playback_runtime_test --tail-rounded-boundary-tempo)
  add_test(NAME humming_playback_delayed_storage COMMAND humming_playback_runtime_test --delayed-storage)
  add_test(NAME humming_playback_status_storage_delay COMMAND humming_playback_runtime_test --status-storage-delay)
  add_test(NAME humming_playback_progress_storage_delay COMMAND humming_playback_runtime_test --progress-storage-delay)
  add_test(NAME humming_playback_handoff_storage_delay COMMAND humming_playback_runtime_test --handoff-storage-delay)
  add_test(NAME humming_playback_tail_storage_delay COMMAND humming_playback_runtime_test --tail-storage-delay)
  add_test(NAME humming_playback_handoff_backward_seek COMMAND humming_playback_runtime_test --handoff-backward-seek)
  add_test(NAME humming_playback_handoff_edit_guard COMMAND humming_playback_runtime_test --handoff-edit-guard)
  add_test(NAME humming_playback_handoff_extra_preroll COMMAND humming_playback_runtime_test --handoff-extra-preroll)
  add_test(NAME humming_playback_delayed_boundary_tempo COMMAND humming_playback_runtime_test --delayed-boundary-tempo)
  add_test(NAME humming_playback_rounded_tail COMMAND humming_playback_runtime_test --rounded-tail)
  add_test(NAME humming_playback_rounded_tail_append COMMAND humming_playback_runtime_test --rounded-tail-append)
  add_test(NAME humming_playback_rounded_tail_pause COMMAND humming_playback_runtime_test --rounded-tail-pause)
  add_test(NAME humming_playback_rounded_tail_tempo COMMAND humming_playback_runtime_test --rounded-tail-tempo)
  add_test(NAME humming_playback_rounded_tail_appended_tempo COMMAND humming_playback_runtime_test --rounded-tail-appended-tempo)
  add_test(NAME humming_playback_rounded_tail_fractional_tempo COMMAND humming_playback_runtime_test --rounded-tail-fractional-tempo)
  add_test(NAME humming_playback_rounded_tail_repeat_tempo COMMAND humming_playback_runtime_test --rounded-tail-repeat-tempo)
  add_test(NAME humming_playback_rounded_tail_stop COMMAND humming_playback_runtime_test --rounded-tail-stop)
  add_test(NAME humming_playback_rounded_tail_fractional_phase COMMAND humming_playback_runtime_test --rounded-tail-fractional-phase)
  add_test(NAME humming_playback_rounded_tail_skip COMMAND humming_playback_runtime_test --rounded-tail-skip)
  add_test(NAME humming_playback_rounded_tail_host_failure COMMAND humming_playback_runtime_test --rounded-tail-host-failure)
  add_test(NAME humming_playback_rounded_tail_tempo_after_start COMMAND humming_playback_runtime_test --rounded-tail-tempo-after-start)
  add_test(NAME humming_playback_rounded_tail_same_key COMMAND humming_playback_runtime_test --rounded-tail-same-key)
  add_test(NAME humming_playback_maximum_precision_tempo COMMAND humming_playback_runtime_test --maximum-precision-tempo)
  add_test(NAME humming_playback_delayed_continuation COMMAND humming_playback_runtime_test --delayed-continuation)
  add_test(NAME humming_playback_stale_success_continuation COMMAND humming_playback_runtime_test --stale-success-continuation)
  set_tests_properties(humming_playback_delayed_continuation PROPERTIES TIMEOUT 90)
  add_test(NAME humming_playback_precise_tempo COMMAND humming_playback_runtime_test --precise-tempo)
  set_tests_properties(humming_playback_precise_tempo PROPERTIES TIMEOUT 60)
  add_test(NAME humming_playback_future_range COMMAND humming_playback_runtime_test --future-range)
  add_test(NAME humming_playback_invalid_tempo_position COMMAND humming_playback_runtime_test --invalid-tempo-position)
  add_test(NAME humming_playback_capture_stop COMMAND humming_playback_runtime_test --capture-stop)
  add_executable(humming_waiting_tempo_test tests/waiting_tempo.cpp)
  target_link_libraries(humming_waiting_tempo_test PRIVATE humming_tempo_timeline humming_realtime_midi)
  add_test(NAME humming_waiting_tempo COMMAND humming_waiting_tempo_test)
  add_executable(humming_render_fence_test tests/render_fence.cpp)
  target_link_libraries(humming_render_fence_test PRIVATE humming_playback_boundary humming_score_playback_plan humming_playback_install)
  add_test(NAME humming_render_fence COMMAND humming_render_fence_test)
  add_executable(humming_render_pacer_test tests/render_pacer.cpp)
  target_include_directories(humming_render_pacer_test PRIVATE src)
  add_test(NAME humming_render_pacer COMMAND humming_render_pacer_test)
  add_executable(humming_score_playback_integration_test tests/score_playback_integration.cpp)
  target_link_libraries(humming_score_playback_integration_test PRIVATE humming_playback_boundary humming_score_playback_plan humming_playback_install)
  add_test(NAME humming_score_playback_integration COMMAND humming_score_playback_integration_test)
  add_executable(humming_render_only_test tests/render_only.cpp)
  target_link_libraries(humming_render_only_test PRIVATE humming_playback_install)
  add_test(NAME humming_render_only COMMAND humming_render_only_test)
  add_executable(humming_playback_boundary_test tests/playback_boundary.cpp)
  target_link_libraries(humming_playback_boundary_test PRIVATE humming_playback_boundary humming_realtime_midi humming_tempo_timeline)
  add_test(NAME humming_playback_boundary COMMAND humming_playback_boundary_test)
  add_executable(humming_realtime_midi_test tests/realtime_midi.cpp)
  target_link_libraries(humming_realtime_midi_test PRIVATE humming_realtime_midi)
  add_test(NAME humming_realtime_midi COMMAND humming_realtime_midi_test)
  add_executable(humming_playback_commands_test tests/playback_commands.cpp)
  target_link_libraries(humming_playback_commands_test PRIVATE humming_score_commands humming_score_playback_control humming_realtime_voices)
  add_test(NAME humming_playback_commands COMMAND humming_playback_commands_test)
  add_executable(humming_realtime_voices_test tests/realtime_voices.cpp)
  target_link_libraries(humming_realtime_voices_test PRIVATE humming_realtime_voices)
  add_test(NAME humming_realtime_voices COMMAND humming_realtime_voices_test)
  add_executable(humming_tempo_timeline_test tests/tempo_timeline.cpp)
  target_link_libraries(humming_tempo_timeline_test PRIVATE humming_tempo_timeline)
  add_test(NAME humming_tempo_timeline COMMAND humming_tempo_timeline_test)
  add_executable(humming_score_playback_control_test tests/score_playback_control.cpp)
  target_link_libraries(humming_score_playback_control_test PRIVATE humming_score_playback_control humming_restoration_schedule)
  add_test(NAME humming_score_playback_control COMMAND humming_score_playback_control_test)
  add_executable(humming_playback_state_test tests/playback_state.cpp)
  target_link_libraries(humming_playback_state_test PRIVATE humming_playback_state)
  add_test(NAME humming_playback_state COMMAND humming_playback_state_test)
  add_executable(humming_midi_schedule_test tests/midi_schedule.cpp)
  target_link_libraries(humming_midi_schedule_test PRIVATE humming_midi_schedule)
  add_test(NAME humming_midi_schedule COMMAND humming_midi_schedule_test)
  add_executable(humming_hummingbird_midi_test tests/hummingbird_midi.cpp)
  target_link_libraries(humming_hummingbird_midi_test PRIVATE humming_hummingbird_midi)
  add_test(NAME humming_hummingbird_midi COMMAND humming_hummingbird_midi_test)
  add_executable(humming_hummingbird_profile_test tests/hummingbird_profile.cpp)
  target_link_libraries(humming_hummingbird_profile_test PRIVATE humming_hummingbird_midi)
  target_compile_definitions(humming_hummingbird_profile_test PRIVATE
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml"
    VERIFICATION_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../diagnostics/issue-110/verification.yaml")
  add_test(NAME humming_hummingbird_profile COMMAND humming_hummingbird_profile_test)
  add_executable(humming_stream_smoke tests/smoke.cpp)
  target_link_libraries(humming_stream_smoke PRIVATE juce::juce_core sqlite3 ixwebsocket)
  target_compile_definitions(humming_stream_smoke PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
  add_test(NAME humming_stream_smoke COMMAND humming_stream_smoke)
  add_executable(humming_score_types_test tests/score_types.cpp)
  target_link_libraries(humming_score_types_test PRIVATE humming_score_types)
  add_test(NAME humming_score_types COMMAND humming_score_types_test)
  add_executable(humming_score_stream_test tests/score_stream.cpp)
  target_link_libraries(humming_score_stream_test PRIVATE humming_score_stream)
  add_test(NAME humming_score_stream COMMAND humming_score_stream_test)
  add_executable(humming_score_storage_test tests/score_storage.cpp)
  target_link_libraries(humming_score_storage_test PRIVATE humming_score_stream)
  add_test(NAME humming_score_storage COMMAND humming_score_storage_test)
  add_executable(humming_score_migration_test tests/score_migration.cpp)
  target_link_libraries(humming_score_migration_test PRIVATE humming_score_stream)
  add_test(NAME humming_score_migration COMMAND humming_score_migration_test)
  add_executable(humming_score_commands_test tests/score_commands.cpp)
  target_link_libraries(humming_score_commands_test PRIVATE humming_score_commands)
  target_compile_definitions(humming_score_commands_test PRIVATE
    VERIFICATION_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../diagnostics/issue-110/verification.yaml"
    HUMMINGBIRD_PROFILE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/instruments/hummingbird.yaml")
  add_test(NAME humming_score_commands COMMAND humming_score_commands_test)
  add_test(NAME humming_score_commands_fx COMMAND humming_score_commands_test --fx-only)
  set_tests_properties(humming_score_commands_fx PROPERTIES TIMEOUT 20)
endif()
