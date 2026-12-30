// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <optional>

#include "ui/layout/HeightRange.hpp"

namespace magda::daw::ui {

/**
 * @brief Enum defining all available panel content types
 */
enum class PanelContentType {
    Empty,  // No selection - shows nothing
    PluginBrowser,
    MediaExplorer,
    PresetBrowser,
    Inspector,
    AIChatConsole,
    ScriptingConsole,
    TrackChain,
    PianoRoll,
    WaveformEditor,
    DrumGridClipView,
    ChordClipView,
    AutomationClipEditor,
    AudioClipProperties,
    Versions
};

/**
 * @brief Information about a panel content type
 */
struct PanelContentInfo {
    PanelContentType type;
    juce::String name;
    juce::String description;
    juce::String iconName;  // Name of SVG icon in BinaryData
};

/**
 * @brief Abstract base class for all panel content types
 *
 * Each content type (browser, inspector, console, etc.) inherits from this
 * and provides its own UI implementation. Content instances are created
 * lazily and cached by TabbedPanel.
 */
class PanelContent : public juce::Component {
  public:
    PanelContent() = default;
    ~PanelContent() override = default;

    /**
     * @brief Get the content type identifier
     */
    virtual PanelContentType getContentType() const = 0;

    /**
     * @brief Get metadata about this content type
     */
    virtual PanelContentInfo getContentInfo() const = 0;

    /**
     * @brief Called when this content becomes the active tab
     * Override to refresh data or start updates
     */
    virtual void onActivated() {}

    /**
     * @brief Called when this content is no longer the active tab
     * Override to pause updates or save state
     */
    virtual void onDeactivated() {}

    /**
     * @brief Called when the parent panel expands from collapsed state
     * Override to grab focus on a primary input field
     */
    virtual void onPanelExpanded() {}

    /** @brief Set by a host that closes on Esc. The content calls it for an Esc it has no use for;
     *  returns whether the host took it. */
    std::function<bool()> onUnusedEscape;

    /**
     * @brief Whether this content wants the parent panel to show a header bar
     */
    virtual bool wantsHeader() const {
        return false;
    }

    /**
     * @brief Reparent header controls into the given header bar component
     * Called when this content becomes active. Content should call
     * headerBar.addAndMakeVisible() for each control it wants in the header.
     */
    virtual void populateHeader(juce::Component& headerBar) {
        juce::ignoreUnused(headerBar);
    }

    /**
     * @brief Remove header controls from the header bar
     * Called when this content is about to be deactivated. Content should
     * reparent controls back to itself via addChildComponent().
     */
    virtual void depopulateHeader(juce::Component& headerBar) {
        juce::ignoreUnused(headerBar);
    }

    /**
     * @brief Layout header controls within the given bounds
     * Called from the parent panel's resized(). Content positions its
     * controls that were added via populateHeader().
     */
    virtual void layoutHeader(juce::Rectangle<int> headerBounds) {
        juce::ignoreUnused(headerBounds);
    }

    /** @brief The height this content wants its header bar at; 0 takes the panel's own. */
    virtual int preferredHeaderHeight() const {
        return 0;
    }

    /**
     * @brief Get the optimal panel height for the current content/device.
     * @param windowHeight Total window height for ratio-based calculations.
     * @return Preferred height in pixels, or 0 if no preference (use panel default).
     */
    virtual int getOptimalPanelHeight(int windowHeight) const {
        juce::ignoreUnused(windowHeight);
        return 0;
    }

    /** @brief Content-height needs (#3119): the panel won't shrink below the minimum, and a
     *  header double-click sizes it to the ideal. Empty means no preference. */
    virtual HeightRange getHeightRange() const {
        return {};
    }

  private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PanelContent)
};

/** Get the localized display name for a content type. */
juce::String getContentTypeName(PanelContentType type);

/** Get the icon name for a content type (not translated). */
juce::String getContentTypeIcon(PanelContentType type);

/** Stable id for a content type, used to persist panel layout in Config.
 *  Never derived from the enum's numeric value, so reordering PanelContentType
 *  cannot silently repoint a saved setting. */
juce::String getContentTypeId(PanelContentType type);

/** Resolve a stable content-type id back to its enum value. Returns nullopt
 *  for an id this build does not know, so a config written by a different
 *  build degrades to the defaults instead of failing to open. */
std::optional<PanelContentType> contentTypeFromId(const juce::String& id);

/** Every PanelContentType, in declaration order. Backs the reverse id lookup;
 *  a new content type belongs here as well as in getContentTypeId. */
std::array<PanelContentType, 15> allContentTypes();

}  // namespace magda::daw::ui
