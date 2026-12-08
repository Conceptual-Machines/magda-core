// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file TrackRowExtensions.hpp
 * @brief What extensions add to each arrangement track row: header accessories and lane overlays.
 *
 * Message thread only (#3577). A registration change broadcasts, and open panels add or drop
 * their components; with nothing registered the arrangement is unchanged.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_set>
#include <utility>
#include <vector>

#include "TimelineState.hpp"
#include "core/TypeIds.hpp"

namespace magda {

/** @brief A component an extension adds to one track's row. */
class TrackRowComponent : public juce::Component {
  public:
    /** @brief The track's properties changed. */
    virtual void trackChanged() {}

    /** @brief The track was deleted; the component is destroyed right after. */
    virtual void trackRemoved() {}
};

/** @brief Sits in the track header below its controls, as tall as its registration asks. */
class TrackHeaderAccessory : public TrackRowComponent {};

/** @brief Sits over the track's lane, above its clips; local x lines up with the ruler. */
class TrackLaneOverlay : public TrackRowComponent {
  public:
    /** @brief Zoom or scroll moved; @p mapping turns beats into local x. Repaints. */
    virtual void setTimeMapping(const HorizontalMapping& mapping) {
        mapping_ = mapping;
        repaint();
    }

    const HorizontalMapping& getTimeMapping() const {
        return mapping_;
    }

  private:
    HorizontalMapping mapping_;
};

/** @brief A header accessory registration. */
struct HeaderAccessory {
    /// Pixels the accessory takes below a track's controls; 0 gives the track none.
    std::function<int(TrackId)> height;
    std::function<std::unique_ptr<TrackHeaderAccessory>(TrackId)> create;
};

/** @brief A lane overlay registration. */
struct LaneOverlay {
    /// Off, the overlay lets clicks through to the clips under it.
    bool interceptsMouse = false;
    /// May return nullptr to leave a track without one.
    std::function<std::unique_ptr<TrackLaneOverlay>(TrackId)> create;
};

/** @brief One shown registration, as a panel builds its components from it. */
template <typename Part> struct TrackRowSource {
    juce::String id;
    /// Changes when the id is registered again, so components of the old one are remade.
    std::uint64_t serial = 0;
    /// Empty for overlays, which every row takes.
    std::function<int(TrackId)> height;
    std::function<std::unique_ptr<Part>(TrackId)> make;

    bool wants(TrackId track) const {
        return !height || height(track) > 0;
    }
};

/** @brief The registered accessories and overlays. */
class TrackRowExtensions : public juce::ChangeBroadcaster {
  public:
    static TrackRowExtensions& getInstance();

    void addAccessory(const juce::String& id, HeaderAccessory accessory);
    void addOverlay(const juce::String& id, LaneOverlay overlay);
    /** @brief Drops the accessory or overlay registered as @p id. */
    void remove(const juce::String& id);

    /** @brief Shows or hides one registration on every track, e.g. from a View menu item. */
    void setShown(const juce::String& id, bool shown);
    bool isShown(const juce::String& id) const;

    /** @brief An accessory's height changed; panels lay their rows out again. */
    void heightsChanged();

    /** @brief The shown accessories' total height on @p track. */
    int accessoryHeight(TrackId track) const;

    std::vector<TrackRowSource<TrackHeaderAccessory>> accessorySources() const;
    std::vector<TrackRowSource<TrackLaneOverlay>> overlaySources() const;

  private:
    template <typename Registration> struct Entry {
        Registration registration;
        std::uint64_t serial = 0;
    };

    std::map<juce::String, Entry<HeaderAccessory>> accessories_;
    std::map<juce::String, Entry<LaneOverlay>> overlays_;
    std::set<juce::String> hidden_;
    std::uint64_t nextSerial_ = 1;
};

/** @brief One panel's components for the rows it shows, kept per track across rebuilds. */
template <typename Part> class TrackRowParts {
  public:
    struct Placed {
        std::uint64_t serial = 0;
        int height = 0;
        std::unique_ptr<Part> component;
    };
    using Key = std::pair<juce::String, TrackId>;

    /**
     * @brief Keeps a component for each source and row that wants one; returns those made.
     *
     * Components of rows no longer shown are dropped, after trackRemoved() when @p exists says
     * the track is gone. The caller adds the new ones to its panel.
     */
    std::vector<Part*> sync(const std::vector<TrackRowSource<Part>>& sources,
                            const std::vector<TrackId>& rows,
                            const std::function<bool(TrackId)>& exists) {
        const std::unordered_set<TrackId> shown(rows.begin(), rows.end());
        for (auto it = parts_.begin(); it != parts_.end();) {
            const auto& [key, placed] = *it;
            const auto* source = findSource(sources, key.first);
            if (source != nullptr && source->serial == placed.serial &&
                shown.contains(key.second) && source->wants(key.second)) {
                ++it;
                continue;
            }
            if (!exists(key.second))
                placed.component->trackRemoved();
            it = parts_.erase(it);
        }

        std::vector<Part*> made;
        for (const auto& source : sources) {
            for (TrackId track : rows) {
                const Key key{source.id, track};
                if (auto it = parts_.find(key); it != parts_.end()) {
                    it->second.height = source.height ? source.height(track) : 0;
                    continue;
                }
                if (!source.wants(track))
                    continue;
                auto component = source.make ? source.make(track) : nullptr;
                if (component == nullptr)
                    continue;
                made.push_back(component.get());
                parts_.emplace(key, Placed{source.serial, source.height ? source.height(track) : 0,
                                           std::move(component)});
            }
        }
        return made;
    }

    void trackChanged(TrackId track) {
        for (auto& [key, placed] : parts_)
            if (key.second == track)
                placed.component->trackChanged();
    }

    /** @brief Sorted by registration id, then track. */
    const std::map<Key, Placed>& all() const {
        return parts_;
    }

    void clear() {
        parts_.clear();
    }

  private:
    static const TrackRowSource<Part>* findSource(const std::vector<TrackRowSource<Part>>& sources,
                                                  const juce::String& id) {
        for (const auto& source : sources)
            if (source.id == id)
                return &source;
        return nullptr;
    }

    std::map<Key, Placed> parts_;
};

}  // namespace magda
