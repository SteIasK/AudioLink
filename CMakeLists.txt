cmake_minimum_required(VERSION 3.22)
project(AudioLink VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment version")
endif()

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.6
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(JUCE)

# ------------------------------------------------------------------------------
# 1. Main Plugin: AudioLink (VST3 + AU on macOS, VST3 on Windows)
#    Handles:
#    - Instrument Link (Send MIDI + Recv Audio) -> Ideal for Bitwig Instrument Track
#    - Send Audio                               -> Ideal for Logic Audio FX slot
#    - Receive Audio
#    - Send Audio + MIDI
# ------------------------------------------------------------------------------
if(APPLE)
    set(AUDIOLINK_FORMATS AU VST3)
    set(AUDIOLINK_COPY_AFTER_BUILD TRUE)
else()
    set(AUDIOLINK_FORMATS VST3)
    set(AUDIOLINK_COPY_AFTER_BUILD FALSE)
endif()

juce_add_plugin(AudioLink
    COMPANY_NAME "AudioLink"
    BUNDLE_ID "com.audiolink.plugin"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT TRUE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD ${AUDIOLINK_COPY_AFTER_BUILD}
    PLUGIN_MANUFACTURER_CODE Alnk
    PLUGIN_CODE Aln1
    FORMATS ${AUDIOLINK_FORMATS}
    PRODUCT_NAME "AudioLink"
)

target_sources(AudioLink PRIVATE
    Source/Protocol.h
    Source/DiscoveryService.h
    Source/PluginProcessor.h
    Source/PluginProcessor.cpp
    Source/PluginEditor.h
    Source/PluginEditor.cpp
)

target_compile_definitions(AudioLink PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    AUDIOLINK_MIDI_FX_ONLY=0
)

target_link_libraries(AudioLink PRIVATE
    juce::juce_audio_utils
    juce::juce_audio_formats
    juce::juce_core
    juce::juce_gui_basics
    juce::juce_gui_extra
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags
)

# ------------------------------------------------------------------------------
# 2. Companion Plugin (macOS only): AudioLink MIDI (AU MIDI FX)
#    Specifically for Logic Pro's "MIDI FX" slot above Alchemy / native AUs,
#    because Apple AU spec separates MIDI FX (aumi) from Audio FX (aufx/aumf).
# ------------------------------------------------------------------------------
if(APPLE)
    juce_add_plugin(AudioLinkMIDI
        COMPANY_NAME "AudioLink"
        BUNDLE_ID "com.audiolink.midifx"
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT TRUE
        IS_MIDI_EFFECT TRUE
        EDITOR_WANTS_KEYBOARD_FOCUS TRUE
        COPY_PLUGIN_AFTER_BUILD TRUE
        PLUGIN_MANUFACTURER_CODE Alnk
        PLUGIN_CODE AlnM
        FORMATS AU
        PRODUCT_NAME "AudioLink MIDI"
    )

    target_sources(AudioLinkMIDI PRIVATE
        Source/Protocol.h
        Source/DiscoveryService.h
        Source/PluginProcessor.h
        Source/PluginProcessor.cpp
        Source/PluginEditor.h
        Source/PluginEditor.cpp
    )

    target_compile_definitions(AudioLinkMIDI PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        AUDIOLINK_MIDI_FX_ONLY=1
    )

    target_link_libraries(AudioLinkMIDI PRIVATE
        juce::juce_audio_utils
        juce::juce_audio_formats
        juce::juce_core
        juce::juce_gui_basics
        juce::juce_gui_extra
        PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
    )
endif()
