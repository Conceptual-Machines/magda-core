// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <vector>

#include "ClipInfo.hpp"
#include "EditOperation.hpp"
#include "Source.hpp"

namespace magda {

/// The sources.restore call pooling the files @p clips play under their ids, by path (#3543).
/// Empty when no clip is audio.
std::optional<EditOperation> sourcesRestoreOperation(const std::vector<ClipInfo>& clips);

/// Reads sources.restore params; nullopt with @p error set when an entry does not decode.
std::optional<std::vector<Source>> readSourcesRestore(const juce::var& params, juce::String& error);

/// Pool each of @p sources under its id; the refusal when an id or path is pooled otherwise.
std::optional<juce::String> poolSources(const std::vector<Source>& sources);

}  // namespace magda
