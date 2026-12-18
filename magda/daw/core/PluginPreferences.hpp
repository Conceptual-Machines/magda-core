// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "DeviceInfo.hpp"
#include "KitRow.hpp"

namespace magda {

// Per-plugin user preferences that travel with the user, not the project.
// Persisted keys must name the real MAGDA device/plugin, not runtime wrapper
// plugins. Use identifierForDevice() to derive those keys from
// DeviceInfo instead of reading pluginId/uniqueId directly at call sites.
class PluginPreferences {
  public:
    class Listener {
      public:
        virtual ~Listener() = default;
        virtual void drumGridPreferenceChanged(const juce::String& pluginIdentifier) {
            juce::ignoreUnused(pluginIdentifier);
        }
        virtual void externalPluginFormatPreferenceChanged(std::optional<PluginFormat> preference) {
            juce::ignoreUnused(preference);
        }
        virtual void aiSoundDesignerPreferenceChanged(const juce::String& pluginIdentifier) {
            juce::ignoreUnused(pluginIdentifier);
        }
    };

    static PluginPreferences& getInstance();

    /** True iff MIDI clips on tracks whose primary instrument has this
     *  preference key should open in the Drum Grid editor by default rather
     *  than the Piano Roll. Returns true for built-in DrumGrid even when
     *  nothing is recorded, so the default UX works without on-disk config. */
    bool prefersDrumGrid(const juce::String& pluginIdentifier) const;

    /** Toggle the drum-grid preference. Writes immediately to disk. */
    void setPrefersDrumGrid(const juce::String& pluginIdentifier, bool prefer);

    /** Optional browser/category override. Values are UX labels such as
     *  "Instrument", "MIDI FX", "Audio FX", or "Analyzer". The override wins
     *  for browser grouping/display only and does not change technical
     *  capabilities. */
    juce::String browserCategoryOverride(const juce::String& pluginIdentifier) const;

    /** Set/clear the browser/category override. Writes immediately to disk. */
    void setBrowserCategoryOverride(const juce::String& pluginIdentifier,
                                    const juce::String& categoryOverride);

    /** The format listed when an external plugin is scanned in several; none lists every one
     *  (#3629). A default for browsing only: every scanned format stays addable. */
    std::optional<PluginFormat> externalPluginFormatPreference() const;
    void setExternalPluginFormatPreference(std::optional<PluginFormat> preference);

    /** @p plugins with each plugin's other formats left out where it is scanned in the
     *  preferred one. */
    juce::Array<juce::PluginDescription> preferredExternalPlugins(
        const juce::Array<juce::PluginDescription>& plugins) const;

    /** The formats of @p listed among @p plugins that preferredExternalPlugins() leaves out. */
    juce::Array<juce::PluginDescription> hiddenFormatsOf(
        const juce::PluginDescription& listed,
        const juce::Array<juce::PluginDescription>& plugins) const;

    /** Compatibility helper for the legacy MIDI FX category override. */
    bool treatsAsMidiFx(const juce::String& pluginIdentifier) const;

    /** Compatibility helper for the legacy MIDI FX category override. */
    void setTreatsAsMidiFx(const juce::String& pluginIdentifier, bool treatAsMidiFx);

    /** True iff the AI Sound Designer icon/panel should be exposed for this
     *  plugin. Defaults to true (opt-out): a plugin that has a registered
     *  sound-design agent shows the panel unless the user has hidden it. */
    bool aiSoundDesignerEnabled(const juce::String& pluginIdentifier) const;

    /** Show/hide the AI Sound Designer panel for this plugin. Writes
     *  immediately to disk and notifies listeners. */
    void setAiSoundDesignerEnabled(const juce::String& pluginIdentifier, bool enabled);

    /** Canonical key for user-global plugin preferences from the MAGDA model.
     *  External plugins prefer DeviceInfo::uniqueId (JUCE scan identity).
     *  Internal MAGDA devices fall back to DeviceInfo::pluginId ("4osc",
     *  "drumgrid", ...). This keeps call sites out of the legacy naming split. */
    static juce::String identifierForDevice(const DeviceInfo& device);

    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    /** The user-global default drum-kit rows for this plugin. Empty vector if
     *  no default has been recorded. Stamped onto new instances when they're
     *  added to a track. */
    std::vector<magda::KitRow> defaultKitRows(const juce::String& pluginIdentifier) const;

    /** Record the user-global default kit. Called automatically whenever the
     *  user edits the kit on any instance — the most recent edit wins. Pass
     *  an empty vector to clear. */
    void setDefaultKitRows(const juce::String& pluginIdentifier,
                           const std::vector<magda::KitRow>& rows);

  private:
    PluginPreferences();
    void loadUnlocked();
    void saveUnlocked() const;
    void notifyDrumGridPreferenceChanged(const juce::String& pluginIdentifier);
    void notifyExternalPluginFormatPreferenceChanged(std::optional<PluginFormat> preference);
    void notifyAiSoundDesignerPreferenceChanged(const juce::String& pluginIdentifier);

    mutable std::mutex mutex_;
    std::unordered_set<juce::String> drumGridPlugins_;
    // Plugins for which the user has hidden the AI Sound Designer panel. Stored
    // as an opt-out set so the default (absent from the set) is "shown".
    std::unordered_set<juce::String> aiSoundDesignerHidden_;
    std::unordered_map<juce::String, juce::String> categoryOverrides_;
    std::unordered_map<juce::String, std::vector<magda::KitRow>> defaultKits_;
    std::optional<PluginFormat> externalFormatPreference_ = PluginFormat::VST3;
    juce::ListenerList<Listener> listeners_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginPreferences)
};

}  // namespace magda
