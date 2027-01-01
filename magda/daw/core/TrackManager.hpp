// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include "ChainIdRemap.hpp"
#include "ChainNode.hpp"
#include "ChainPlacement.hpp"
#include "DeviceState.hpp"
#include "HostedParameterEdit.hpp"
#include "IdAllocator.hpp"
#include "PadChannels.hpp"
#include "RackVariations.hpp"
#include "SelectionManager.hpp"
#include "TrackInfo.hpp"
#include "TrackTypes.hpp"
#include "ViewModeState.hpp"
#include "audio/plugins/DeviceServices.hpp"

namespace magda {

// Forward declarations
class AudioEngine;

/**
 * @brief Master channel state
 */
struct MasterChannelState {
    float volume = 1.0f;
    float pan = 0.0f;
    bool muted = false;
    bool soloed = false;
    TrackViewSettingsMap viewSettings;  // Visibility per view mode

    bool isVisibleIn(ViewMode mode) const {
        return viewSettings.isVisible(mode);
    }
};

/**
 * @brief Listener interface for track changes
 */
class TrackManagerListener {
  public:
    virtual ~TrackManagerListener() = default;

    // Called when tracks are added, removed, or reordered
    virtual void tracksChanged() = 0;

    // Called when a specific track's properties change
    virtual void trackPropertyChanged(int trackId) {
        juce::ignoreUnused(trackId);
    }

    // Runtime handoff between arrangement and Session playback. The default
    // preserves existing listeners; remote observers override it to keep this
    // live state revision-neutral.
    virtual void trackPlaybackModeChanged(TrackId trackId) {
        trackPropertyChanged(trackId);
    }

    // Called when a track's audio input changes, just before its trackPropertyChanged
    virtual void trackAudioInputChanged(TrackId trackId) {
        juce::ignoreUnused(trackId);
    }

    // Called when a track's MIDI input changes, just before its trackPropertyChanged
    virtual void trackMidiInputChanged(TrackId trackId) {
        juce::ignoreUnused(trackId);
    }

    // Called when master channel properties change
    virtual void masterChannelChanged() {}

    // Called when track selection changes
    virtual void trackSelectionChanged(TrackId trackId) {
        juce::ignoreUnused(trackId);
    }

    // Called just before the element at sourcePath moves into destinationChain
    virtual void chainElementMoving(const ChainNodePath& sourcePath,
                                    const ChainNodePath& destinationChain) {
        juce::ignoreUnused(sourcePath, destinationChain);
    }

    // Called when devices on a track change (added, removed, reordered, bypassed)
    virtual void trackDevicesChanged(TrackId trackId) {
        juce::ignoreUnused(trackId);
    }

    // Called when modifier properties change (rate, waveform, sync, etc.) but not structure
    virtual void deviceModifiersChanged(TrackId trackId) {
        juce::ignoreUnused(trackId);
    }

    // Called when macro/mod display names change. This affects UI labels but
    // should not rebuild device-chain components.
    virtual void modulationNamesChanged(TrackId trackId) {
        juce::ignoreUnused(trackId);
    }

    // Called when an audio-triggered mod fires (gate opens) — sourceTrackId is the sidechain source
    virtual void audioSidechainTriggered(TrackId sourceTrackId) {
        juce::ignoreUnused(sourceTrackId);
    }

    // Called when a device parameter changes (gain, level, etc.)
    virtual void devicePropertyChanged(const ChainNodePath& devicePath) {
        juce::ignoreUnused(devicePath);
    }

    // Called once when a device is freshly added to any chain/track (the single
    // hook every add path funnels through). Fired AFTER trackDevicesChanged, so
    // the engine plugin already exists. Not fired during project load (which
    // commits staged devices in bulk rather than through the add methods).
    virtual void deviceAdded(const ChainNodePath& devicePath, const DeviceInfo& device) {
        juce::ignoreUnused(devicePath, device);
    }

    // Called when a device parameter value changes (for live parameter updates)
    virtual void deviceParameterChanged(const ChainNodePath& devicePath, int paramIndex,
                                        float newValue) {
        juce::ignoreUnused(devicePath, paramIndex, newValue);
    }

    /**
     * @brief What a hosted plugin reports one of its parameters now holds.
     *
     * For drawing only, and deliberately not deviceParameterChanged: that one
     * also commands the engine, and an observation answered with a write is
     * how a knob ends up fighting the plugin
     * (docs/specs/hosted-plugin-parameter-control.md). @p normalised is a
     * position; a surface showing real units converts it.
     *
     * Carries no requirement that the document hold the parameter, which for
     * a plugin's own parameters it does not.
     */
    virtual void deviceParameterObserved(const ChainNodePath& devicePath, int paramIndex,
                                         float normalised, ObservationSource source) {
        juce::ignoreUnused(devicePath, paramIndex, normalised, source);
    }

    // Called when a macro knob value changes (for audio engine sync).
    // `scope` tells the receiver how to interpret `ownerId`:
    //   ChainScope::Track  → ownerId is the TrackId
    //   ChainScope::Rack   → ownerId is the RackId
    //   ChainScope::Device → ownerId is the DeviceId
    // Track and Device id namespaces overlap in practice, so `scope` is the
    // only way to disambiguate — do not key off `ownerId == trackId`.
    virtual void macroValueChanged(TrackId trackId, ChainScope scope, int ownerId, int macroIndex,
                                   float value) {
        juce::ignoreUnused(trackId, scope, ownerId, macroIndex, value);
    }

    // Called when a single modifier parameter (rate, depth, etc.) is edited
    // by the user. Distinct from deviceModifiersChanged() which only carries
    // a TrackId and is used by the audio engine to resync the whole modifier
    // list. This carries enough scope info to address the exact parameter
    // for automation recording.
    virtual void modParameterChanged(TrackId trackId, const ChainNodePath& devicePath, ModId modId,
                                     int paramIndex, float value) {
        juce::ignoreUnused(trackId, devicePath, modId, paramIndex, value);
    }
};

/**
 * @brief Where a restored track belongs: its place in the project's track
 * order, and its place among its parent group's children when it has one.
 *
 * A track belongs to two orders and a restore has to put it back in both. Either
 * index left unset means the end of that order (#2229).
 */
struct TrackRestorePosition {
    int trackIndex = -1;
    int siblingIndex = -1;
};

/** @brief A track's place in the tree: its parent, its children in order and its output. */
struct TrackLayoutEntry {
    TrackId trackId = INVALID_TRACK_ID;
    TrackId parentId = INVALID_TRACK_ID;
    std::vector<TrackId> childIds;
    juce::String audioOutput;

    bool operator==(const TrackLayoutEntry&) const = default;
};

/**
 * @brief What a track deletion clears on the tracks that outlive it.
 *
 * `deleteTrack()` reaches outside the track it removes: it erases every send
 * aimed at it, clears the input of anything listening to it, and clears every
 * device and rack sidechained to it, the master track included. None of that
 * lives inside the deleted subtree, so an undo that restores only the subtree
 * gives back a project that has permanently lost them (#2229).
 */
struct ExternalTrackRouting {
    /// One surviving track's routing, whole rather than by difference: the
    /// deletion only ever removes from these, so putting the recorded state
    /// back is exact, order and send levels included.
    struct Routing {
        TrackId trackId = INVALID_TRACK_ID;
        std::vector<SendInfo> sends;
        juce::String audioInputDevice;
        juce::String midiInputDevice;
        juce::String midiOutputDevice;
        juce::String midiInputBeforeAudio;
    };

    /// One device or rack that was sidechained to a deleted track.
    struct Sidechain {
        ChainNodePath nodePath;
        SidechainConfig config;
    };

    std::vector<Routing> tracks;
    std::vector<Sidechain> sidechains;

    bool empty() const {
        return tracks.empty() && sidechains.empty();
    }
};

/**
 * @brief Singleton manager for all tracks in the project
 *
 * Provides CRUD operations for tracks and notifies listeners of changes.
 */
class TrackManager : public daw::audio::DeviceIdAllocator, public daw::audio::DeviceTrackContext {
  public:
    static constexpr int MAX_SENDS_PER_TRACK = 8;

    static TrackManager& getInstance();

    // Prevent copying
    TrackManager(const TrackManager&) = delete;
    TrackManager& operator=(const TrackManager&) = delete;

    // Allocate an FX-section DeviceId (used by DrumGrid for per-pad chain plugins).
    // Each returns the kind's INVALID id when its ranges are spent.
    DeviceId allocateDeviceId() override {
        return ids_.fxDevices.take();
    }
    RackId allocateRackId() {
        return ids_.racks.take();
    }
    ChainId allocateChainId() {
        return ids_.chains.take();
    }
    // Ensure restored DrumGrid pad/plugin IDs do not collide with FX-section IDs.
    void ensureDeviceIdAbove(DeviceId id) override {
        ids_.fxDevices.note(id);
    }
    void ensurePostFxDeviceIdAbove(DeviceId id) {
        ids_.postFxDevices.note(id);
    }
    void ensureMixerAnalysisDeviceIdAbove(DeviceId id) {
        ids_.mixerAnalysisDevices.note(id);
    }

    /// The allocator for @p kind, or null for a kind another manager owns.
    IdAllocator* idAllocator(IdKind kind);
    /// Notes every id in the project, so a range just added skips the ones in use.
    void noteIdsInUse();

    // Track ids index fixed per-track arrays, so every one stays below this.
    static constexpr int kMaxBusTracks = 512;

    /**
     * @brief Set the audio engine reference for routing operations
     * Should be called once during app initialization
     */
    void setAudioEngine(AudioEngine* audioEngine);

    /**
     * @brief Shutdown and clear all resources
     * Call during app shutdown to prevent static cleanup issues
     */
    void shutdown() {
        tracks_.clear();  // Clear JUCE::String objects before JUCE cleanup
        listeners_.clear();
        setAudioEngine(nullptr);
    }

    /**
     * @brief Get the audio engine reference
     * @return Pointer to audio engine, or nullptr if not set
     */
    AudioEngine* getAudioEngine() const {
        return audioEngine_;
    }

