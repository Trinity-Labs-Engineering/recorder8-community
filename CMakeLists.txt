cmake_minimum_required(VERSION 3.22)

project(recorder8 VERSION 0.1.0 LANGUAGES C CXX)

option(RECORDER8_BUILD_PLUGIN "Build the JUCE plug-in and standalone JACK client" ON)
option(RECORDER8_BUILD_TESTS "Build recorder8 tests" ON)
set(JUCE_SOURCE_DIR "" CACHE PATH "Path to a JUCE source checkout")
set(RECORDER8_PLUGIN_FORMATS "Standalone;LV2;VST3" CACHE STRING
    "JUCE formats to build for recorder8")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(recorder8_core STATIC
    src/TrackEngine.cpp
    src/TrackEngine.h
)
target_include_directories(recorder8_core PUBLIC src)
target_compile_features(recorder8_core PUBLIC cxx_std_20)
set_target_properties(recorder8_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(RECORDER8_BUILD_PLUGIN)
    if(JUCE_SOURCE_DIR AND EXISTS "${JUCE_SOURCE_DIR}/CMakeLists.txt")
        add_subdirectory("${JUCE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE" EXCLUDE_FROM_ALL)
    elseif(DEFINED ENV{JUCE_SOURCE_DIR} AND EXISTS "$ENV{JUCE_SOURCE_DIR}/CMakeLists.txt")
        add_subdirectory("$ENV{JUCE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE" EXCLUDE_FROM_ALL)
    else()
        include(FetchContent)
        FetchContent_Declare(juce
            GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
            GIT_TAG 4f43011b96eb0636104cb3e433894cda98243626
        )
        FetchContent_MakeAvailable(juce)
    endif()

    juce_add_plugin(recorder8
        COMPANY_NAME "Trinity Labs"
        BUNDLE_ID "uk.co.trinity-labs.recorder8"
        PLUGIN_MANUFACTURER_CODE TrLb
        PLUGIN_CODE Rc08
        PRODUCT_NAME "recorder8"
        DESCRIPTION "Eight-track stereo loop recorder"
        LV2URI "https://trinity-labs.co.uk/plugins/recorder8"
        FORMATS ${RECORDER8_PLUGIN_FORMATS}
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE
    )

    target_sources(recorder8 PRIVATE
        src/PluginProcessor.cpp
        src/PluginProcessor.h
    )
    # The application entry point must belong to the standalone target. Putting
    # it in JUCE's shared plug-in archive lets the linker discard it before it
    # can satisfy the executable's `main` symbol.
    target_sources(recorder8_Standalone PRIVATE src/StandaloneApp.cpp)
    target_link_libraries(recorder8 PRIVATE
        recorder8_core
        juce::juce_audio_utils
        juce::juce_audio_formats
        juce::juce_dsp
        juce::juce_osc
        PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
    )
    target_compile_definitions(recorder8 PUBLIC
        JUCE_ALSA=1
        JUCE_JACK=1
        JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1
        JUCE_USE_FLAC=1
        JUCE_USE_MP3AUDIOFORMAT=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
    )
endif()

if(RECORDER8_BUILD_TESTS)
    enable_testing()
    add_executable(recorder8_tests tests/TrackEngineTests.cpp)
    target_link_libraries(recorder8_tests PRIVATE recorder8_core)
    add_test(NAME recorder8_core COMMAND recorder8_tests)
endif()
