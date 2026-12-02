cmake_minimum_required(VERSION 3.22)
project(BLU VERSION 1.1.0 LANGUAGES C CXX)

set(JUCE_DIR "" CACHE PATH "Path to JUCE 8.0.12 source")
if(JUCE_DIR)
    add_subdirectory("${JUCE_DIR}" juce)
else()
    include(FetchContent)
    FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.12 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

juce_add_plugin(BLU COMPANY_NAME "polS Software"
    BUNDLE_ID software.pols.blu PLUGIN_MANUFACTURER_CODE PolS PLUGIN_CODE BluA
    FORMATS VST3 PRODUCT_NAME "Blu Air" VST3_CATEGORIES Fx EQ EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
target_sources(BLU PRIVATE Plugin.cpp)
target_compile_features(BLU PRIVATE cxx_std_17)
target_compile_definitions(BLU PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(BLU PRIVATE juce::juce_audio_processors juce::juce_dsp
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

option(BLU_BUILD_TESTS "Build BLU's smoke test executable" OFF)
if(BLU_BUILD_TESTS)
    enable_testing()
    add_executable(BLU_Smoke SmokeTest.cpp)
    target_compile_features(BLU_Smoke PRIVATE cxx_std_17)
    target_include_directories(BLU_Smoke PRIVATE $<TARGET_PROPERTY:BLU,INCLUDE_DIRECTORIES>)
    target_compile_definitions(BLU_Smoke PRIVATE $<TARGET_PROPERTY:BLU,COMPILE_DEFINITIONS>)
    target_link_libraries(BLU_Smoke PRIVATE BLU)
    add_test(NAME BLU_Smoke COMMAND BLU_Smoke)
endif()

