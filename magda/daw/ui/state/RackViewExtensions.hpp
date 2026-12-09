// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file RackViewExtensions.hpp
 * @brief Views extensions add to racks, each a panel beside the rack's chain list (#3579).
 *
 * Message thread only. With nothing registered a rack is unchanged.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "core/ChainNodePath.hpp"
#include "core/RackSnapshot.hpp"
#include "core/TrackManager.hpp"

namespace magda {

/** @brief A view an extension shows on one rack. */
class RackViewComponent : public juce::Component {
  public:
    /** @brief The rack changed; changes in a burst arrive as one call. Message thread. */
    virtual void rackChanged(const RackSnapshot& rack) {
        juce::ignoreUnused(rack);
    }

    /** @brief The rack was deleted; the view is destroyed right after. */
    virtual void rackRemoved() {}
};

/** @brief A rack view registration. */
struct RackView {
    /// The sidebar toggle's tooltip.
    juce::String name;
    /// The sidebar toggle's SVG icon; none shows a generic panel icon.
    juce::String iconSvg;
    /// The panel's width in pixels.
    int width = 200;
    /// Null declines the rack, which then shows neither panel nor toggle.
    std::function<std::unique_ptr<RackViewComponent>(const ChainNodePath&, const RackSnapshot&)>
        create;
};

/** @brief The registered rack views. A change broadcasts, and open racks remake their views. */
class RackViewExtensions : public juce::ChangeBroadcaster {
  public:
    static RackViewExtensions& getInstance();

    void add(const juce::String& id, RackView view);
    void remove(const juce::String& id);

    struct Source {
        juce::String id;
        /// Changes when the id is registered again, so views of the old one are remade.
        std::uint64_t serial = 0;
        RackView view;
    };
    std::vector<Source> sources() const;

  private:
    std::map<juce::String, Source> views_;
    std::uint64_t nextSerial_ = 1;
};

/**
 * @brief One rack's extension views: made from the registrations the rack's factory accepts,
 *        kept across the rack's rebuilds, and told when the rack changes.
 */
class RackViewHost : private TrackManagerListener,
                     private juce::ChangeListener,
                     private juce::AsyncUpdater {
  public:
    struct Placed {
        juce::String id;
        std::uint64_t serial = 0;
        RackView view;
        bool shown = true;
        std::unique_ptr<RackViewComponent> component;
    };

    /// @p viewsChanged runs when views are made, dropped, shown or hidden, for the rack to lay
    /// itself out and add the new components.
    RackViewHost(const ChainNodePath& rackPath, std::function<void()> viewsChanged);
    ~RackViewHost() override;

    /** @brief Sorted by registration id. */
    const std::vector<Placed>& views() const {
        return views_;
    }

    void setShown(const juce::String& id, bool shown);

    /** @brief The shown views' total width. */
    int shownWidth() const;

    /** @brief Makes or drops views to match the registrations and the rack. */
    void sync();

    /** @brief Delivers a pending change now, as the message loop would. */
    void flush();

  private:
    void tracksChanged() override;
    void trackPropertyChanged(int trackId) override;
    void trackDevicesChanged(TrackId trackId) override;
    void devicePropertyChanged(const ChainNodePath& devicePath) override;
    void deviceAdded(const ChainNodePath& devicePath, const DeviceInfo& device) override;
    void deviceParameterChanged(const ChainNodePath& devicePath, int paramIndex,
                                float newValue) override;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void handleAsyncUpdate() override;
    void watch(TrackId trackId);
    void deliver();

    ChainNodePath rackPath_;
    std::function<void()> viewsChanged_;
    std::vector<Placed> views_;
    std::optional<RackSnapshot> last_;
    /// Hidden views by registration id, kept while the rack is shown.
    std::set<juce::String> hidden_;
    /// Set apart from the AsyncUpdater, which queues nothing without a message loop.
    bool pending_ = false;
};

}  // namespace magda
