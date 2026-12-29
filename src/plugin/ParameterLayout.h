// Turns the frozen contract in `proteus/ParameterIds.h` into an APVTS layout.
//
// Nothing here invents a range, a default or an id. Every value comes from a `params::Spec`, so
// the document, the UI and the engine cannot disagree: there is one table and three readers.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "proteus/ParameterIds.h"

namespace proteus::ui {

/// Builds the whole parameter tree, grouped so a host with no plugin window — Carla, Jalv, a Pi
/// front-end — lands four parameters on four encoders per page.
[[nodiscard]] juce::AudioProcessorValueTreeState::ParameterLayout buildParameterLayout();

/// The options a choice parameter offers, resolved from its spec. Exposed so the UI can populate
/// a combo box from the same source the parameter was built from.
[[nodiscard]] juce::StringArray choicesFor(const params::Spec& spec);

/// True when the engine must sample this parameter at note-on rather than smoothing it.
/// Looked up by id so UI code can mark a control without carrying the spec around.
[[nodiscard]] bool isNoteOnLatchedId(const juce::String& parameterId);

}  // namespace proteus::ui