    /**
     * @brief Extract DeviceInfo from a dropped plugin DynamicObject.
     *
     * Parses the standard plugin properties (name, manufacturer, uniqueId,
     * format, isInstrument, fileOrIdentifier) into a DeviceInfo struct.
     */
    static DeviceInfo deviceInfoFromPluginObject(const juce::DynamicObject& pluginObj);

    /**
     * @brief Create a new track from a dropped plugin DynamicObject.
     *
     * Extracts DeviceInfo, creates an Instrument or Audio track named after the
     * plugin, adds the device, and selects the new track.
     *
     * @return The new track ID, or INVALID_TRACK_ID on failure.
     */
    static TrackId createTrackWithPlugin(const juce::DynamicObject& pluginObj);

    // Track operations
    /// @p id, when given, is the new track's id; INVALID_TRACK_ID comes back if it is taken.
    TrackId createTrack(const juce::String& name = "", TrackType type = TrackType::Media,
                        TrackId id = INVALID_TRACK_ID);
    TrackId createGroupTrack(const juce::String& name = "", TrackId id = INVALID_TRACK_ID);

    /**
     * Materialise a saved track-chain preset as a new media track. All runtime
     * ids and links are re-keyed into the current project before publication.
     */
    TrackId createTrackFromPreset(TrackInfo presetTrack, const juce::String& name);

    // Chord track is a strict singleton (TrackType::Chord). It lives in the
    // normal track list so it gets clip hosting / arrangement rendering for
    // free, but it is monitor-only: its instrument voices chord previews and it
    // is excluded from the render/bounce graph. ensureChordTrack() creates it on
    // first use (idempotent) and returns its id; getChordTrackId() returns the
    // existing one or INVALID_TRACK_ID.
    TrackId ensureChordTrack();
    TrackId getChordTrackId() const;
    bool hasChordTrack() const {
        return getChordTrackId() != INVALID_TRACK_ID;
    }
    TrackId groupTracks(const std::vector<TrackId>& trackIds, const juce::String& name = "Group");
    std::vector<TrackId> ungroupTrack(TrackId groupId);
    void deleteTrack(TrackId trackId);
    /**
     * Duplicate a track. When `includeDevices` is false, the new track is
     * created empty (no plugins / racks / chain elements), giving a clean
     * slate for workflows that want content-only duplication.
     */
    /// Rewrites a path on the source track to the duplicate's track, device, rack and chain ids.
    using DuplicatePathRemap = std::function<void(ChainNodePath&)>;
    TrackId duplicateTrack(TrackId trackId, bool includeDevices = true,
                           DuplicatePathRemap* remapPath = nullptr);
    /// Put a track back. Both orders matter: a track deleted from the middle of
    /// a project and restored at the end has moved, and a child restored at the
    /// end of its group's `childIds` has changed the group's order even when its
    /// place in the project is right (#2229).
    void restoreTrack(const TrackInfo& trackInfo, TrackRestorePosition position = {});

    /// Where @p trackId stands now, so a later restore can put it back there.
    TrackRestorePosition restorePositionOf(TrackId trackId) const;

    /// Everything outside @p trackIds that deleting all of them would clear.
    ///
    /// Asked before the deletion, so undo can put back what the cleanup swept
    /// up. Only tracks that actually route into the doomed set are recorded.
    ExternalTrackRouting externalRoutingInto(const std::vector<TrackId>& trackIds) const;

    /// Put back what @p routing recorded.
    void restoreExternalRouting(const ExternalTrackRouting& routing);
    void moveTrack(TrackId trackId, int newIndex);

    /// Every track's place, in project order (#3540).
    std::vector<TrackLayoutEntry> getLayout() const;
    /// Put the tracks in @p layout's order and places; false, changing nothing, unless it
    /// names every track once.
    bool applyLayout(const std::vector<TrackLayoutEntry>& layout);

    // Hierarchy operations
    void addTrackToGroup(TrackId trackId, TrackId groupId);
    void removeTrackFromGroup(TrackId trackId);
    // Reorder a track within its parent group's child list (the display order
    // for group children comes from childIds, not the flat track order, so this
    // is what moves a child up/down inside a group). Inserts childId just before
    // beforeChildId; pass INVALID_TRACK_ID to move it to the end of the group.
    void moveChildWithinGroup(TrackId childId, TrackId beforeChildId);
    // Move a track to a 1-based position among its siblings (its parent group's
    // children, or the top-level tracks). Hierarchy-aware: a grouped track
    // reorders within its group; a top-level track (incl. a group header)
    // reorders among top-level tracks, its own children following via the tree.
    // Position is clamped to the sibling range.
    void moveTrackToPosition(TrackId trackId, int oneBasedPosition);
    // 1-based position of a track among its siblings (0 if not found).
    int getTrackSiblingPosition(TrackId trackId) const;
    TrackId createTrackInGroup(TrackId groupId, const juce::String& name = "",
                               TrackType type = TrackType::Media);
    std::vector<TrackId> getChildTracks(TrackId groupId) const;
    std::vector<TrackId> getTopLevelTracks() const;
    std::vector<TrackId> getAllDescendants(TrackId trackId) const;
    // True if routing sourceTrackId's output into destTrackId would create a
    // cycle: the two are one track, or destTrackId is already upstream of
    // sourceTrackId through a track input or a MIDI Out to a track.
    bool wouldCreateInputRoutingCycle(TrackId destTrackId, TrackId sourceTrackId) const;

    /// @p trackId and every track it reaches through track inputs and MIDI Outs: none of them
    /// can feed it without a cycle. One walk, for a menu that would otherwise ask per track.
    std::set<TrackId> tracksFedBy(TrackId trackId) const;

    /// @p trackId and every track that reaches it: it can feed none of them without a cycle.
    std::set<TrackId> tracksFeeding(TrackId trackId) const;

    /**
     * @brief Preview a MIDI note on a track (for keyboard audition)
     * @param trackId Track to send note to
     * @param noteNumber MIDI note number (0-127)
     * @param velocity Velocity (0-127)
     * @param isNoteOn True for note-on, false for note-off
     * @param rackChannel Channel of the track's multichannel rack it plays, 0 for the live one
     */
    void previewNote(TrackId trackId, int noteNumber, int velocity, bool isNoteOn,
                     int rackChannel = 0);

    // ========================================================================
    // ========================================================================
    // Structural re-keying (#2221)
    // ========================================================================

    /// Whether @p request may be carried out, and why not when it may not.
    ///
    /// The one placement question. Move, paste, wrap, unwrap and duplication all
    /// ask it, and used to answer it with their own subset of the rules: the
    /// move path checked four, wrap checked one, insert checked none. Every rule
    /// examines the complete subtree and is independent of whether the
    /// destination is a track's own list, a rack chain or a pad chain (#2221).
    ///
    /// Asked before anything is mutated. A refused operation leaves the model
    /// as it was and notifies nothing.
    PlacementRefusal checkPlacement(const PlacementRequest& request) const;

    /**
     * @brief Whether @p device, picked or dropped from the browser, may be added at @p chainPath.
     *
     * A rack device is judged by the rack it stands for, which loads its preset.
     */
    PlacementRefusal checkNewDevice(const ChainNodePath& chainPath, const DeviceInfo& device) const;

    /**
     * @brief Whether a device of this kind may stand in @p chainPath, once at most in the
     *        master's post-FX for one that corrects the master's output (#3831).
     *
     * @p replacing is the post-FX device it takes the place of, if any.
     */
    PlacementRefusal checkMasterOutputDevice(const ChainNodePath& chainPath,
                                             const juce::String& pluginId,
                                             DeviceId replacing = INVALID_DEVICE_ID) const;

    /// Give every device, rack and chain in @p elements a fresh id, recording
    /// what moved where in @p remap.
    ///
    /// The one recursive re-key. Duplication, preset import, rack presets and
    /// chain presets each grew their own, and they drifted: two of the four did
    /// not descend into a device's pads, so a preset carrying a Drum Grid
    /// brought the preset's pad DeviceIds into a live project, and only one of
    /// the four recorded the synthetic pad rack id so a link naming it could be
    /// followed. Anything with the same job calls this instead of writing a
    /// fifth (#2221).
    ///
    /// Ids only. Links inside the subtree are followed afterwards from @p remap,
    /// because who owns them differs by caller.
    void reassignChainElementIds(std::vector<ChainElement>& elements, ChainIdRemap& remap);

    // Multi-output management
    //
    // A pair's child track is owned by the child track: `TrackInfo::multiOutLink`
    // names the source track, the source device and the pair, and it is the only
    // record of the assignment. The device's `MultiOutOutputPair` carries the
    // pair's declarative description and nothing about where it goes, so a
    // device copied by duplication, preset import or paste cannot inherit the
    // original's child tracks (#2220).
    // ========================================================================

    /// The child track pair @p pairIndex of @p deviceId drives, or
    /// INVALID_TRACK_ID when it drives none.
    TrackId multiOutChildTrack(TrackId parentTrackId, DeviceId deviceId, int pairIndex) const;

    /// Whether that pair drives a child track. Derived, never stored.
    bool multiOutPairIsActive(TrackId parentTrackId, DeviceId deviceId, int pairIndex) const {
        return multiOutChildTrack(parentTrackId, deviceId, pairIndex) != INVALID_TRACK_ID;
    }

    TrackId activateMultiOutPair(TrackId parentTrackId, DeviceId deviceId, int pairIndex);
    void deactivateMultiOutPair(TrackId parentTrackId, DeviceId deviceId, int pairIndex);
    void deactivateAllMultiOutPairs(TrackId parentTrackId, DeviceId deviceId);

    // Access
    const std::vector<TrackInfo>& getTracks() const {
        return tracks_;
    }
    template <typename Fn> void forEachTrackIncludingMaster(Fn&& fn) {
        for (auto& track : tracks_)
            fn(track);
        fn(masterTrack_);
    }
    template <typename Fn> void forEachTrackIncludingMaster(Fn&& fn) const {
        for (const auto& track : tracks_)
            fn(track);
        fn(masterTrack_);
    }
    TrackInfo* getTrack(TrackId trackId);
    const TrackInfo* getTrack(TrackId trackId) const;
    int getTrackIndex(TrackId trackId) const;
    int getNumTracks() const {
        return static_cast<int>(tracks_.size());
    }

