// The design language. Ours, not an imitation of any existing plugin's artwork.
//
// Flat modern dark. Everything is drawn with `juce::Path` and `juce::Graphics` — no bitmaps, no
// filmstrips, no WebView. That is not an aesthetic preference: a Pi has to redraw this, and a
// filmstrip knob is a texture upload per frame where an arc is four floats.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace proteus::ui::theme {

// --- palette ---------------------------------------------------------------------------------
inline const juce::Colour ground   { 0xff0e0f11 };  ///< behind everything
inline const juce::Colour panel    { 0xff17191c };  ///< a panel's fill
inline const juce::Colour raised   { 0xff1f2227 };  ///< a control's well, a selected tab
inline const juce::Colour edge     { 0xff2c3036 };  ///< hairlines and borders
inline const juce::Colour text     { 0xffeceae6 };  ///< values and headings
inline const juce::Colour textDim  { 0xff878d96 };  ///< labels, units, anything secondary
inline const juce::Colour accent   { 0xfff2a64b };  ///< amber: the thing you are touching
inline const juce::Colour secondary{ 0xff57b6b2 };  ///< teal: the thing that is happening

/// Amber at low alpha, for fills behind an active value.
inline juce::Colour accentWash(float alpha) { return accent.withAlpha(alpha); }
inline juce::Colour secondaryWash(float alpha) { return secondary.withAlpha(alpha); }

/// Red is reserved. It means something is wrong — a rejected bank, a clipped output — and is
/// never decoration, so that when a player sees it on stage it means exactly one thing.
inline const juce::Colour warn { 0xffd9544f };

// --- metrics ---------------------------------------------------------------------------------
//
// The window must stay operable at 800x480 and scale to Retina. Pure proportional scaling fails
// at the small end: 0.62 of a 13 px label is 8 px, which is not readable on a Pi screen at arm's
// length on a dark stage. So sizes are scaled with a FLOOR, and the layout reflows at a
// breakpoint instead of shrinking indefinitely.
inline constexpr int   kMinWidth       = 800;
inline constexpr int   kMinHeight      = 480;
inline constexpr int   kDefaultWidth   = 1320;
inline constexpr int   kDefaultHeight  = 1000;
inline constexpr int   kMaxWidth       = 3200;
inline constexpr int   kMaxHeight      = 2000;

/// Below this width the layout drops to its compact arrangement.
inline constexpr int   kCompactWidth   = 1060;

/// The height the sound-design block needs for every panel to be shown at a usable size: full
/// knobs, a readable envelope curve, and five cord rows.
///
/// 800x480 cannot physically hold that plus the arp strip and the performance strip — 480 px of
/// height is less than the panels alone need — so below this the block SCROLLS rather than
/// squashing. That keeps the owner's requirement intact: no switching categories to do sound
/// design, every panel still on one page in the same place, just reached by scrolling instead of
/// by being shrunk until the knobs vanish.
inline constexpr int   kSoundDesignMinHeight = 580;

inline constexpr float kReferenceWidth = 1320.0f;

/// Scale for spacing and graphics. Clamped so a very wide window does not grow the chrome without
/// limit and a narrow one does not collapse it.
[[nodiscard]] inline float scaleFor(int width)
{
    return juce::jlimit(0.62f, 1.9f, static_cast<float>(width) / kReferenceWidth);
}

/// Font size with a readability floor. `base` is the size at the reference width.
[[nodiscard]] inline float fontSize(float base, float scale, float floorPx = 10.0f)
{
    return juce::jmax(floorPx, base * scale);
}

inline constexpr float kCorner = 3.0f;

// --- type ------------------------------------------------------------------------------------
//
// Inter for UI and a monospace face for values, as specified. JUCE 8 resolves these by family
// name through the OS; where neither is installed — a headless Pi image with no fonts beyond the
// defaults — `withFallback` keeps the layout identical and only the glyphs change. A missing font
// must never move a control.
[[nodiscard]] inline juce::Font uiFont(float size, bool bold = false)
{
    juce::FontOptions o{ "Inter", size, bold ? juce::Font::bold : juce::Font::plain };
    return juce::Font{ o.withFallbacks({ "Helvetica Neue", "DejaVu Sans", "Liberation Sans" }) };
}

/// For anything the player reads as a number. A proportional face makes a changing value jitter
/// sideways; a monospace one does not, which matters when you are watching a knob and not the
/// label.
[[nodiscard]] inline juce::Font valueFont(float size, bool bold = false)
{
    juce::FontOptions o{ "JetBrains Mono", size, bold ? juce::Font::bold : juce::Font::plain };
    return juce::Font{ o.withFallbacks({ "SF Mono", "Menlo", "DejaVu Sans Mono",
                                         "Liberation Mono", "Courier New" }) };
}

// --- drawing helpers ---------------------------------------------------------------------------

/// A panel: flat fill, one hairline edge, no bevel and no gradient.
inline void drawPanel(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour fill = panel)
{
    g.setColour(fill);
    g.fillRoundedRectangle(r, kCorner);
    g.setColour(edge);
    g.drawRoundedRectangle(r.reduced(0.5f), kCorner, 1.0f);
}

/// A section heading: small, dim, letter-spaced by hand because JUCE has no tracking.
inline void drawHeading(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& label,
                        float scale, juce::Colour colour = textDim)
{
    g.setColour(colour);
    g.setFont(uiFont(fontSize(10.5f, scale, 9.0f), true));
    juce::String spaced;
    for (int i = 0; i < label.length(); ++i) {
        spaced += label[i];
        if (i + 1 < label.length()) spaced += ' ';
    }
    g.drawText(spaced.toUpperCase(), r, juce::Justification::centredLeft, false);
}

}  // namespace proteus::ui::theme
