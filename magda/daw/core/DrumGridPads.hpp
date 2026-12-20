// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <bitset>
#include <memory>
#include <vector>

#include "DeviceInfo.hpp"
#include "TypeIds.hpp"

namespace magda {

struct ChainInfo;
struct RackInfo;

/**
 * A pad-per-chain device's pads, as model state (#2207).
 *
 * A Drum Grid's pads are a rack of chains the device owns: `DeviceInfo::pads`.
 * The model holds them, the project file saves them, every edit writes them,
 * and the plugin is filled from them. One direction, so nothing can drift.
 *
 * They were a projection of the plugin's saved state until #2207 (#2192, #2200,
 * #2205): decoded from `pluginState` and rebuilt on every capture, which made
 * the plugin the truth and the model a lagging mirror of it. A pad added since
 * the last capture was missing from the plan, a pad removed since was still in
 * it, and neither showed because the plugin played itself.
 * `readLegacyPads()` is all that is left of that reader, and it runs once, at
 * load, on a project saved before the pads moved.
 */

/// The pads a Drum Grid has, and the note its first one answers to: seven octaves from C0.
constexpr int kPadCount = 84;
constexpr int kPadBaseNote = 24;

/// The grid shows one octave a page, and opens on the one from C3 until a page is chosen (#3482).
constexpr int kPadsPerPage = 12;
constexpr int kPadPageCount = kPadCount / kPadsPerPage;
constexpr int kDefaultPadPage = (60 - kPadBaseNote) / kPadsPerPage;
static_assert(kPadCount % kPadsPerPage == 0 && kPadBaseNote % kPadsPerPage == 0);

/// The note a new pad sends its devices, whichever key triggers it: the root a Sampler
/// has by default, so every layer on a pad plays at its own pitch (#3432).
constexpr int kPadRootNote = 60;

/// The outputs a project saved before #3010 could send a pad to: 0 the grid's
/// own mix, 1 upwards multi-out buses. Read at load and migrated onto channels.
constexpr int kPadBusCount = 32;

/// True when devices of this type keep their chains as pads.
bool isPadRackDevice(const juce::String& pluginId);

/// True when @p rackId names a pad rack rather than one the app allocated.
bool isPadRackId(RackId rackId);

/// The RackId a pad rack owned by `deviceId` carries.
///
/// Negative, and never INVALID_RACK_ID. Rack ids the app allocates start at 1,
/// so the negative space is free and a pad rack can be keyed and looked up like
/// any other rack without an allocator that does not reach here.
///
/// Derived rather than stored, so a device that is copied or re-keyed cannot
/// carry another device's rack id: `stampPadRackId()` re-derives it wherever a
/// DeviceId is assigned.
RackId padRackIdFor(DeviceId deviceId);

/// The MIDI note pad @p padIndex answers to.
int padNoteFor(int padIndex);

/// The parameter slot a pad's level and pan live in, or -1 when the pad's range
/// starts outside the grid. Also the pad's index on the grid.
///
/// A Drum Grid registers padLevelN and padPanN for a fixed N per pad and reaches
/// them by the pad's bottom note, not by the order its chains were made: a pad
/// added first can hold chain 0 and still drive slot 17. Anything binding a pad
/// to those parameters has to ask the same question the device does.
int padParameterSlot(const ChainInfo& pad);

/// Point `device.pads->id` at whatever `device.id` currently is. No-op for a
/// device with no pads.
void stampPadRackId(DeviceInfo& device);

/// @p device's pads, made (empty) if it has none. Only call for a pad-per-chain
/// device; anything else has no pads to give.
RackInfo& ensurePads(DeviceInfo& device);

/// The pad chain covering @p padIndex, or null.
ChainInfo* findPadChain(RackInfo& pads, int padIndex);
const ChainInfo* findPadChain(const RackInfo& pads, int padIndex);

/// The pad chain covering @p padIndex, made if it is not there yet.
///
/// A new one answers to that pad's note alone and sends its devices kPadRootNote.
ChainInfo& ensurePadChain(RackInfo& pads, int padIndex);

/// The note @p pad sends its devices for its bottom note; kPadRootNote for a pad not made yet.
int padRootNote(const ChainInfo* pad);

/// The next free chain id in @p pads.
///
/// Pad chain ids are rack-local and stay with the pad across saves, so nothing
/// that names one (a macro, a mod, an op key) has to be remapped.
ChainId nextPadChainId(const RackInfo& pads);

/// The pad carrying @p chainId, or null.
ChainInfo* findPadChainById(RackInfo& pads, ChainId chainId);
const ChainInfo* findPadChainById(const RackInfo& pads, ChainId chainId);

/// True when @p pad's chain holds an element.
bool padHasDevices(const ChainInfo& pad);

/// Links inside @p pad's devices that name grid @p gridId's pad chain @p from name @p to
/// instead. A copy's ids are remapped, but a pad chain id is not, so a copy moved onto another
/// pad needs this.
void movePadLinks(ChainInfo& pad, DeviceId gridId, ChainId from, ChainId to);

/// The device a pad sampler needs to play @p samplePath, rooted on @p rootNote.
///
/// Model state, not a live plugin: the sample path and the root note are the
/// sampler's own saved properties, so a pad built this way needs nothing
/// re-derived after a save and reload.
DeviceInfo padSamplerDevice(const juce::String& samplePath, int rootNote);

/// What @p pad's first device is called, inside a rack too: a sampler by the
/// sample it plays. Empty for a pad with no device.
juce::String padVoiceName(const ChainInfo& pad);

/// What an unnamed @p pad is called: its voice, else its note.
juce::String padDefaultName(const ChainInfo& pad);

/// What @p pad is called on its button, in the editor and on its channel: the name it was
/// given, else its default. `ChainInfo::name` holds only a given name.
juce::String padDisplayName(const ChainInfo& pad);

/// The notes @p pad answers to that started, given the notes its devices were
/// @p played: a pad plays its notes transposed onto its root (#2669).
std::vector<int> padNotesPlayed(const ChainInfo& pad, const std::bitset<128>& played);

/// The pads a project saved before #2207 kept inside `pluginState`, as a rack.
///
/// Null for a device that is not pad-per-chain, one with no pads saved, and
/// state that cannot be read. Handles both a v2 document and pre-v2 engine XML.
std::unique_ptr<RackInfo> readLegacyPads(const juce::String& pluginId,
                                         const juce::String& pluginState);

/// Move a pre-#2207 device's pads out of its plugin state and into the model.
///
/// No-op once the device has pads, so a project saved since is never re-read
/// from the copy its plugin state still carries. One with nothing to read gets
/// an empty pad rack, which every pad device owns. A pad plugin saved before pad
/// ids existed arrives with `INVALID_DEVICE_ID`; ids are allocated once the
/// whole project is loaded, by `TrackManager::allocatePadDeviceIds()`, which is
/// also where a colliding one would be caught.
void migrateLegacyPads(DeviceInfo& device);

}  // namespace magda