    // Track property setters (notify listeners)
    void setTrackName(TrackId trackId, const juce::String& name);
    void setTrackColour(TrackId trackId, juce::Colour colour);
    void setTrackRole(TrackId trackId, TrackRole role);
    void setTrackVolume(TrackId trackId, float volume, bool fromAutomation = false);
    void setTrackPan(TrackId trackId, float pan, bool fromAutomation = false);
    void setTrackMuted(TrackId trackId, bool muted);
    void setTrackSoloed(TrackId trackId, bool soloed);
    void setTrackRecordArmed(TrackId trackId, bool armed);
    void setTrackInputMonitor(TrackId trackId, InputMonitorMode mode);
    void setTrackFrozen(TrackId trackId, bool frozen);

    /** @brief Whether @p trackId's chain is out of play: it is frozen, or routes into a track
        that is (#2067). */
    bool isChainFrozen(TrackId trackId) const;

    /** @brief Whether the track renders: switched on, and holding no device this build does not
        register (#3101). */
    bool isTrackEnabled(TrackId trackId) const;
    /** @brief Switch a track on or off. Switching on is refused, returning false, while the track
        holds a device this build does not register. */
    bool setTrackEnabled(TrackId trackId, bool enabled);
    /// The names of the devices on @p trackId this build does not register, in chain order.
    juce::StringArray getUnavailableDeviceNames(TrackId trackId) const;

    void setTrackPlaybackMode(TrackId trackId, TrackPlaybackMode mode);
    void setAllTracksPlaybackMode(TrackPlaybackMode mode);
    bool isAnyTrackInSessionMode() const;
    void setTrackMixerChannelWidth(TrackId trackId, int width);
    void setTrackMixerFaderTopInset(TrackId trackId, int inset);
    /** @brief Sets what the track's MIDI clips choose articulations from (#3885). */
    void setTrackArticulations(TrackId trackId, const ArticulationSet& set, DeviceId device,
                               RackId rack = INVALID_RACK_ID, bool modulators = false);

    // Track routing setters (notify listeners and forward to bridges)
    void setTrackMidiInput(TrackId trackId, const juce::String& deviceId);
    // A hardware port, "track:<id>" to send to another track, or empty. One choice
    // per track, but any number of tracks may send to one (#2209). Rejects an
    // unknown or aux destination and a cycle without changing anything.
    void setTrackMidiOutput(TrackId trackId, const juce::String& deviceId);
    // "MIDI To track": setTrackMidiOutput(source, "track:<dest>").
    void routeMidiOutputToTrack(TrackId sourceTrackId, TrackId destTrackId);
    // 1-16, or 0: any channel in, the channel as it was out (#2209).
    void setTrackMidiInputChannel(TrackId trackId, int channel);
    void setTrackMidiOutputChannel(TrackId trackId, int channel);
    void setTrackAudioInput(TrackId trackId, const juce::String& deviceId);
    void setTrackAudioOutput(TrackId trackId, const juce::String& routing);

    /** Replace several tracks' routing after resolving every target up front. */
    bool applyTrackRoutingStates(const std::vector<TrackRoutingState>& states);

    // Send management (track → any track)
    void addSend(TrackId sourceTrackId, TrackId destTrackId);
    void removeSend(TrackId sourceTrackId, int busIndex);
    void setSendLevel(TrackId sourceTrackId, int busIndex, float level,
                      bool fromAutomation = false);
    /** Atomically replace one track's preflighted sends, resolving destination buses on commit. */
    bool applyTrackSends(TrackId sourceTrackId, std::vector<SendInfo>& sends);

    // View settings
    void setTrackVisible(TrackId trackId, ViewMode mode, bool visible);
    void setTrackLocked(TrackId trackId, ViewMode mode, bool locked);
    void setTrackCollapsed(TrackId trackId, bool collapsed);
    void setTrackHeight(TrackId trackId, ViewMode mode, int height);

    // Signal chain management (unified list of devices and racks)
    const std::vector<ChainElement>& getChainElements(TrackId trackId) const;
    void moveNode(TrackId trackId, int fromIndex, int toIndex);

    /// Effect inserts on a track, in order, as display strings (e.g. "Pro-Q 3",
    /// "1176 (bypassed)"), recursing racks and skipping instrument / MIDI /
    /// analysis devices. Empty = no processing yet. Used as the mixing agent's
    /// raw-vs-worked signal (#886).
    std::vector<std::string> getChainSummary(TrackId trackId) const;
    /// The role a mix measurement shows: the stored one, else whether the track plays MIDI.
    std::string getMixRole(TrackId trackId) const;

    /// Routing owned by an External Instrument insert on a track. When such a
    /// device is present it owns the track's MIDI send and audio return, so the
    /// track-level MIDI-out / audio-in selectors are shown read-only and mirror
    /// these values (the live insert's outputDevice / inputDevice). `present` is
    /// false when there's no External Instrument on the track. Inserts are not
    /// rack-hostable, so only the top-level chain is checked.
    struct ExternalInstrumentRouting {
        bool present = false;
        juce::String midiOut;      // insert send (MIDI output device name)
        juce::String audioReturn;  // insert return (audio input device name)
    };
    ExternalInstrumentRouting getExternalInstrumentRouting(TrackId trackId) const;

    // Post-fader FX chain (flat device list; never racks or instruments).
    // Getting/removing a post-fx device goes through the path-based APIs
    // (getDeviceInChainByPath / removeDeviceFromChainByPath with a
    // ChainNodePath::postFxDevice path, both already post-fx aware); these
    // add/reorder helpers complete the surface.
    const std::vector<PostFxChainElement>& getPostFxChainElements(TrackId trackId) const;
    DeviceId addDeviceToPostFx(TrackId trackId, const DeviceInfo& device);
    DeviceId addDeviceToPostFx(TrackId trackId, const DeviceInfo& device, int insertIndex);
    void movePostFxDevice(TrackId trackId, int fromIndex, int toIndex);
    // First post-fx device on the track with this pluginId, or INVALID_DEVICE_ID.
    // Drives the analysis-device header toggles: analysis devices (oscilloscope /
    // spectrum) are unique per kind in post-fx, so add* rejects a second one.
    DeviceId findPostFxDevice(TrackId trackId, const juce::String& pluginId) const;

    // Mixer-analysis section: rail-managed Oscilloscope / Spectrum instances
    // separate from post-FX. Same shape as post-FX, but driven by the mixer
    // rail toggle (not user content) and skipped at project save.
    const std::vector<PostFxChainElement>& getMixerAnalysisElements(TrackId trackId) const;
    DeviceId addDeviceToMixerAnalysis(TrackId trackId, const DeviceInfo& device);
    DeviceId findMixerAnalysisDevice(TrackId trackId, const juce::String& pluginId) const;

    // Device management on track. Every device add takes a rack device (isRackDevice) as the rack
    // it stands for and returns INVALID_DEVICE_ID for it, since no device was made (#3417).
    DeviceId addDeviceToTrack(TrackId trackId, const DeviceInfo& device);
    DeviceId addDeviceToTrack(TrackId trackId, const DeviceInfo& device, int insertIndex);
    /// Inserts the rack @p rackDevice stands for into @p chainPath at @p insertIndex, clamped.
    RackId addRackDevice(const ChainNodePath& chainPath, const DeviceInfo& rackDevice,
                         int insertIndex);
    void removeDeviceFromTrack(TrackId trackId, DeviceId deviceId);
    void setDeviceBypassed(TrackId trackId, DeviceId deviceId, bool bypassed);
    // Path-based variant — preferred for new code; sections will become
    // id-scoped, at which point the bare-id version goes away.
    void setDeviceBypassedByPath(const ChainNodePath& devicePath, bool bypassed);
    void setDeviceDeltaSoloByPath(const ChainNodePath& devicePath, bool deltaSolo);
    DeviceInfo* getDevice(TrackId trackId, DeviceId deviceId);

    // Drum-kit row metadata lives on the device instance — it's a physical
    // property of the plugin (note N triggers a specific sound), not of any
    // individual clip. The drum grid reads from these on every clip routed
    // through this device.
    //
    // Each mutator finds the device, updates DeviceInfo::kitRows, and fires
    // devicePropertyChanged. Empty label/role on a row removes that row.
    void setDeviceKitRowLabel(TrackId trackId, DeviceId deviceId, int noteNumber,
                              const juce::String& label);
    void setDeviceKitRowRole(TrackId trackId, DeviceId deviceId, int noteNumber,
                             const juce::String& role);
    void clearDeviceKitRow(TrackId trackId, DeviceId deviceId, int noteNumber);
    void setDeviceKitRows(TrackId trackId, DeviceId deviceId, const std::vector<KitRow>& rows);

    // First instrument plugin on `trackId`, walking into racks. Returns nullptr
    // if the track has none. Used by the drum grid and the drummer agent to
    // find which device owns the kit.
    const DeviceInfo* getPrimaryInstrument(TrackId trackId) const;
    DeviceInfo* getPrimaryInstrument(TrackId trackId);

    // Stamp the user-global default kit onto a freshly-added instrument
    // instance when the caller hasn't provided rows. Public-but-internal —
    // every addDevice* path on TrackManager calls this so new instances start
    // with the right mapping. Project deserialization doesn't go through
    // addDevice* and isn't affected.
    static void stampDefaultKitIfMissing(DeviceInfo& dev);

    // Seed a fresh Sidechain device (issue #1591) with its bundled curve
    // modulator: an LFO with a one-shot duck curve, MIDI-triggered, linked to
    // the device's own gain param at full negative depth. Needs the device's
    // final ChainNodePath for the link target, so it runs at the add sites
    // (after prepareNewDevice assigns the id), not inside prepareNewDevice.
    // No-op for other devices or when mods already exist (duplication keeps
    // the user's curve). Deserialized projects never pass through here.
    static void seedGainEnvelopeModIfMissing(DeviceInfo& dev, const ChainNodePath& devicePath);

    /**
     * @brief Give a device added fresh its plugin's default preset (#3311).
     *
     * @p source is what the caller handed in: one carrying state, a preset name
     * or pads is a copy or a preset and keeps what it has. Runs at the add sites
     * because the default's own links need @p devicePath.
     */
    void adoptDefaultPresetIfFresh(const DeviceInfo& source, DeviceInfo& dev,
                                   const ChainNodePath& devicePath);

