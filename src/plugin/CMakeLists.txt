juce_add_plugin(ProteusEmuPlugin
    PRODUCT_NAME            "Proteus Emu"
    COMPANY_NAME            "TODO"
    PLUGIN_MANUFACTURER_CODE Prtu
    PLUGIN_CODE             Pemu
    FORMATS                 AU VST3 LV2 Standalone
    LV2URI                  "https://example.invalid/proteus-emu"
    IS_SYNTH                TRUE
    NEEDS_MIDI_INPUT        TRUE
    NEEDS_MIDI_OUTPUT       TRUE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD TRUE)

target_sources(ProteusEmuPlugin PRIVATE PluginProcessor.cpp)
target_compile_definitions(ProteusEmuPlugin PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(ProteusEmuPlugin PRIVATE
    proteus_core juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
