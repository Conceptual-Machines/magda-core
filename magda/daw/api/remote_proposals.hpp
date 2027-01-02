// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <cstdint>
#include <optional>

#include "remote_api.hpp"

namespace magda::remote {

/// Batch steps an agent proposes; nothing runs until the user applies them (#3488).
struct Proposal {
    std::uint64_t id = 0;
    juce::String name;
    juce::var steps;
    /// The proposing client's identity and grant, which the steps run under when applied.
    RequestContext client;
};

struct ProposalOutcome {
    std::uint64_t id = 0;
    juce::String name;
    juce::String status;  ///< applied, declined or failed
    juce::String message;
    juce::var results{};  ///< When applied, each step's new ids, in step order.
};

/**
 * @brief The one proposal waiting for the user, and how the last one ended.
 *
 * App-wide rather than per host so the UI can listen without outliving the Remote API.
 * Message thread only; listeners hear every change.
 */
class ProposalBoard : public juce::ChangeBroadcaster {
  public:
    static ProposalBoard& getInstance();

    const std::optional<Proposal>& pending() const {
        return pending_;
    }
    const std::optional<ProposalOutcome>& lastOutcome() const {
        return lastOutcome_;
    }

    /// The new proposal's id, or nullopt while another waits.
    std::optional<std::uint64_t> post(const juce::String& name, const juce::var& steps,
                                      const RequestContext& client);
    /** @brief post, taking the place of a waiting proposal from the same client (#3927). */
    std::optional<std::uint64_t> postOrReplace(const juce::String& name, const juce::var& steps,
                                               const RequestContext& client);
    std::optional<Proposal> take();
    void settle(ProposalOutcome outcome);
    void clear();

  private:
    std::optional<Proposal> pending_;
    std::optional<ProposalOutcome> lastOutcome_;
    std::uint64_t nextId_ = 1;
};

}  // namespace magda::remote