    // Common prep for the FX-chain and rack-chain add paths: assign a fresh
    // FX-section DeviceId, re-key and retarget its pads, stamp the
    // default kit, and tag analysis devices. Returns the prepared copy; callers
    // insert it into @p trackId, then fire notifyDeviceAdded. Centralised so
    // these steps can't drift per call site. Post-fx and mixer-analysis keep
    // their own ID spaces and so do their own prep.
    //
    // The track is taken because a pad path is rooted at one: a link inside a
    // Drum Grid's pads names the track the grid is on, and the copy is about to
    // be on a different one.
    DeviceInfo prepareNewDevice(TrackId trackId, const DeviceInfo& device);

    // Re-derive a pad-per-chain device's rack id and re-key its pad devices,
    // for a copy that arrived carrying the ids of the device it came from.
    // Both ids are DeviceIds in disguise, so a copy that kept them would key
    // the original's ops (#2207). A pad's contents are chain elements like any
    // other, nested racks included, so the whole subtree is re-keyed rather
    // than the direct pad devices alone. `remap` collects the old-to-new ids so
    // the caller can follow the paths that named them.
    void rekeyPads(DeviceInfo& device, ChainIdRemap& remap);

    // The pad chain answering to a pad, mutable. Private because a pad property
    // is set through the setters above, which notify.
    ChainInfo* mutablePad(const ChainNodePath& gridPath, int padIndex);

    // ========================================================================
    // Pad-per-chain devices (#2207)
    //
    // A Drum Grid's pads are a rack the device owns, so a pad is an ordinary
    // chain: `padChainPath()` addresses one, and adding, removing, reordering,
    // muting, soloing and fading a pad go through the same calls a rack chain
    // does. Only what is particular to a pad lives here.
    // ========================================================================

    /// The path addressing one of @p gridPath's pad chains.
    static ChainNodePath padChainPath(const ChainNodePath& gridPath, ChainId padChainId);

    /// The pads @p gridPath's device owns, or null when it has none.
    RackInfo* getPads(const ChainNodePath& gridPath);
    const RackInfo* getPads(const ChainNodePath& gridPath) const;

    /// The first pad device on @p trackId, or null.
    const DeviceInfo* findPadDevice(TrackId trackId) const;

    /// The first pad device @p devicePath's signal reaches after it, or null.
    const DeviceInfo* findPadDeviceDownstreamOf(const ChainNodePath& devicePath) const;

    /// The pad device @p devicePath names, or null when it names none.
    ///
    /// `getDeviceInChainByPath()` falls back to this, so a pad path resolves
    /// through the generic lookup like any other device path (#2211).
    DeviceInfo* getDeviceInPadByPath(const ChainNodePath& devicePath);

    /// The pad chain @p chainPath names, or null when it names none.
    ///
    /// `getChainByPath()` dispatches to this for a pad-owned address, so a pad
    /// chain is looked up through the generic call like any other chain (#2219).
    ChainInfo* getChainInPadByPath(const ChainNodePath& chainPath);

    /// The rack a pad-owned @p rackPath names, or null when it names none.
    ///
    /// `getRackByPath()` dispatches to this for a pad-owned address, the way
    /// `getChainByPath()` already dispatched chains. The rack walk cannot
    /// answer one: a `PadRack` step carries the owning grid's DeviceId and the
    /// rack it names is `DeviceInfo::pads`, which is not a chain element. Until
    /// this existed every path-based rack call failed silently inside a pad, so
    /// wrapping a device there made a rack whose chain could not be found
    /// again and the wrap could not be undone (#2229).
    RackInfo* getRackInPadByPath(const ChainNodePath& rackPath);

    /// Replace those pads wholesale. Undo's counterpart to every pad edit
    /// below, which is why it lives with them rather than on the command
    /// (`EditPadsCommand`, #2211).
    void setPads(const ChainNodePath& gridPath, const PadRack& pads);

    /// The pad chain answering to pad @p padIndex, or null.
    const ChainInfo* getPad(const ChainNodePath& gridPath, int padIndex) const;

    /// The note the pad holding @p path sends its devices; kPadRootNote outside a pad (#3432).
    int padRootNoteAt(const ChainNodePath& path) const;

    /// The pad carrying @p padChainId, or null.
    ChainInfo* getPadChain(const ChainNodePath& gridPath, ChainId padChainId);

    /// Add @p device to a pad's chain, at @p insertIndex (-1 appends).
    DeviceId addDeviceToPad(const ChainNodePath& gridPath, ChainId padChainId,
                            const DeviceInfo& device, int insertIndex = -1);

    /// Take a device off a pad's chain.
    void removeDeviceFromPad(const ChainNodePath& gridPath, ChainId padChainId, DeviceId deviceId);

    /// Reorder a pad's chain.
    void moveDeviceInPad(const ChainNodePath& gridPath, ChainId padChainId, int fromIndex,
                         int toIndex);

    /// Power a device on a pad's chain off or on.
    void setPadDeviceBypassed(const ChainNodePath& gridPath, ChainId padChainId, DeviceId deviceId,
                              bool bypassed);

    /// Set the gain of a device on a pad's chain, in dB.
    void setPadDeviceGainDb(const ChainNodePath& gridPath, ChainId padChainId, DeviceId deviceId,
                            float gainDb);

    /// A pad's fader (dB), pan and switches: its channel's once it has one.
    void setPadVolume(const ChainNodePath& gridPath, int padIndex, float volume);
    void setPadPan(const ChainNodePath& gridPath, int padIndex, float pan);
    void setPadMuted(const ChainNodePath& gridPath, int padIndex, bool muted);
    void setPadSolo(const ChainNodePath& gridPath, int padIndex, bool solo);
    void setPadBypassed(const ChainNodePath& gridPath, int padIndex, bool bypassed);
    /// 0 for none, or 1 to ChainInfo::kMaxChokeGroup (#3534).
    void setPadChokeGroup(const ChainNodePath& gridPath, int padIndex, int group);

    /// The mixer channel pad @p padIndex plays through, or null while it holds
    /// nothing (#3010). Its fader, pan and switches are the pad's.
    const TrackInfo* getPadChannel(const ChainNodePath& gridPath, int padIndex) const;

    /// The pad chain a pad channel shows as its own, or an invalid path for any
    /// other track: a pad channel has no insert chain of its own (#3144).
    ChainNodePath getPadChannelChainPath(TrackId trackId) const;

    /// Give every pad that holds a device its channel and take the rest away
    /// (`pad_channels::sync()`). Runs on every structural notification.
    void syncPadChannels();

    /// Whether @p padIndex's chain could take this range: inside the grid's own
    /// notes, and clear of every other pad chain's. Asked before the edit so a
    /// refused range does not become an undo step that changed nothing.
    bool padNoteRangeIsFree(const ChainNodePath& gridPath, int padIndex, int lowNote,
                            int highNote) const;

    /// The notes a pad answers to, and the one its sampler is rooted on.
    ///
    /// A pad is keyed by pitch, so this is the one pad property with no rack
    /// equivalent: a plain chain answers to everything.
    ///
    /// Refused, and false, when the range would reach a note another pad chain
    /// already answers to. A note has one owner: the grid plays every chain
    /// whose range covers an incoming note, and the rows, the faders and the
    /// switches all address a pad by finding the chain covering its note, so a
    /// second claimant would leave a row editing a chain other than the one it
    /// shows (#2211).
    bool setPadNoteRange(const ChainNodePath& gridPath, int padIndex, int lowNote, int highNote,
                         int rootNote);

    /// Take a pad chain off the grid by id, whatever range it answers to.
    ///
    /// `clearPad()` is the pad's own delete and leaves a chain shared with
    /// neighbouring pads alone. This is the chain's: a row stands for a chain,
    /// so its delete has to be able to remove one that answers to more than a
    /// single note.
    void removePadChain(const ChainNodePath& gridPath, ChainId padChainId);

    /// The pad chain answering to pad @p padIndex, made if it is not there yet.
    /// INVALID_CHAIN_ID when the device does not keep its chains as pads.
    ChainId ensurePad(const ChainNodePath& gridPath, int padIndex);

    /// Put @p device on pad @p padIndex on its own, replacing whatever it held.
    DeviceId setPadDevice(const ChainNodePath& gridPath, int padIndex, const DeviceInfo& device);

    /// Name pad @p padIndex, and so its mixer channel. Empty, or its default name, unnames it.
    void setPadName(const ChainNodePath& gridPath, int padIndex, const juce::String& name);

    /// Take pad @p padIndex off the grid. A chain shared with neighbouring pads
    /// is left alone: it is their sound too.
    void clearPad(const ChainNodePath& gridPath, int padIndex);

    /// Trade what two pads answer to, so a sound moves between them.
    void swapPads(const ChainNodePath& gridPath, int padA, int padB);

    /// Put a copy of pad @p fromPad's sound on pad @p toPad, replacing what it held: its devices
    /// under new ids, its name, root, choke group, note delay and mix. False when there is
    /// nothing to copy, or @p toPad shares its chain with neighbouring pads.
    bool copyPad(const ChainNodePath& gridPath, int fromPad, int toPad);

    // Wrap a device in a new rack (device moves into the rack's first chain)
    RackId wrapDeviceInRack(TrackId trackId, DeviceId deviceId,
                            const juce::String& rackName = "Rack");
    RackId wrapDeviceInRackByPath(const ChainNodePath& devicePath,
                                  const juce::String& rackName = "Rack");

