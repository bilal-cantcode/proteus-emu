# Renders the editor to PNG at exact sizes, so the definition-of-done screenshots are
# reproducible rather than "a window dragged to roughly the right size".
#
# A dev tool: nothing in src/plugin depends on it, and it is not shipped. It needs JUCE, so it only
# exists when the plugin is being built.
juce_add_console_app(uishot PRODUCT_NAME "uishot")

file(GLOB PROTEUS_PLUGIN_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/plugin/*.cpp")
file(GLOB PROTEUS_PLUGIN_GUI_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/plugin/gui/*.cpp")

target_sources(uishot PRIVATE
    main.cpp ${PROTEUS_PLUGIN_SOURCES} ${PROTEUS_PLUGIN_GUI_SOURCES})

target_include_directories(uishot PRIVATE "${CMAKE_SOURCE_DIR}/src/plugin")

target_compile_definitions(uishot PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_COREIMAGE_LOADER=0
    # Permitted HERE ONLY, for runDispatchLoopUntil: this tool has to let the editor's timer tick
    # and the bank scan land before it captures. The shipped plugin sets this to 0, which is what
    # makes "no modal dialogs" a compile error rather than a code-review note.
    JUCE_MODAL_LOOPS_PERMITTED=1
    # The plugin sources reference the JucePlugin_* macros that juce_add_plugin normally defines.
    # A console app has none, so the few this tool actually reaches are supplied here.
    JucePlugin_Name="Proteus Emu"
    JucePlugin_IsSynth=1
    JucePlugin_WantsMidiInput=1
    JucePlugin_ProducesMidiOutput=1
    JucePlugin_IsMidiEffect=0)

target_link_libraries(uishot PRIVATE
    proteus_core
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_gui_basics
    juce::juce_recommended_config_flags)
