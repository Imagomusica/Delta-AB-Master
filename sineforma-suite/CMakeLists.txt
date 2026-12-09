cmake_minimum_required(VERSION 3.22)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
# Windows: static MSVC runtime, so the VST3 loads in Pyramix without the VC++ redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "")
project(SineFormaMastering VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# JUCE: -DJUCE_DIR=/path/to/JUCE (on this Mac: ~/DuneBuild/build-options/_deps/juce-src, 8.0.15), otherwise downloaded
include(FetchContent)
if(JUCE_DIR)
    add_subdirectory(${JUCE_DIR} juce EXCLUDE_FROM_ALL)
else()
    FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.15 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

set(PLUGIN_FORMATS VST3 Standalone)
if(APPLE)
    list(APPEND PLUGIN_FORMATS AU)
endif()

juce_add_plugin(SineFormaMastering
    COMPANY_NAME "SineForma"
    PLUGIN_MANUFACTURER_CODE Sfrm
    PLUGIN_CODE SfMs
    FORMATS ${PLUGIN_FORMATS}
    PRODUCT_NAME "SineForma Mastering"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    VST3_CATEGORIES Fx Mastering
    AU_MAIN_TYPE kAudioUnitType_Effect
    COPY_PLUGIN_AFTER_BUILD FALSE)

set(SF_MODULE_SOURCES
    modules/dune/PluginProcessor.cpp
    modules/dune/PluginEditor.cpp
    modules/deltacomp/PluginProcessor.cpp
    modules/deltacomp/PluginEditor.cpp
    modules/paysage/PluginProcessor.cpp
    modules/paysage/PluginEditor.cpp)

target_sources(SineFormaMastering PRIVATE
    Source/SuiteProcessor.cpp
    Source/SuiteEditor.cpp
    Source/FileDeck.cpp
    ${SF_MODULE_SOURCES})
target_include_directories(SineFormaMastering PRIVATE shared)

target_compile_definitions(SineFormaMastering PUBLIC
    SINEFORMA_SUITE=1
    DUNE_CLASSIQUE=0
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_PLUGINHOST_VST3=1 $<$<PLATFORM_ID:Darwin>:JUCE_PLUGINHOST_AU=1>)

if(MSVC)
    target_compile_options(SineFormaMastering PRIVATE /bigobj /fp:precise)
    target_compile_options(SineFormaMastering PUBLIC /Zi)
endif()
if(MSVC AND TARGET SineFormaMastering_VST3)
    target_link_options(SineFormaMastering_VST3 PRIVATE /DEBUG /OPT:REF /OPT:ICF)   # PDB: readable crash reports
endif()

target_link_libraries(SineFormaMastering
    PRIVATE juce::juce_audio_utils juce::juce_audio_processors juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# Tests: suite == the three plugins in series, bypass, forwarded parameters, state, order; editor snapshots
option(SINEFORMA_TESTS "Build the suite tests" ON)
if(SINEFORMA_TESTS)
    foreach(t suite_tests suite_snap paysage_check search_snap)
        juce_add_console_app(${t} PRODUCT_NAME "${t}")
        target_sources(${t} PRIVATE tests/${t}.cpp Source/SuiteProcessor.cpp Source/SuiteEditor.cpp Source/FileDeck.cpp ${SF_MODULE_SOURCES})
        target_include_directories(${t} PRIVATE shared)
        target_compile_definitions(${t} PRIVATE SINEFORMA_SUITE=1 SINEFORMA_NO_ENTRY=1 DUNE_CLASSIQUE=0
            JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="SineForma Mastering" JUCE_STANDALONE_APPLICATION=1
            JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_AU=1)
        target_link_libraries(${t} PRIVATE juce::juce_audio_utils juce::juce_audio_processors juce::juce_dsp juce::juce_gui_extra
            PUBLIC juce::juce_recommended_config_flags)
    endforeach()
endif()

if(SINEFORMA_TESTS)
    juce_add_console_app(vst3_check PRODUCT_NAME "vst3_check")
    target_sources(vst3_check PRIVATE tests/vst3_check.cpp)
    target_compile_definitions(vst3_check PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_link_libraries(vst3_check PRIVATE juce::juce_audio_processors juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags)
endif()

if(SINEFORMA_TESTS)
    juce_add_console_app(dune_port_tests PRODUCT_NAME "dune_port_tests")
    target_sources(dune_port_tests PRIVATE tests/dune_port_tests.cpp modules/dune/PluginProcessor.cpp modules/dune/PluginEditor.cpp)
    target_include_directories(dune_port_tests PRIVATE shared)
    target_compile_definitions(dune_port_tests PRIVATE SINEFORMA_SUITE=1 DUNE_CLASSIQUE=0 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
        JucePlugin_Name="Dune" JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_PLUGINHOST_VST3=1)
    target_link_libraries(dune_port_tests PRIVATE juce::juce_audio_utils juce::juce_audio_processors juce::juce_dsp PUBLIC juce::juce_recommended_config_flags)
endif()

# Windows: the tests keep big buffers on the stack, and the editors' sources are large
if(MSVC AND SINEFORMA_TESTS)
    foreach(t suite_tests suite_snap paysage_check search_snap vst3_check dune_port_tests)
        target_compile_options(${t} PRIVATE /bigobj)
        target_link_options(${t} PRIVATE /STACK:16777216)
    endforeach()
endif()