    // Rack management on track
    RackId addRackToTrack(TrackId trackId, const juce::String& name = "Rack");
    /// A rack whose chains are frequency bands: low, mid and high to start with.
    RackId addMultibandRackToTrack(TrackId trackId, const juce::String& name = "Multiband Rack");
    /// Moves or re-slopes one crossover, kept between its neighbours.
    void setRackCrossover(const ChainNodePath& rackPath, int index, Crossover crossover);
    /// Replaces every crossover at once; the count must match the bands.
    void setRackCrossovers(const ChainNodePath& rackPath, std::vector<Crossover> crossovers);
    /// Splits band @p band at its centre; the upper half becomes a new, empty band.
    ChainId splitRackBand(const ChainNodePath& rackPath, int band);
    void removeRackFromTrack(TrackId trackId, RackId rackId);
    RackInfo* getRack(TrackId trackId, RackId rackId);
    const RackInfo* getRack(TrackId trackId, RackId rackId) const;
    void setRackBypassed(TrackId trackId, RackId rackId, bool bypassed);
    void setRackBypassedByPath(const ChainNodePath& rackPath, bool bypassed);
    void setRackDeltaSoloByPath(const ChainNodePath& rackPath, bool deltaSolo);
    void setRackExpanded(TrackId trackId, RackId rackId, bool expanded);

    /// Rack at any depth; nullptr unless the path's last step is a Rack (#2057).
    RackInfo* getRackByPath(const ChainNodePath& rackPath);
    const RackInfo* getRackByPath(const ChainNodePath& rackPath) const;

    // Chain management (within racks) - works for nested racks via path
    ChainId addChainToRack(const ChainNodePath& rackPath, const juce::String& name = {});
    void removeChainFromRack(TrackId trackId, RackId rackId, ChainId chainId);
    void removeChainByPath(const ChainNodePath& chainPath);  // Path-based removal for nested chains
    /// Put @p chain back into the rack at @p rackPath, at @p index, under the id
    /// it already carries.
    ///
    /// `addChainToRack()` appends and stamps a fresh ChainId, so it cannot undo
    /// a removal: the chain would come back last and under a different identity
    /// from the one every link, lane and alias naming it was made against, the
    /// same reason the device and rack removals restore ids rather than
    /// reallocate them (#2232).
    bool insertChainIntoRackByPath(const ChainNodePath& rackPath, ChainInfo chain, int index);
    ChainInfo* getChain(TrackId trackId, RackId rackId, ChainId chainId);
    const ChainInfo* getChain(TrackId trackId, RackId rackId, ChainId chainId) const;
    ChainInfo* getChainByPath(const ChainNodePath& chainPath);  // Nested-chain lookup
    const ChainInfo* getChainByPath(const ChainNodePath& chainPath) const;
    void setChainOutput(TrackId trackId, RackId rackId, ChainId chainId, int outputIndex);
    /** @brief Chain power: the state behind the chain header's power button.
        When off, every insert-chain device is gated off in the engine without
        touching the devices' own bypassed flags. */
    bool isChainEnabled(TrackId trackId) const;
    void setChainEnabled(TrackId trackId, bool enabled);

    /// Which side of the fader the whole post-FX stage sits on (#2087). One
    /// switch per chain; per-device placement is the v1 upgrade.
    void setPostFxPostFader(TrackId trackId, bool postFader);
    bool isPostFxPostFader(TrackId trackId) const;

    /** @brief A device's engine enablement: its own bypassed flag combined
        with the owning track's chain power (insert-chain devices only). */
    bool isDeviceEffectivelyEnabled(const ChainNodePath& devicePath,
                                    const DeviceInfo& device) const;

    void setChainMuted(TrackId trackId, RackId rackId, ChainId chainId, bool muted);
    void setChainBypassed(TrackId trackId, RackId rackId, ChainId chainId, bool bypassed);
    void setChainSolo(TrackId trackId, RackId rackId, ChainId chainId, bool solo);
    void setChainVolume(TrackId trackId, RackId rackId, ChainId chainId, float volume);
    void setChainPan(TrackId trackId, RackId rackId, ChainId chainId, float pan);
    void setChainName(TrackId trackId, RackId rackId, ChainId chainId, const juce::String& name);

    // Path-based chain setters (nesting-aware; used by multi-chain edit fan-out).
    void setChainMuted(const ChainNodePath& chainPath, bool muted);
    void setChainBypassed(const ChainNodePath& chainPath, bool bypassed);
    void setChainSolo(const ChainNodePath& chainPath, bool solo);
    void setChainVolume(const ChainNodePath& chainPath, float volume);
    void setChainPan(const ChainNodePath& chainPath, float pan);
    // These two completed the set (#1993). Every other chain setter already had
    // a path form; without them the facade could reach a nested chain's mute and
    // volume but not its name or output, which is not a line anyone would have
    // drawn on purpose. The triple-based forms above now delegate here, so there
    // is one body rather than two that can drift.
    void setChainOutput(const ChainNodePath& chainPath, int outputIndex);
    void setChainName(const ChainNodePath& chainPath, const juce::String& name);
    void setChainExpanded(TrackId trackId, RackId rackId, ChainId chainId, bool expanded);
    void setRackVolume(TrackId trackId, RackId rackId, float volume);
    void setRackVolume(const ChainNodePath& rackPath, float volume);
    /// The rack's chain selector, clamped to 0-127 (#1808).
    void setRackChainSelector(const ChainNodePath& rackPath, float value);
    /// How a rack's variations take turns, whether a repeated note cuts the one before it, and
    /// whether keys pick them instead, from @p firstKey up (#3915, #3918).
    void setRackVariationOrder(const ChainNodePath& rackPath, VariationOrder order);
    void setRackCutRepeats(const ChainNodePath& rackPath, bool cutRepeats);
    void setRackVariationKeys(const ChainNodePath& rackPath, bool on, int firstKey);
    /// Makes each chain of a track's rack a channel with its own notes, or a plain chain again
    /// (#3938). False where the rack cannot be one (canBeMultichannel).
    bool setRackMultichannel(const ChainNodePath& rackPath, bool multichannel);
    /// The channel of a multichannel rack that live MIDI plays, or its own MIDI channel's.
    void setRackLiveChannel(const ChainNodePath& rackPath, int channel);
    void setRackLiveByMidiChannel(const ChainNodePath& rackPath, bool byMidiChannel);
    /// A chain's ARGB colour, or 0 for its channel number's.
    void setChainColour(const ChainNodePath& chainPath, std::uint32_t colour);
    /// The variation a chain plays in, or 0 to play on every hit.
    void setChainVariation(const ChainNodePath& chainPath, int variation);
    /// A rack chain's key, velocity and selector zones, clamped (#1808).
    void setChainZones(const ChainNodePath& chainPath, const ChainZones& zones);
    /// A rack chain's note delay, clamped to its range (#3578).
    void setChainNoteDelay(const ChainNodePath& chainPath, const ChainNoteDelay& delay);

    // Device management within chains
    DeviceId addDeviceToChain(TrackId trackId, RackId rackId, ChainId chainId,
                              const DeviceInfo& device);
    DeviceId addDeviceToChainByPath(const ChainNodePath& chainPath, const DeviceInfo& device);
    DeviceId addDeviceToChainByPath(const ChainNodePath& chainPath, const DeviceInfo& device,
                                    int insertIndex);
    void removeDeviceFromChain(TrackId trackId, RackId rackId, ChainId chainId, DeviceId deviceId);
    void removeDeviceFromChainByPath(const ChainNodePath& devicePath);
    void moveDeviceInChain(TrackId trackId, RackId rackId, ChainId chainId, DeviceId deviceId,
                           int newIndex);
    void moveElementInChainByPath(const ChainNodePath& chainPath, int fromIndex, int toIndex);
    bool moveChainElement(const ChainNodePath& sourceElementPath,
                          const ChainNodePath& destinationChainPath, int insertIndex);
    std::vector<ChainElement> copyChainElements(const std::vector<ChainNodePath>& paths) const;
    bool insertChainElementsByPath(const ChainNodePath& destinationChainPath,
                                   std::vector<ChainElement> elements, int insertIndex,
                                   bool reassignIds = true);
    /// Put @p device back into the flat section @p devicePath addresses, at
    /// @p index, under the id it already carries.
    ///
    /// `addDeviceToPostFx()` and `addDeviceToMixerAnalysis()` stamp a fresh
    /// DeviceId and re-run the section's admission rules, so neither can undo a
    /// removal: the device would come back under an identity no existing link
    /// names. The chain tree has `insertChainElementsByPath(reassignIds=false)`
    /// for this; the flat sections had nothing (#2232).
    bool insertFlatSectionDeviceByPath(const ChainNodePath& devicePath, DeviceInfo device,
                                       int index);
    /**
     * Stage a fresh device beside @p devicePath in the same flat section.
     * Uniqueness checks ignore only the replaced device, allowing an atomic same-kind
     * replacement without first deleting the live device.
     */
    DeviceId stageFlatSectionReplacement(const ChainNodePath& devicePath, const DeviceInfo& device,
                                         int index);
    /// Wrap @p paths in a new rack.
    ///
    /// @p presetRackId and @p presetChainId let a redo reuse the ids its first
    /// run allocated. Re-deriving them would give the rack a different identity
    /// each time, so every link, automation lane and alias naming it would be
    /// orphaned by an undo followed by a redo -- the same reason the removal
    /// commands restore a device under the id it had (#2221).
    RackId wrapChainElementsInRack(const std::vector<ChainNodePath>& paths,
                                   const juce::String& rackName = "Rack",
                                   RackId presetRackId = INVALID_RACK_ID,
                                   ChainId presetChainId = INVALID_CHAIN_ID);
    int getChainElementIndex(const ChainNodePath& elementPath);
    DeviceInfo* getDeviceInChain(TrackId trackId, RackId rackId, ChainId chainId,
                                 DeviceId deviceId);
    DeviceInfo* getDeviceInChainByPath(const ChainNodePath& devicePath);
    const DeviceInfo* getDeviceInChainByPath(const ChainNodePath& devicePath) const;
    void setDeviceInChainBypassed(TrackId trackId, RackId rackId, ChainId chainId,
                                  DeviceId deviceId, bool bypassed);
    void setDeviceInChainBypassedByPath(const ChainNodePath& devicePath, bool bypassed);

    // "MIDI in thru" toggle for any MIDI-in/MIDI-out device (see DeviceInfo::midiInThru).
    void setDeviceInChainMidiInThruByPath(const ChainNodePath& devicePath, bool thru);

