// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

#include "BinaryData.h"

namespace magda {

// Marks a subtree that re-resolves its fonts from FontManager whenever the look
// and feel changes. The font-scale refresh multiplies cached fonts by the change
// ratio, which would land on top of a fresh resolve and apply the scale twice,
// so it skips subtrees that say they handle it themselves.
inline const juce::Identifier& resolvesOwnFontsProperty() {
    static const juce::Identifier id("magdaResolvesOwnFonts");
    return id;
}

inline void markResolvesOwnFonts(juce::Component& component) {
    component.getProperties().set(resolvesOwnFontsProperty(), true);
}

inline bool resolvesOwnFonts(const juce::Component& component) {
    return component.getProperties().contains(resolvesOwnFontsProperty());
}

class FontManager {
  public:
    FontManager(const FontManager&) = delete;
    FontManager& operator=(const FontManager&) = delete;

    enum class Weight { Regular, Medium, SemiBold, Bold };

    static FontManager& getInstance();

    // Initialize fonts (call once at startup)
    bool initialize();

    // Shutdown and release fonts (call before JUCE shutdown)
    void shutdown();

    // Get Inter font with specified weight and size
    juce::Font getInterFont(float size, Weight weight = Weight::Regular) const;

    // Convenience methods for common UI fonts
    juce::Font getUIFont(float size = 14.0f) const;        // Regular
    juce::Font getUIFontMedium(float size = 14.0f) const;  // Medium
    juce::Font getUIFontBold(float size = 14.0f) const;    // Bold
    juce::Font getHeadingFont(float size = 18.0f) const;   // SemiBold
    juce::Font getButtonFont(float size = 13.0f) const;    // Medium
    juce::Font getTimeFont(float size = 16.0f) const;      // SemiBold (for time displays)

    // Get Microgramma D Extended Bold font (for MPC-style displays)
    juce::Font getMicrogrammaFont(float size = 11.0f) const;

    // Get JetBrains Mono font (for console/code displays)
    juce::Font getMonoFont(float size = 13.0f) const;

    /** @brief Geist, for track names; Inter when it failed to load. */
    juce::Font getTrackNameFont(float size = 12.0f, Weight weight = Weight::Medium) const;

    /**
     * @brief The UI typeface for text that names no font, in the user's family or Inter.
     * Null when neither is loaded.
     */
    juce::Typeface::Ptr getDefaultTypeface(bool bold) const;

    // Check if Inter fonts are loaded
    bool isInitialized() const {
        return initialized;
    }

  private:
    FontManager() = default;
    ~FontManager() = default;

    bool initialized = false;

    // Font typefaces
    juce::Typeface::Ptr interRegular;
    juce::Typeface::Ptr interMedium;
    juce::Typeface::Ptr interSemiBold;
    juce::Typeface::Ptr interBold;
    juce::Typeface::Ptr geistRegular;
    juce::Typeface::Ptr geistMedium;
    juce::Typeface::Ptr microgrammaBold;
    juce::Typeface::Ptr jetBrainsMonoRegular;

    // CJK fallback (Noto Sans CJK SC Regular — covers zh, ja, ko glyphs that
    // Inter, Microgramma, and JetBrains Mono all lack).
    juce::Typeface::Ptr notoSansCJK;
    juce::String notoSansCJKFamily;

    // Bundled Inter family name, used as a script fallback for user-selected UI
    // fonts: Inter covers Latin, Cyrillic, Greek, and Vietnamese, so a Latin-only
    // system font still renders Russian (and other supported locales) correctly.
    juce::String interFamily;

    // Apply the bundled fallback families to the given font so characters not
    // covered by the primary typeface resolve via Inter (Latin/Cyrillic/Greek)
    // then Noto Sans CJK (zh/ja/ko).
    juce::Font withScriptFallbacks(juce::Font font) const;

    // Fallback system font name
    static constexpr const char* FALLBACK_FONT = "Helvetica";
};

}  // namespace magda
