// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>

#include "core/ControlTarget.hpp"
#include "core/TrackManager.hpp"

namespace magda::daw::ui {

/**
 * @brief A rack's own link targets in a macro or modulator menu: the chain selector, then each
 * chain's note delay, volume and pan (#1808, #3578, #3533).
 *
 * Item ids run from @p baseId: the selector at it, each kind's chains 1000 apart after it.
 */
struct RackLinkTargets {
    static constexpr int kKindStride = 1000;

    static void addTo(juce::PopupMenu& menu, const magda::ChainNodePath& rackPath, int baseId,
                      const std::function<bool(const magda::ControlTarget&)>& isLinked) {
        if (rackPath.getType() != magda::ChainNodeType::Rack)
            return;
        menu.addItem(baseId, "Chain Select", true,
                     isLinked(magda::ControlTarget::rackChainSelector(rackPath)));

        const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath);
        if (rack == nullptr || rack->chains.empty())
            return;
        for (int kind = 0; kind < kNumChainKinds; ++kind) {
            juce::PopupMenu chains;
            for (std::size_t c = 0; c < rack->chains.size(); ++c) {
                const auto& chain = rack->chains[c];
                const auto name =
                    chain.name.isNotEmpty() ? chain.name : "Chain " + juce::String(c + 1);
                chains.addItem(itemId(baseId, kind, c), name, true,
                               isLinked(chainTarget(kind, rackPath.withChain(chain.id))));
            }
            menu.addSubMenu(kChainKindNames[kind], chains);
        }
    }

    static bool isRackTarget(const magda::ControlTarget& target) {
        using Kind = magda::ControlTarget::Kind;
        return target.kind == Kind::RackChainSelector || target.kind == Kind::RackChainNoteDelay ||
               target.kind == Kind::RackChainVolume || target.kind == Kind::RackChainPan;
    }

    /// The target a menu result picked, or none when it is not one of these items.
    static std::optional<magda::ControlTarget> targetFor(int result,
                                                         const magda::ChainNodePath& rackPath,
                                                         int baseId) {
        if (result == baseId)
            return magda::ControlTarget::rackChainSelector(rackPath);
        const auto offset = result - baseId - kKindStride;
        if (offset < 0 || offset >= kNumChainKinds * kKindStride)
            return std::nullopt;
        const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath);
        const auto c = static_cast<std::size_t>(offset % kKindStride);
        if (rack == nullptr || c >= rack->chains.size())
            return std::nullopt;
        return chainTarget(offset / kKindStride, rackPath.withChain(rack->chains[c].id));
    }

  private:
    static constexpr int kNumChainKinds = 3;
    static constexpr const char* kChainKindNames[kNumChainKinds] = {"Note Delay", "Volume", "Pan"};

    static int itemId(int baseId, int kind, std::size_t chain) {
        return baseId + kKindStride * (kind + 1) + static_cast<int>(chain);
    }

    static magda::ControlTarget chainTarget(int kind, const magda::ChainNodePath& chainPath) {
        switch (kind) {
            case 0:
                return magda::ControlTarget::rackChainNoteDelay(chainPath);
            case 1:
                return magda::ControlTarget::rackChainVolume(chainPath);
            default:
                return magda::ControlTarget::rackChainPan(chainPath);
        }
    }
};

}  // namespace magda::daw::ui
