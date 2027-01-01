// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_rack_patch.hpp"

#include "remote_handler_fields.hpp"

namespace magda::remote {

using handlers::has;
using handlers::readBool;
using handlers::readDouble;
using handlers::readInt;

RackPropertyPatch rackPatchFromJson(const juce::var& input) {
    RackPropertyPatch patch;
    if (has(input, "bypassed"))
        patch.bypassed = readBool(input, "bypassed");
    if (has(input, "deltaSolo"))
        patch.deltaSolo = readBool(input, "deltaSolo");
    if (has(input, "volumeDb"))
        patch.volumeDb = static_cast<float>(readDouble(input, "volumeDb"));
    if (has(input, "chainSelector"))
        patch.chainSelector = static_cast<float>(readDouble(input, "chainSelector"));
    if (has(input, "variationOrder"))
        patch.variationOrder = variationOrderFromName(input["variationOrder"].toString());
    if (has(input, "cutRepeats"))
        patch.cutRepeats = readBool(input, "cutRepeats");
    if (has(input, "variationKeys"))
        patch.variationKeys = readBool(input, "variationKeys");
    if (has(input, "variationKey"))
        patch.variationKey = readInt(input, "variationKey");
    if (has(input, "multichannel"))
        patch.multichannel = readBool(input, "multichannel");
    if (has(input, "liveChannel"))
        patch.liveChannel = readInt(input, "liveChannel");
    if (has(input, "liveByMidiChannel"))
        patch.liveByMidiChannel = readBool(input, "liveByMidiChannel");
    return patch;
}

bool changesNothing(const RackPropertyPatch& patch, const RackInfo& rack) {
    return (!patch.bypassed || *patch.bypassed == rack.bypassed) &&
           (!patch.volumeDb || *patch.volumeDb == rack.volume) &&
           (!patch.chainSelector || *patch.chainSelector == rack.chainSelector) &&
           (!patch.variationOrder || *patch.variationOrder == rack.variationOrder) &&
           (!patch.cutRepeats || *patch.cutRepeats == rack.cutRepeats) &&
           (!patch.variationKeys || *patch.variationKeys == rack.variationKeys) &&
           (!patch.variationKey || *patch.variationKey == rack.variationKey) &&
           (!patch.multichannel || *patch.multichannel == rack.multichannel) &&
           (!patch.liveChannel || *patch.liveChannel == rack.liveChannel) &&
           (!patch.liveByMidiChannel || *patch.liveByMidiChannel == rack.liveByMidiChannel);
}

}  // namespace magda::remote
