# The JUCE plugin. This is the ONLY tree where juce:: appears (ADR 0001).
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

# Globbed for the same reason src/core globs: several engineers add files here in parallel and a
# hand-maintained list means every one of them edits this file and they collide.
file(GLOB_RECURSE PROTEUS_PLUGIN_SOURCES CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
file(GLOB_RECURSE PROTEUS_PLUGIN_HEADERS CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/*.h")

target_sources(ProteusEmuPlugin PRIVATE ${PROTEUS_PLUGIN_SOURCES} ${PROTEUS_PLUGIN_HEADERS})
target_include_directories(ProteusEmuPlugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_compile_definitions(ProteusEmuPlugin PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0
    # The UI is pure juce::Path / juce::Graphics vector drawing. Nothing loads an image, so the
    # image formats are compiled out: smaller binary, and the build fails if anyone reaches for a
    # PNG filmstrip instead of drawing it.
    JUCE_USE_COREIMAGE_LOADER=0
    # No modal dialogs, ever. docs/11-live-performance.md: nothing may block the UI thread waiting
    # for IO, and a host whose message thread is blocked can stop servicing audio callbacks. With
    # this at 0, juce::FileChooser::showDialog and the other blocking calls do not compile, so the
    # rule is enforced by the build instead of by remembering it.
    JUCE_MODAL_LOOPS_PERMITTED=0)

target_link_libraries(ProteusEmuPlugin
    PRIVATE
        proteus_core
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