    // Sidechain configuration (device-level)
    void setSidechainSource(DeviceId targetDevice, TrackId sourceTrack, SidechainConfig::Type type);
    /// Which point on the source track the key is taken at (#2329).
    void setSidechainTapPoint(DeviceId targetDevice, ModTapPoint tapPoint);
    /// Trim on the key, applied on the edge feeding the device.
    void setSidechainGainDb(DeviceId targetDevice, float gainDb);
    /// Monitor the key in place of the device's own output.
    void setSidechainListen(DeviceId targetDevice, bool listen);
    void setSidechainHighPass(DeviceId targetDevice, bool enabled, float cutoffHz);
    void setSidechainLowPass(DeviceId targetDevice, bool enabled, float cutoffHz);
    /// The notes a MIDI source passes, inclusive.
    void setSidechainNoteRange(DeviceId targetDevice, int lowNote, int highNote);
    void clearSidechain(DeviceId targetDevice);

    /** Replace one device or rack sidechain by its unambiguous hierarchy path. */
    bool setSidechainConfigByPath(const ChainNodePath& ownerPath, const SidechainConfig& sidechain);

    // Sidechain configuration (rack-level)
    void setRackSidechainSource(const ChainNodePath& rackPath, TrackId sourceTrack,
                                SidechainConfig::Type type);
    void clearRackSidechain(const ChainNodePath& rackPath);

    // Device parameter setters (notify listeners for audio sync)
    void setDeviceGainDb(const ChainNodePath& devicePath, float gainDb);
    void setDeviceLevel(const ChainNodePath& devicePath, float level);  // 0-1 linear

    /**
     * @brief The path of the device @p deviceId names in @p segment.
     *
     * A DeviceId is section-local (#1899), so the id alone names up to three
     * devices and the segment is the half that makes it an identity. Fx
     * descends racks and pads; the two flat sections are one level deep.
     *
     * Invalid for a device that section does not hold.
     */
    ChainNodePath findDevicePath(DeviceId deviceId, ChainSegment segment) const;

    /// @overload The main FX tree, which is what an unqualified id has always
    /// meant here.
    ChainNodePath findDevicePath(DeviceId deviceId) const;

    // Update device parameters (called by AudioBridge when processor is created)
    void updateDeviceParameters(DeviceId deviceId, const std::vector<ParameterInfo>& params);
    // Path-based variant — preferred for new code.
    void updateDeviceParametersByPath(const ChainNodePath& devicePath,
                                      const std::vector<ParameterInfo>& params);
    void setDeviceVisibleParameters(const ChainNodePath& devicePath,
                                    const std::vector<int>& visibleParams);
    void setDeviceMiniMixerParameters(const ChainNodePath& devicePath,
                                      const std::vector<int>& miniParams);
    void setDeviceAiSoundDesignerParameters(const ChainNodePath& devicePath,
                                            const std::vector<int>& aiParams);
    void setDeviceAiSoundDesignerPrompt(const ChainNodePath& devicePath,
                                        const juce::String& prompt);
    void setDeviceVisibleParameters(DeviceId deviceId, const std::vector<int>& visibleParams);
    void setDeviceMiniMixerParameters(DeviceId deviceId, const std::vector<int>& miniParams);

    // Set a specific device parameter value in ParameterInfo model units,
    // not MAGDA-normalized automation/controller units.
    void setDeviceParameterValue(const ChainNodePath& devicePath, int paramIndex,
                                 ParameterModelValue value);
    void setDeviceParameterValue(const ChainNodePath& devicePath, int paramIndex, float value) {
        setDeviceParameterValue(devicePath, paramIndex, ParameterModelValue{value});
    }

    /**
     * @brief Set the parameter @p described names, in model units.
     *
     * For a hosted plugin's ordinary parameter the model holds no value and
     * this is a command to the plugin, converted to a position through
     * @p described's own range
     * (docs/specs/hosted-plugin-parameter-control.md). @p described is the
     * caller's, which is what saves the engine being asked to enumerate the
     * plugin again on every step of a drag.
     */
    void setDeviceParameterValue(const ChainNodePath& devicePath, const ParameterInfo& described,
                                 ParameterModelValue value);

    /** Build the normalized replacement state without mutating the live device. */
    std::optional<DeviceInfo> prepareDevicePresetState(const ChainNodePath& devicePath,
                                                       const DeviceInfo& presetDevice) const;

    /**
     * @brief Apply a deserialized DeviceInfo (from a .mps preset) to a live device.
     *
     * Copies the state-y fields (parameters, macros, mods, gainDb, pluginState)
     * onto the existing device at devicePath; preserves identity (id, name,
     * pluginId, format, etc.). Pushes the plugin state to the running plugin
     * and notifies UI listeners.
     *
     * Returns false if the path doesn't resolve to a device or the preset's
     * plugin identity doesn't match the live device.
     */
    bool applyDevicePreset(const ChainNodePath& devicePath, const DeviceInfo& presetDevice);

    /**
     * @brief Edit an internal device's authored (non-parameter) state on the
     *        model, then project it into the running engine (#2317).
     *
     * The one write direction for authored state: @p patch edits the device's
     * state document (`device_state::Doc`) IN THE MODEL - decoded from
     * `DeviceInfo::pluginState`, or a fresh document when the device has none
     * - and the result is encoded back and pushed into the live plugin, never
     * the other way around. Never touches `Doc::params`, which no longer
     * exists in new documents; parameters go through setDeviceParameterValue.
     *
     * Returns false if the path doesn't resolve to an internal device or the
     * saved state is from a future schema (which must not be edited blind).
     */
    bool updateDeviceAuthoredState(const ChainNodePath& devicePath,
                                   const std::function<void(device_state::Doc&)>& patch);

    /**
     * @brief Replace an internal device's saved state document verbatim and
     *        project it into the running engine.
     *
     * The undo half of updateDeviceAuthoredState: a command snapshots
     * `DeviceInfo::pluginState`, and this puts a snapshot back.
     */
    bool setDeviceAuthoredState(const ChainNodePath& devicePath, const juce::String& docText);

    /**
     * @brief Apply a loaded rack preset to a live rack at the given path.
     *
     * Replaces the rack's state (chains, macros, mods, volume/pan/bypass,
     * sidechain) with the preset's. The rack's own id and its position on
     * the track are preserved so existing references stay valid; chain /
     * device / nested-rack IDs inside the preset are reassigned to fresh
     * runtime values to avoid collisions with other live elements. Triggers
     * notifyTrackDevicesChanged so AudioBridge resyncs the track's plugins.
     *
     * Returns false if the path doesn't resolve to a rack.
     */
    bool applyRackPreset(const ChainNodePath& rackPath, const RackInfo& presetRack);

    /**
     * @brief Replace a track's FX chain with a loaded chain preset's elements.
     *
     * Replaces track.chain.fxChainElements wholesale with the preset's elements. The
     * track's identity (id, name, type, send routing, master volume/pan/etc.)
     * is preserved — only the inline chain is swapped. All chain / device /
     * nested-rack ids in the preset are reassigned to fresh runtime values to
     * avoid collisions with other live elements. Triggers
     * notifyTrackDevicesChanged so AudioBridge resyncs the track's plugins.
     *
     * Returns false if trackId doesn't resolve to a live track.
     */
    bool applyChainPreset(TrackId trackId, std::vector<ChainElement> presetElements);

    /** Build a re-keyed chain replacement while preserving all non-chain track state. */
    std::optional<TrackInfo> prepareTrackPresetState(TrackId trackId, const TrackInfo& presetTrack);

    /** Install a state returned by prepareTrackPresetState(). */
    bool applyPreparedTrackPreset(TrackId trackId, const TrackInfo& preparedTrack);

    /**
     * @brief Set a device parameter value from the plugin's native UI
     *
     * This method is called when the plugin's native UI changes a parameter.
     * Unlike setDeviceParameterValue(), this does NOT notify AudioBridge
     * to avoid feedback loops. It only updates the DeviceInfo and notifies
     * UI listeners for display updates.
     */
    void setDeviceParameterValueFromPlugin(const ChainNodePath& devicePath, int paramIndex,
                                           float value);
    void setDeviceParameterValueFromPlugin(DeviceId deviceId, int paramIndex, float value) override;

    /**
     * @brief Get plugin latency for a device by querying the audio engine
     * @param devicePath Path to the device in the chain
     * @return Latency in seconds, or 0 if not found
     */
    double getDeviceLatencySeconds(const ChainNodePath& devicePath);

    /**
     * @brief Get total plugin latency for a track (sum of all devices in chain)
     * @param trackId Track to query
     * @return Total latency in seconds, or 0 if not found
     */
    double getTrackLatencySeconds(TrackId trackId);

    // Nested rack management within chains
    RackId addRackToChain(TrackId trackId, RackId parentRackId, ChainId chainId,
                          const juce::String& name = "Rack");
    RackId addRackToChainByPath(const ChainNodePath& chainPath, const juce::String& name = "Rack");
    void removeRackFromChainByPath(const ChainNodePath& rackPath);

    // ========================================================================
    // Unified ChainNode-based modulation API (issue #1131 steps 1–3)
    // ========================================================================
    //
    // Every Track / Rack / Device macro & mod operation routes through one
    // path-driven implementation that resolves the path once and operates on
    // the resulting ChainNode view. Steps 1–2 introduced the unified ops and
    // the modifier-sync walker; step 3 deleted the scope-specific setTrack* /
    // setRack* / setDevice* triplet shims and rewrote every caller to use
    // these methods with a `ChainNodePath` (or `ChainNodePath::trackLevel`
    // for track-scope operations).
    //
    // resolveChainNode() walks a ChainNodePath through the track tree and
    // returns a non-owning view onto the macros / mods (and parameters, for
    // device nodes) at that path. Returns an invalid node (valid() == false)
    // if the path doesn't resolve.

    // Public form returns a const view — external callers should never bypass
    // the unified setters' notification logic. The mutable form is private and
    // used only by those setters; see private section below.
    ConstChainNode resolveChainNode(const ChainNodePath& path) const;

