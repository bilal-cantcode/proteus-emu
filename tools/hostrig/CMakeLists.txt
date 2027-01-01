# The headless host rig.
#
# WHY THIS EXISTS
# ---------------
# Fifteen lines of `docs/11-live-performance.md` could not be answered from a unit test, because
# every one of them is about what happens to the plugin *inside a host*: the buffer size changing,
# the interface being unplugged, a session reloading, an hour of playing. Those were marked
# PENDING rather than assumed, and this is the rig that turns them into numbers.
#
# WHAT IT IS, AND WHAT IT IS NOT
# ------------------------------
# It links `ProteusEmuProcessor` directly, exactly as `tools/uishot` does, and drives it through
# the `juce::AudioProcessor` contract a DAW uses: prepareToPlay, processBlock, releaseResources,
# getStateInformation, setStateInformation, a play head. That gives control no validator has — it
# can change the sample rate in the middle of a held chord, or pull the device out between two
# blocks, and then measure what came out.
#
# It deliberately does NOT go through the VST3/AU/LV2 wrapper. `pluginval --strictness-level 10`
# does, on the built binaries, and that is the other half of the gate
# (`scripts/qa/run-pluginval.sh`). Neither one replaces the other: the rig reaches scenarios
# pluginval has no vocabulary for, and pluginval reaches wrapper code the rig never links.
# `docs/11-live-performance.md` §5 lists both, and so does CI.
#
# A dev tool. Nothing in src/ depends on it and it is not shipped.
juce_add_console_app(proteus_hostrig PRODUCT_NAME "proteus-hostrig")

file(GLOB PROTEUS_PLUGIN_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/plugin/*.cpp")
file(GLOB PROTEUS_PLUGIN_GUI_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/plugin/gui/*.cpp")

target_sources(proteus_hostrig PRIVATE
    main.cpp
    Rig.cpp
    Checks.cpp
    # Synthetic fixtures, so the rig needs no corpus and CI can run every check with no banks at
    # all. CLAUDE.md rule 1: nothing derived from banks/ ever reaches this repository, which
    # includes a preset name in a fixture.
    "${CMAKE_SOURCE_DIR}/tests/support/SyntheticBank.cpp"
    ${PROTEUS_PLUGIN_SOURCES} ${PROTEUS_PLUGIN_GUI_SOURCES})

target_include_directories(proteus_hostrig PRIVATE
    "${CMAKE_SOURCE_DIR}/src/plugin"
    "${CMAKE_SOURCE_DIR}/tests/support")

target_compile_definitions(proteus_hostrig PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_COREIMAGE_LOADER=0
    # Permitted HERE ONLY, for runDispatchLoopUntil: the rig has to let the loader thread's
    # result land and the editor's timer tick. The shipped plugin target sets this to 0, which is
    # what makes "no modal dialogs" a compile error rather than a code-review note — and
    # `scripts/qa/assert-audit.sh` checks that it is still 0 there, so this line cannot quietly
    # become the project's setting.
    JUCE_MODAL_LOOPS_PERMITTED=1
    # The plugin sources reference the JucePlugin_* macros juce_add_plugin normally defines.
    JucePlugin_Name="Proteus Emu"
    JucePlugin_IsSynth=1
    JucePlugin_WantsMidiInput=1
    JucePlugin_ProducesMidiOutput=1
    JucePlugin_IsMidiEffect=0)

target_link_libraries(proteus_hostrig PRIVATE
    proteus_core
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_gui_basics
    juce::juce_audio_formats
    juce::juce_recommended_config_flags)

target_compile_options(proteus_hostrig PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra>)

