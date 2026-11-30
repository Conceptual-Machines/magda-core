// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <vector>

#include "../components/common/ProposalControls.hpp"

namespace magda {

namespace remote {
class RemoteApiHost;
}

/// A client holding a live connection, or one whose sessionless MCP calls are recent.
struct ActiveRemoteClient {
    juce::String name, transport, lastOperation;
};

std::vector<ActiveRemoteClient> activeRemoteClients(remote::RemoteApiHost& host);

/**
 * @brief The footer's Remote API popover (#3488): listeners, connected clients and their last
 * operation, and the staged proposal.
 */
class RemoteApiPopover : public juce::Component, private juce::Timer {
  public:
    RemoteApiPopover();
    ~RemoteApiPopover() override;

    std::function<void()> onOpenSettings;

    void paint(juce::Graphics& g) override;
    void resized() override;

  private:
    struct Line {
        juce::String left, right;
        bool live = false;
    };

    void timerCallback() override;
    void refresh();
    void layoutToFit();

    std::vector<Line> transports_;
    std::vector<Line> clients_;
    daw::ui::ProposalControls proposal_;
    juce::TextButton settings_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RemoteApiPopover)
};

}  // namespace magda
