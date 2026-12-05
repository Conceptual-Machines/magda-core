// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include "IdAllocator.hpp"

/**
 * @brief Confines the ids each object kind allocates to ranges a caller gives (#3556).
 *
 * Two copies of a project applying each other's steps are given disjoint ranges, so
 * neither names a new object with an id the other uses. With no range set for a kind,
 * its ids come from the free counter as before.
 */
namespace magda::id_ranges {

/// Adds ids first..last (inclusive) to those @p kind allocates from. Empty on success,
/// else why it was refused.
juce::String add(IdKind kind, int first, int last);

/// Returns @p kind to the free counter.
void clear(IdKind kind);

/// The allocator behind @p kind.
IdAllocator& allocator(IdKind kind);

/// Why creating a @p kind fails now, or empty while it has ids left.
juce::String spentReason(IdKind kind);

/// The kind's name as callers spell it ("track", "automationPoint").
juce::String name(IdKind kind);

}  // namespace magda::id_ranges