    // Unified macro management — works for Track, Rack, and Device scopes.
    void setMacroValue(const ChainNodePath& path, int macroIndex, float value);
    void setMacroTarget(const ChainNodePath& path, int macroIndex, const ControlTarget& target);
    void setMacroLinkAmount(const ChainNodePath& path, int macroIndex, const ControlTarget& target,
                            float amount);
    void setMacroLinkBipolar(const ChainNodePath& path, int macroIndex, const ControlTarget& target,
                             bool bipolar);
    void setMacroName(const ChainNodePath& path, int macroIndex, const juce::String& name);
    void removeMacroLink(const ChainNodePath& path, int macroIndex, const ControlTarget& target);
    void clearAllMacroLinks(const ChainNodePath& path, int macroIndex);
    void addMacroPage(const ChainNodePath& path);
    void removeMacroPage(const ChainNodePath& path);

    // Unified mod management — works for Track, Rack, and Device scopes.
    /// @p extensionType names the registered type of an Extension modulator (#3638); one no
    /// extension provides adds nothing.
    void addMod(const ChainNodePath& path, int slotIndex, ModType type,
                LFOWaveform waveform = LFOWaveform::Sine, const juce::String& extensionType = {});
    void removeMod(const ChainNodePath& path, int modIndex);
    /// Links at 100%, so a target picked from a menu is heard at once. An existing link keeps
    /// its amount.
    void setModTarget(const ChainNodePath& path, int modIndex, const ControlTarget& target);
    void setModLinkAmount(const ChainNodePath& path, int modIndex, const ControlTarget& target,
                          float amount);
    void setModLinkBipolar(const ChainNodePath& path, int modIndex, const ControlTarget& target,
                           bool bipolar);
    void setModLinkEnabled(const ChainNodePath& path, int modIndex, const ControlTarget& target,
                           bool enabled);
    void setModName(const ChainNodePath& path, int modIndex, const juce::String& name);
    void setModType(const ChainNodePath& path, int modIndex, ModType type);
    void setModWaveform(const ChainNodePath& path, int modIndex, LFOWaveform waveform);
    void setModRate(const ChainNodePath& path, int modIndex, float rate);
    void setModPhaseOffset(const ChainNodePath& path, int modIndex, float phaseOffset);
    void setModTempoSync(const ChainNodePath& path, int modIndex, bool tempoSync);
    void setModSyncDivision(const ChainNodePath& path, int modIndex, SyncDivision division);
    void setModOneShot(const ChainNodePath& path, int modIndex, bool oneShot);
    void setModStartDelay(const ChainNodePath& path, int modIndex, const ChainNoteDelay& delay);
    void setModVelocityDepth(const ChainNodePath& path, int modIndex, float depth);
    void setModVelocityCurve(const ChainNodePath& path, int modIndex, float curve);
    /// An Extension modulator's state, as its type reads it (#3638). Ignored on other kinds.
    void setModExtensionState(const ChainNodePath& path, int modIndex, const juce::var& state);
    /// Run @p change on an Articulations modulator, and show its picked targets (#3922).
    void editModArticulations(const ChainNodePath& path, int modIndex,
                              const std::function<void(ModInfo&)>& change);
    /// Pick a state of an Articulations modulator, as its key would.
    void pickModArticulation(const ChainNodePath& path, int modIndex, int state);
    void setModTriggerMode(const ChainNodePath& path, int modIndex, LFOTriggerMode mode);

    /// What starts a device's own level curve (ModInfo::sampleAccurate).
    struct ModCurveTrigger {
        LFOTriggerMode mode = LFOTriggerMode::MIDI;
        bool retrigger = true;
        float thresholdDb = -20.0f;
        float holdMs = 50.0f;
    };
    void setModCurveTrigger(const ChainNodePath& path, int modIndex,
                            const ModCurveTrigger& trigger);

    /// Where in the source track's chain this modifier listens. Only means
    /// anything for one that listens to audio: a follower, or a level trigger.
    void setModTapPoint(const ChainNodePath& path, int modIndex, ModTapPoint point);
    void setModCurvePreset(const ChainNodePath& path, int modIndex, CurvePreset preset);
    void setModCurveState(const ChainNodePath& path, int modIndex, CurvePreset preset,
                          const std::vector<CurvePointData>& points);
    void notifyModCurveChanged(const ChainNodePath& path);
    void setModAudioAttack(const ChainNodePath& path, int modIndex, float ms);
    void setModAudioRelease(const ChainNodePath& path, int modIndex, float ms);
    // Copies the ADSR envelope fields (attack/decay/sustain/release + per-segment
    // curves) from `src` into the stored mod and re-syncs the modifier.
    void setModEnvelope(const ChainNodePath& path, int modIndex, const ModInfo& src);
    // Copies the Random distribution fields (type/shape/smooth/stepDepth) from
    // `src` into the stored mod and re-syncs the modifier.
    void setModRandom(const ChainNodePath& path, int modIndex, const ModInfo& src);
    // Copies the envelope follower fields (gain/attack/hold/release) from `src`
    // into the stored mod and re-syncs the modifier.
    void setModFollower(const ChainNodePath& path, int modIndex, const ModInfo& src);
    void removeModLink(const ChainNodePath& path, int modIndex, const ControlTarget& target);
    void clearAllModLinks(const ChainNodePath& path, int modIndex);
    void setModEnabled(const ChainNodePath& path, int modIndex, bool enabled);
    void addModPage(const ChainNodePath& path);
    void removeModPage(const ChainNodePath& path);

    // Modulation engine integration - updates LFO values silently (no UI notifications)
    // bpm parameter is used for tempo-synced LFOs (default 120 if not provided)
    // transportJustStarted/Looped flags trigger phase reset for Transport trigger mode
    void updateAllMods(double deltaTime, double bpm = 120.0, bool transportJustStarted = false,
                       bool transportJustLooped = false, bool transportJustStopped = false,
                       bool transportPlaying = false);

    /**
     * @brief Show where the engine has a modulator that follows it (ModInfo::followsEngine).
     *
     * Silent, like updateAllMods, which leaves these to it. Does nothing if @p path no longer
     * holds such a modulator @p modId of type @p type.
     */
    void setModLiveValue(const ChainNodePath& path, ModId modId, ModType type,
                         const ModLiveValue& live);

    /**
     * @brief Signal that a MIDI note-on was received on a track
     *
     * Called from MidiBridge when MIDI arrives. The next updateAllMods() tick
     * will reset phase on any mods with LFOTriggerMode::MIDI on this track.
     */
    void triggerMidiNoteOn(TrackId trackId, int noteNumber);
    void triggerMidiNoteOff(TrackId trackId);
    /** @brief The notes the engine started on a track, for sources that pass a range (#3757). */
    void triggerMidiNotesStarted(TrackId trackId, const std::bitset<128>& notes);
    /** @brief Signal that every note the engine played on a track has ended (#3305). */
    void triggerMidiNotesEnded(TrackId trackId);

    /** Look up a ModInfo by its id across all devices and racks on a track. */
    const ModInfo* getModById(TrackId trackId, ModId modId) const;

    /**
     * @brief Update transport state for LFO trigger sync
     *
     * Called from the audio engine's timer callback with the current
     * transport state. The next updateAllMods() tick will use these values.
     */
    void updateTransportState(bool playing, double bpm, bool justStarted, bool justLooped);

    struct TransportSnapshot {
        double bpm;
        bool playing;
        bool justStarted;
        bool justLooped;
        bool justStopped;
    };
    TransportSnapshot consumeTransportState();

    // ========================================================================
    // Path Resolution - Centralized tree traversal
    // ========================================================================

    /**
     * @brief Result of resolving a ChainNodePath
     *
     * Contains pointers to the actual data elements along the path,
     * plus a human-readable path string for display.
     */
    struct ResolvedPath {
        bool valid = false;
        juce::String displayPath;  // "Rack > Chain > Device" format

        // Pointers to actual elements (null if not applicable)
        const RackInfo* rack = nullptr;
        const ChainInfo* chain = nullptr;
        const DeviceInfo* device = nullptr;

        // For nested structures, these point to the final element
        // The path traversal history is in displayPath
    };

    /**
     * @brief Resolve a ChainNodePath to actual data elements
     *
     * Walks the recursive tree structure following the path steps,
     * returning pointers to the actual elements and a display string.
     */
    ResolvedPath resolvePath(const ChainNodePath& path) const;

    // Query tracks by view
    // Both lead with the chord track, for the arrangement's top row (#3228).
    // getTracks() keeps the order agents and scripts index by.
    std::vector<TrackId> getVisibleTracks(ViewMode mode) const;
    std::vector<TrackId> getVisibleTopLevelTracks(ViewMode mode) const;

    // Track selection
    void setSelectedTrack(TrackId trackId);
    TrackId getSelectedTrack() const {
        return selectedTrackId_;
    }
    void setSelectedTracks(const std::unordered_set<TrackId>& trackIds);
    const std::unordered_set<TrackId>& getSelectedTracks() const {
        return selectedTrackIds_;
    }

    // Chain selection (for plugin browser context menu)
    void setSelectedChain(TrackId trackId, RackId rackId, ChainId chainId);
    void clearSelectedChain();
    bool hasSelectedChain() const {
        return selectedChainTrackId_ != INVALID_TRACK_ID &&
               selectedChainRackId_ != INVALID_RACK_ID && selectedChainId_ != INVALID_CHAIN_ID;
    }
    TrackId getSelectedChainTrackId() const {
        return selectedChainTrackId_;
    }
    RackId getSelectedChainRackId() const {
        return selectedChainRackId_;
    }
    ChainId getSelectedChainId() const {
        return selectedChainId_;
    }

    // Master channel
    const MasterChannelState& getMasterChannel() const {
        return masterChannel_;
    }
    void setMasterVolume(float volume);
    void setMasterPan(float pan);
    void setMasterMuted(bool muted);
    void setMasterSoloed(bool soloed);
    void setMasterVisible(ViewMode mode, bool visible);

    // Listener management
    void addListener(TrackManagerListener* listener);
    void removeListener(TrackManagerListener* listener);

    // Modulation management
    void notifyModulationChanged();  // Called when mod values change (for UI refresh)

    // Initialize with default tracks
    void createDefaultTracks(int count = 8);
    void clearAllTracks();

    /**
     * @brief Scan all tracks and update ID counters to avoid collisions
     *
     * After restoring tracks from a file, call this to ensure device/rack/chain
     * ID counters are updated to avoid reusing IDs that exist in loaded tracks.
     */
    void refreshIdCountersFromTracks();

