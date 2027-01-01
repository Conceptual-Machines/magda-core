// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace magda {

/// Line and Flat are the gain envelope's (#3064), Marker places the audio editor's warp markers
/// and Label its label regions (#2316). Move and Range are the arrangement's (#3869).
enum class EditTool { Pointer, Pencil, Slice, Glue, Erase, Line, Flat, Marker, Label, Move, Range };

/** @brief An editor with its own active tool and its own tool keys. */
enum class EditSurface { Arrangement, MidiEditor, AudioEditor, GainEnvelope };

inline constexpr std::array kEditSurfaces{EditSurface::Arrangement, EditSurface::MidiEditor,
                                          EditSurface::AudioEditor, EditSurface::GainEnvelope};

/** @brief @p surface's tools, in toolbar order. */
const std::vector<EditTool>& editToolsOf(EditSurface surface);

/**
 * @brief Which keys pick which tool on each surface (#3871).
 *
 * A key can pick a different tool on each surface, which an app-wide KeyPressMappingSet can't hold.
 * The defaults are 1 onwards, in toolbar order.
 */
class EditToolKeyMap {
  public:
    EditToolKeyMap();

    const std::vector<juce::KeyPress>& keysFor(EditSurface surface, EditTool tool) const;
    /** @brief The tool @p key picks on @p surface; the first in toolbar order if two share it. */
    std::optional<EditTool> toolFor(EditSurface surface, const juce::KeyPress& key) const;

    void addKey(EditSurface surface, EditTool tool, const juce::KeyPress& key);
    void removeKey(EditSurface surface, EditTool tool, int index);
    void resetToDefaults();

    /** @brief The tools whose keys differ from the defaults; void when none do. */
    juce::var toVar() const;
    /** @brief The defaults with @p saved, a toVar() result, on top. */
    void loadFromVar(const juce::var& saved);

  private:
    std::map<std::pair<EditSurface, EditTool>, std::vector<juce::KeyPress>> keys_;
};

/** @brief The tool keys in use. Broadcasts when they change, so tooltips can follow. */
class EditToolKeys : public juce::ChangeBroadcaster {
  public:
    static EditToolKeys& getInstance();

    const EditToolKeyMap& get() const {
        return map_;
    }
    void set(const EditToolKeyMap& map);
    void loadFromConfig();

  private:
    EditToolKeyMap map_;
};

}  // namespace magda
