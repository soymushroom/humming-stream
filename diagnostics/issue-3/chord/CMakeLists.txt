cmake_minimum_required(VERSION 3.24)
project(issue3_chord_diagnostic LANGUAGES C CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This diagnostic currently requires Windows")
endif()
if(NOT JUCE_SOURCE_DIR)
  message(FATAL_ERROR "Set JUCE_SOURCE_DIR to an existing JUCE checkout")
endif()

set(CMAKE_CXX_STANDARD 20)
set(JUCE_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(JUCE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("${JUCE_SOURCE_DIR}" juce)
add_executable(issue3_chord_measure chord_measure.cpp)
target_compile_definitions(issue3_chord_measure PRIVATE
  JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
  JUCE_STANDALONE_APPLICATION=1
  JUCE_PLUGINHOST_VST3=1
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0
  JUCE_USE_WIN_WEBVIEW2=0)
target_link_libraries(issue3_chord_measure PRIVATE juce::juce_audio_processors juce::juce_gui_extra)