    /**
     * @brief Notify all listeners that devices on a track changed
     *
     * Public so external systems (e.g. async plugin loading) can trigger
     * a UI refresh after deferred operations complete.
     *
     * Must be called on the message thread (fires listener callbacks that
     * update UI components).
     */
    void notifyTrackDevicesChanged(TrackId trackId);
    void notifyDeviceAdded(const ChainNodePath& devicePath, const DeviceInfo& device);
    void notifyModulationNamesChanged(TrackId trackId);
    // Full header/track-list rebuild. Public so commands that change track
    // structure (e.g. creating a track together with a device) can force the
    // UI to rebuild once the final state is in place.
    void notifyTracksChanged();
    // Broadcast that a device changed one of its own properties (UI-only refresh,
    // no engine resync). Public so a device's custom UI (e.g. the External
    // Instrument send/return picker) can refresh dependent views such as the
    // track-level read-only routing mirror.
    void notifyDevicePropertyChanged(const ChainNodePath& devicePath);

    /**
     * @brief Suspend and coalesce structural tracksChanged() notifications.
     *
     * Nestable. While any suspension is active, notifyTracksChanged() records
     * that a change happened instead of firing; when the outermost suspension
     * ends a single tracksChanged() fires. Intended for bulk multi-track
     * mutations (AI fan-out, grouping N tracks) where firing per track causes
     * O(n) full rebuilds of every track/mixer panel and hangs the UI.
     *
     * Must be used on the message thread. Mirrors ClipManager::BatchScope.
     */
    void beginBatch();
    void endBatch();

    /// RAII helper for beginBatch/endBatch.
    class BatchScope {
      public:
        BatchScope() {
            TrackManager::getInstance().beginBatch();
        }
        ~BatchScope() {
            TrackManager::getInstance().endBatch();
        }
        BatchScope(const BatchScope&) = delete;
        BatchScope& operator=(const BatchScope&) = delete;
    };

    /// Test-only guard for model assertions that must not drive engine/UI listeners.
    class ScopedListenerMuteForTests {
      public:
        ScopedListenerMuteForTests();
        ~ScopedListenerMuteForTests();
        ScopedListenerMuteForTests(const ScopedListenerMuteForTests&) = delete;
        ScopedListenerMuteForTests& operator=(const ScopedListenerMuteForTests&) = delete;

      private:
        std::vector<TrackManagerListener*> savedListeners_;
    };

  private:
    TrackManager();
    ~TrackManager() override = default;

    /// @p trackId and every track reachable from it along routing edges, one way or the other.
    std::set<TrackId> reachableByRouting(TrackId trackId, bool upstream) const;

    // Register a track with MidiBridge for input monitoring. No-op when no audio
    // engine is attached or the track takes no external input (Aux, Group).
    // Single place for the create/restore/duplicate/engine-attach wiring.
    void startMidiMonitoring(const TrackInfo& track, const juce::String& deviceId);

    /// Find @p targetDevice anywhere in any track, change its sidechain source,
    /// then notify. The one walk every sidechain edit shares (#2329).
    void editSidechain(DeviceId targetDevice, const std::function<void(SidechainConfig&)>& edit);

    // Mutable resolver — used only by the unified setters in
    // TrackManagerModulation.cpp. Kept private so external callers can't
    // reach in and mutate macros/mods without going through the setter
    // notification path.
    ChainNode resolveChainNode(const ChainNodePath& path);

    // Drop any selection standing on something that is about to be erased.
    //
    // `SelectionManager::clearSelectionForDeletedChainNode()` matches an exact
    // path or a device id rather than an ancestor, so removing a container
    // leaves a selection below it pointing at freed model. Every removal of a
    // subtree goes through these two, which walk it (#2232).
    static void clearSelectionsUnderDevice(const DeviceInfo& device,
                                           const ChainNodePath& devicePath);
    static void clearSelectionsUnderChain(const std::vector<ChainElement>& elements,
                                          const ChainNodePath& chainPath);
    static void clearSelectionsUnderRack(const RackInfo& rack, const ChainNodePath& rackPath);
    static void clearSelectionsUnderPad(const ChainInfo& pad, const ChainNodePath& padPath);

    std::vector<TrackInfo> tracks_;
    std::vector<TrackManagerListener*> listeners_;
    int notifyDepth_ = 0;

    // Batch coalescing for structural notifications (see beginBatch()). While
    // batchDepth_ > 0, notifyTracksChanged() sets the pending flag instead of
    // firing; endBatch() fires once when the outermost scope closes.
    int batchDepth_ = 0;
    bool tracksChangedPending_ = false;

    // RAII guard for safe listener iteration. While active, removeListener()
    // nullifies entries instead of erasing. On destruction, compacts the list.
    struct ScopedNotifyGuard {
        TrackManager& tm;
        ScopedNotifyGuard(TrackManager& t) : tm(t) {
            ++tm.notifyDepth_;
        }
        ~ScopedNotifyGuard() {
            if (--tm.notifyDepth_ == 0)
                tm.listeners_.erase(
                    std::remove(tm.listeners_.begin(), tm.listeners_.end(), nullptr),
                    tm.listeners_.end());
        }
    };
    // Helper: create a rack containing a single device and insert it into elements at insertIndex
    RackId createRackWithDevice(std::vector<ChainElement>& elements, int insertIndex,
                                DeviceInfo device, const juce::String& rackName);

    AudioEngine* audioEngine_ = nullptr;  // Non-owning pointer for routing operations

    // Copied before a creation that takes several ids, and put back if it runs out.
    struct IdCounters {
        IdAllocator tracks, fxDevices, postFxDevices, mixerAnalysisDevices, racks, chains;
        int misses() const {
            return tracks.misses() + fxDevices.misses() + postFxDevices.misses() +
                   mixerAnalysisDevices.misses() + racks.misses() + chains.misses();
        }
    };
    IdCounters ids_;
    // True, with the counters put back to @p saved, when a take since then failed.
    bool ranOutOfIds(const IdCounters& saved);
    int nextAuxBusIndex_ = 0;

    std::vector<TrackId> withChordTrackFirst(std::vector<TrackId> trackIds) const;
    // Pad channels a sync removed, for the pad that comes back on an undo.
    pad_channels::Stash padChannelStash_;
    bool syncingPadChannels_ = false;

    // The sync without its notification, for the notifiers to run first. Held
    // off while a batch is open, since a half-restored project has grids whose
    // channels are not back yet.
    bool reconcilePadChannels();
    MasterChannelState masterChannel_;
    TrackInfo masterTrack_;  // Dedicated TrackInfo for master channel (id=MASTER_TRACK_ID)
    TrackId selectedTrackId_ = INVALID_TRACK_ID;
    std::unordered_set<TrackId> selectedTrackIds_;
    TrackId selectedChainTrackId_ = INVALID_TRACK_ID;
    RackId selectedChainRackId_ = INVALID_RACK_ID;
    ChainId selectedChainId_ = INVALID_CHAIN_ID;

    // MIDI state for modulator triggers, protected by midiTriggerMutex_
    // Written from MIDI thread, read from timer thread
    std::map<TrackId, int> pendingMidiNoteOns_;   // per-track note-on count (consumed each tick)
    std::map<TrackId, int> pendingMidiNoteOffs_;  // per-track note-off count (consumed each tick)
    std::map<TrackId, std::bitset<128>> pendingMidiNotes_;  // which notes started
    std::set<TrackId> pendingMidiNotesEnded_;               // tracks whose engine notes all ended
    std::mutex midiTriggerMutex_;

    // Per-track held note count (persists across ticks, updated in updateAllMods)
    std::map<TrackId, int> midiHeldNotes_;

    // Transport state for LFO trigger sync (written from engine timer, read by mod timer)
    std::atomic<bool> transportPlaying_{false};
    std::atomic<double> transportBpm_{120.0};
    std::atomic<bool> transportJustStarted_{false};
    std::atomic<bool> transportJustLooped_{false};
    std::atomic<bool> transportJustStopped_{false};

    // SidechainTriggerBus counter tracking (read from mod timer, compared to detect new events)
    // Fixed-size arrays indexed by TrackId to avoid heap allocation on the mod timer path.
    std::array<uint64_t, kMaxBusTracks> lastBusNoteOn_{};
    std::array<uint64_t, kMaxBusTracks> lastBusNoteOff_{};

    void notifyTrackPropertyChanged(int trackId);
    void notifyTrackPlaybackModeChanged(TrackId trackId);
    void notifyTrackAudioInputChanged(TrackId trackId);
    void notifyTrackMidiInputChanged(TrackId trackId);
    void notifyChainElementMoving(const ChainNodePath& sourcePath,
                                  const ChainNodePath& destinationChain);
    void notifyMasterChannelChanged();
    void notifyTrackSelectionChanged(TrackId trackId);
    void notifyDeviceModifiersChanged(TrackId trackId);
    void notifyAudioSidechainTriggered(TrackId sourceTrackId);
    void notifyDeviceParameterChanged(const ChainNodePath& devicePath, int paramIndex,
                                      float newValue);

  public:
    /**
     * @brief Tell the UI what a plugin says its parameter now holds.
     *
     * Public because the engine host is what hears the plugin. Nothing is
     * written and nothing is published: only a knob is redrawn.
     */
    void notifyDeviceParameterObserved(const ChainNodePath& devicePath, int paramIndex,
                                       float normalised, ObservationSource source);

  private:
    void notifyMacroValueChanged(TrackId trackId, ChainScope scope, int ownerId, int macroIndex,
                                 float value);
    void notifyModParameterChanged(TrackId trackId, const ChainNodePath& devicePath, ModId modId,
                                   int paramIndex, float value);

    /// Show the picked state's targets of an Articulations modulator as its parameters' values.
    void showHeldTargets(const ModInfo& mod);
    /// @p parameter is set to @p value: so is the picked state's target of a link holding it.
    bool holdTargetFollowsValue(const ChainNodePath& devicePath, const ParameterInfo& parameter,
                                ParameterModelValue value);

    void syncMultiOutChildOutputsForSource(TrackId sourceTrackId);

    // Helper for recursive mod updates
    static void updateRackMods(const RackInfo& rack, double deltaTime);

    juce::String generateTrackName() const;
};

}  // namespace magda
