// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "CorrectionImport.hpp"
#include "MonitorCorrection.hpp"

namespace magda::daw::audio::monitor {

/** @brief The hardware a correction belongs to: an output device and its channels, from zero. */
struct MonitorOutput {
    juce::String device;
    std::vector<int> channels;

    bool isValid() const {
        return device.isNotEmpty() && !channels.empty();
    }
    auto operator<=>(const MonitorOutput& other) const {
        if (const auto order = device.compare(other.device); order != 0)
            return order <=> 0;
        return channels <=> other.channels;
    }
    bool operator==(const MonitorOutput&) const = default;
};

/**
 * @brief This machine's monitor corrections, one for each output device and pair (#3831).
 *
 * Kept in the app's settings and never in a project. Message thread only.
 */
class CorrectionProfiles {
  public:
    class Listener {
      public:
        virtual ~Listener() = default;
        /// The output in use, or its correction, is another one.
        virtual void monitorCorrectionChanged() = 0;
    };

    static CorrectionProfiles& getInstance();

    /// Holds nothing on disk until it is given a directory.
    CorrectionProfiles() = default;

    /// Reads the profiles kept in @p directory, and keeps them there from now on.
    void setDirectory(const juce::File& directory);

    void setCurrentOutput(MonitorOutput output);
    const MonitorOutput& currentOutput() const {
        return output_;
    }

    /// The correction for the output in use, or null when it has none.
    std::shared_ptr<const Correction> current() const;

    /// Loads @p file into the output in use. On an error the correction stays as it was.
    std::optional<ImportError> import(const juce::File& file, ImportTarget target);

    /// Replaces the correction of the output in use; an empty one removes it.
    std::optional<ImportError> setCorrection(const Correction& correction);

    void addListener(Listener* listener) {
        listeners_.add(listener);
    }
    void removeListener(Listener* listener) {
        listeners_.remove(listener);
    }

  private:
    using Profiles = std::map<MonitorOutput, std::shared_ptr<const Correction>>;

    static Profiles read(const juce::File& directory);
    static bool write(const juce::File& directory, const Profiles& profiles);
    void notify();

    juce::File directory_;
    Profiles profiles_;
    MonitorOutput output_;
    juce::ListenerList<Listener> listeners_;
};

}  // namespace magda::daw::audio::monitor
