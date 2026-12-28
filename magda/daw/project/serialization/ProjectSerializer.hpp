// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include "../../core/AutomationInfo.hpp"
#include "../../core/ClipInfo.hpp"
#include "../../core/Source.hpp"
#include "../../core/TrackInfo.hpp"
#include "../ProjectInfo.hpp"

namespace magda {

class AddressedParameters;

namespace ser {
class ObjectReader;
}

/**
 * @brief Holds deserialized project data before committing to singleton managers.
 *
 * Populated on any thread by loadAndStage(), then committed on the message thread
 * by commitStaged(). This separation allows background loading with a UI overlay.
 */
struct StagedProjectData {
    ProjectInfo info;
    /// Pooled sources, parsed but not yet installed. Staging must not touch the
    /// live pool: loadAndStage runs on a background thread and can still fail
    /// after this point, and the open project's clips are reading the pool on
    /// every paint. commitStaged installs them on the message thread.
    std::vector<Source> sources;
    /// Sources a v1 clip needs, collected during migration under provisional
    /// negative ids. They are acquired for real at install time: staging runs
    /// on a background thread and may still fail, so it must not pool them.
    std::vector<Source> legacySources;
    std::vector<TrackInfo> tracks;
    std::unique_ptr<TrackInfo> masterTrack;  // Master track (id=MASTER_TRACK_ID)
    std::vector<ClipInfo> clips;
    std::vector<AutomationLaneInfo> automationLanes;
    std::vector<AutomationClipInfo> automationClips;
};

/**
 * @brief Project file schema version.
 *
 * 1 (written as no key at all): a clip carried one audio source and one set of
 *   playback fields.
 * 2: the clip hosts a list of events referencing pooled sources (#1901). Read
 *   support for 1 is permanent.
 * 3: ordered Session scenes carry stable ids, names and colours (#2835).
 *
 * A file declaring a newer version is refused (#2323), so bump this only when the layout
 * changes so an older reader would misread it, not for a new optional field. Builds
 * before the gate ignore it and load such a file lossily.
 */
constexpr int kProjectSchemaVersion = 3;

/** @brief Why the last load failed, for what the user is told. */
enum class ProjectLoadFailure {
    None,
    /// Missing, unreadable, or not JSON.
    Unreadable,
    /// JSON, but a field is missing or of the wrong type.
    Malformed,
    /// Saved by a build with a newer schema than kProjectSchemaVersion.
    NewerSchema,
    /// A versioned project whose `_Versions` folder is not beside it.
    MissingVersionsFolder,
};

/**
 * @brief Main serialization class for Magda projects
 *
 * Handles serialization/deserialization of complete project state to/from JSON format.
 * Files are compressed with gzip for efficient storage while remaining debuggable.
 */
class ProjectSerializer {
  public:
    // ========================================================================
    // High-level save/load (handles gzip compression)
    // ========================================================================

    /**
     * @brief Save entire project to .mgd file
     * @param file Target file path
     * @param info Project metadata
     * @return true on success, false on error
     */
    static bool saveToFile(const juce::File& file, const ProjectInfo& info);

    /** @brief Writes @p json, a serialized project, to @p file as one plain document; reads no
     *         model, so it runs on any thread (#3675). */
    static bool writeDocument(const juce::File& file, const juce::var& json);

    /** @brief Writes @p json to @p file through its store when it is versioned, else as one
     *         document. Reads no model, so it runs on any thread (#3738). */
    static bool writeProject(const juce::File& file, const juce::var& json);

    /** @brief Turns a plain project file into a versioned one, whose saves go through its
     *  ProjectStore (#3130). A versioned file is left as it is. */
    static bool convertToStore(const juce::File& file);

    /**
     * @brief Load entire project from .mgd file
     * @param file Source file path
     * @param outInfo Output project metadata
     * @return true on success, false on error
     */
    static bool loadFromFile(const juce::File& file, ProjectInfo& outInfo);

    /**
     * @brief Decompress, parse, and stage project data.
     *
     * This convenience overload captures mutable Config on the calling thread.
     * Background loaders must capture creation settings before starting and use
     * the overload below instead.
     * @param file Source .mgd file
     * @param outData Output staged data ready for commitStaged()
     * @return true on success, false on error (check getLastError())
     */
    static bool loadAndStage(const juce::File& file, StagedProjectData& outData);

    /** Worker-safe overload: creation settings were captured before the worker started. */
    static bool loadAndStage(const juce::File& file, StagedProjectData& outData,
                             const ProjectCreationSettings& creationSettings);

    /**
     * @brief Export current project state to a .dawproject archive
     * @param file Target .dawproject file
     * @param info Project metadata
     * @return true on success, false on error (check getLastError())
     */
    static bool exportToDawProject(const juce::File& file, const ProjectInfo& info);

    /**
     * @brief Read, validate, and stage a .dawproject archive.
     *
     * Captures mutable Config on the calling thread; background loaders use
     * the explicit-snapshot overload below.
     * @param file Source .dawproject file
     * @param outData Output staged data ready for commitStaged()
     * @return true on success, false on error (check getLastError())
     */
    static bool loadDawProjectAndStage(const juce::File& file, StagedProjectData& outData,
                                       const juce::File& audioExtractionDir = {});

    static bool loadDawProjectAndStage(const juce::File& file, StagedProjectData& outData,
                                       const juce::File& audioExtractionDir,
                                       const ProjectCreationSettings& creationSettings);

    /**
     * @brief Commit previously staged data to singleton managers (message thread only)
     * @param data Staged data from a successful loadAndStage() call
     */
    static void commitStaged(StagedProjectData& data);

    // ========================================================================
    // Project-level serialization
    // ========================================================================

    /**
     * @brief Serialize entire project to JSON
     * @param info Project metadata
     * @return JSON var containing complete project state
     */
    static juce::var serializeProject(const ProjectInfo& info, const juce::File& projectFile = {});

    /**
     * @brief Deserialize JSON to project
     * @param json JSON var containing project state
     * @param outInfo Output project metadata
     * @return true on success, false on error
     */
    static bool deserializeProject(const juce::var& json, ProjectInfo& outInfo);

    // ========================================================================
    // Component-level serialization
    // ========================================================================

    /**
     * @brief Serialize all tracks to JSON array
     */
    static juce::var serializeTracks(const AddressedParameters& addressed);

    // ========================================================================
    // Clip serialization
    //
    // Public so the schema-migration tests can drive a single clip directly.
    // Feeding a hand-built v1 clip through the whole project path would need
    // the track and clip managers standing up around it, which buys nothing.
    // ========================================================================

    /**
     * @brief Serialize one track, its chain included.
     *
     * Public for the same reason `serializeClipInfo` is: it is a pure function
     * of the value it is given, and the serialized form is the only way to state
     * that a structural edit and its undo left the model where they found it
     * (#2221).
     */
    static juce::var serializeTrackInfo(const TrackInfo& track);
    static bool deserializeTrackInfo(const juce::var& json, TrackInfo& outTrack);

    static juce::var serializeClipInfo(const ClipInfo& clip);

    /// Provisional id for a v1 source staged rather than pooled. Negative so
    /// it can never be mistaken for a real pooled id or for INVALID_SOURCE_ID.
    static SourceId stageLegacySource(std::vector<Source>& legacySources,
                                      const juce::String& filePath, double fallbackDuration);

    /// One clip's MIDI events with their ids, under a take's keys, and its nextEventId (#3523).
    static juce::var serializeMidiEventState(const MidiEventState& state);
    static bool deserializeMidiEventState(const juce::var& json, MidiEventState& outState);

    /// @param legacySources when non-null, a v1 clip's source is staged into it
    ///        under a provisional id instead of being pooled. Project loading
    ///        passes one; the migration tests drive a single clip and do not.
    static bool deserializeClipInfo(const juce::var& json, ClipInfo& outClip,
                                    double projectTempo = 120.0,
                                    std::vector<Source>* legacySources = nullptr);

    /**
     * @brief Serialize the pooled media sources to a JSON array (#1901).
     *
     * Garbage-collects the pool first: only sources a clip still references are
     * written. A source inside @p projectFile's folder is written relative to it,
     * so the project folder can move.
     */
    static juce::var serializeSources(const juce::File& projectFile = {});

    /**
     * @brief Parse the sources array into @p out without touching the live pool.
     *
     * Must run before clips, whose events reference sources by id. A relative path resolves
     * against @p projectFile's folder. False when an entry cannot be read.
     */
    static bool deserializeSourcesToStaging(const juce::var& json, std::vector<Source>& out,
                                            const juce::File& projectFile = {});

    /// Replace the pool with @p sources, carrying across any entry that
    /// @p stagedClips still reference. Message thread, commit phase only.
    /// Resolution is deliberately deferred to resolveStagedSources, which must
    /// run after the clips are in place so the rescale can reach their events.
    static void installStagedSources(const std::vector<Source>& sources,
                                     const std::vector<Source>& legacySources,
                                     std::vector<ClipInfo>& stagedClips);

    /// Re-probe sources that were saved unresolved, rescaling the anchors of
    /// every event pointing at them.
    static void resolveStagedSources(const std::vector<Source>& sources);

    /**
     * @brief Serialize all clips to JSON array
     */
    static juce::var serializeClips();

    /**
     * @brief Serialize all automation lanes to JSON array
     */
    static juce::var serializeAutomation();

    /**
     * @brief Get last error message
     */
    static const juce::String& getLastError() {
        return lastError_;
    }

    /** @brief Why the last load on this thread failed, or None after a success. */
    static ProjectLoadFailure getLastLoadFailure() {
        return lastLoadFailure_;
    }

    // ========================================================================
    // Per-element (de)serialization helpers — public so PresetManager and
    // other clients can build sub-document JSON for chain / rack / device
    // presets without re-implementing the schema.
    // ========================================================================

    static juce::var serializeChainElement(const ChainElement& element);
    static bool deserializeChainElement(const juce::var& json, ChainElement& outElement);

    static juce::var serializeDeviceInfo(const DeviceInfo& device);
    static bool deserializeDeviceInfo(const juce::var& json, DeviceInfo& outDevice);

    /// A send and a sidechain as a device or track writes them, for restore operations (#3524).
    static juce::var serializeSendInfo(const SendInfo& data);
    static bool deserializeSendInfo(const juce::var& json, SendInfo& outSend);
    static juce::var serializeSidechainConfig(const SidechainConfig& config);
    static bool deserializeSidechainConfig(const juce::var& json, SidechainConfig& outConfig);

    /// A multiband rack's crossovers as a rack writes them, for chain restores (#3525).
    static juce::var serializeCrossovers(const std::vector<Crossover>& crossovers);
    static bool deserializeCrossovers(const juce::var& json, std::vector<Crossover>& outCrossovers);

    static juce::var serializeRackInfo(const RackInfo& rack);
    static bool deserializeRackInfo(const juce::var& json, RackInfo& outRack);

    static juce::var serializeChainInfo(const ChainInfo& chain);
    static bool deserializeChainInfo(const juce::var& json, ChainInfo& outChain);

    static juce::var serializeCurvePointData(const CurvePointData& data);
    static bool deserializeCurvePointData(const juce::var& json, CurvePointData& data);

    static juce::var serializeModInfo(const ModInfo& mod);
    static bool deserializeModInfo(const juce::var& json, ModInfo& outMod);

    static juce::var serializeAutomationLaneInfo(const AutomationLaneInfo& lane);
    static bool deserializeAutomationLaneInfo(const juce::var& json, AutomationLaneInfo& outLane);

    static juce::var serializeAutomationClipInfo(const AutomationClipInfo& clip);
    static bool deserializeAutomationClipInfo(const juce::var& json, AutomationClipInfo& outClip);

    static juce::var serializeAutomationPoint(const AutomationPoint& point);
    static bool deserializeAutomationPoint(const juce::var& json, AutomationPoint& outPoint);

    static juce::var serializeAutomationTarget(const AutomationTarget& target);
    static bool deserializeAutomationTarget(const juce::var& json, AutomationTarget& outTarget);

  private:
    /**
     * @brief Parse, version-check, decode and migrate a project document (#2323).
     *
     * The one path both loadAndStage() and deserializeProject() take. @p projectFile
     * resolves relative media paths and may be empty.
     */
    static bool stageProject(const juce::var& json, const juce::File& projectFile,
                             const ProjectCreationSettings& creationSettings,
                             StagedProjectData& outData);

    /**
     * @brief Atomically commit staged deserialization data to singleton managers
     *
     * Clears all existing data and restores from the staged collections; only called
     * once every staging step has succeeded.
     */
    static void commitStagedData(std::vector<TrackInfo>& stagedTracks,
                                 std::vector<ClipInfo>& stagedClips,
                                 std::vector<AutomationLaneInfo>& stagedAutomation,
                                 std::vector<AutomationClipInfo>& stagedAutomationClips);

    // ========================================================================
    // Readers. Each reads the current layout through a checked reader; the public
    // var overloads above wrap them, and ProjectMigration lifts older layouts first.
    // ========================================================================

    static void readProjectSettings(const ser::ObjectReader& in, ProjectInfo& info,
                                    const ProjectCreationSettings& creationSettings);
    static void readSources(const ser::ObjectReader& doc, std::vector<Source>& out,
                            const juce::File& projectFile);
    static void readAutomation(const ser::ObjectReader& doc,
                               std::vector<AutomationLaneInfo>& outLanes,
                               std::vector<AutomationClipInfo>& outClips);

    static void read(const ser::ObjectReader& in, TrackInfo& out);
    static void read(const ser::ObjectReader& in, ChainElement& out);
    static void read(const ser::ObjectReader& in, DeviceInfo& out);
    static void read(const ser::ObjectReader& in, RackInfo& out);
    static void read(const ser::ObjectReader& in, ChainInfo& out);
    static void read(const ser::ObjectReader& in, SendInfo& out);
    static void read(const ser::ObjectReader& in, SidechainConfig& out);
    static void read(const ser::ObjectReader& in, Crossover& out);
    static void read(const ser::ObjectReader& in, ClipInfo& out, double projectTempo,
                     std::vector<Source>* legacySources);
    /// The keys one set of MIDI events sits under: a clip's and a take's differ.
    struct MidiEventKeys {
        const char* notes;
        const char* cc;
        const char* pitchBend;
        const char* channelPressure;
        const char* polyAftertouch;
        const char* programChanges;
    };
    static void readMidiEvents(const ser::ObjectReader& in, std::vector<MidiNote>& notes,
                               std::vector<MidiCCData>& cc,
                               std::vector<MidiPitchBendData>& pitchBend,
                               std::vector<MidiChannelPressureData>& pressure,
                               std::vector<MidiPolyAftertouchData>& aftertouch,
                               std::vector<MidiProgramChangeData>& programChanges,
                               const MidiEventKeys& keys);
    static void readMidiContent(const ser::ObjectReader& in, MidiClipModel& midi);
    static void read(const ser::ObjectReader& in, MidiNote& out);
    static void read(const ser::ObjectReader& in, MidiCCData& out);
    static void read(const ser::ObjectReader& in, MidiPitchBendData& out);
    static void read(const ser::ObjectReader& in, MidiChannelPressureData& out);
    static void read(const ser::ObjectReader& in, MidiPolyAftertouchData& out);
    static void read(const ser::ObjectReader& in, MidiProgramChangeData& out);
    static void read(const ser::ObjectReader& in, AutomationLaneInfo& out);
    static void read(const ser::ObjectReader& in, AutomationClipInfo& out);
    static void read(const ser::ObjectReader& in, AutomationPoint& out);
    static void read(const ser::ObjectReader& in, AutomationTarget& out);
    static void read(const ser::ObjectReader& in, BezierHandle& out);
    static void read(const ser::ObjectReader& in, MacroInfo& out);
    static void read(const ser::ObjectReader& in, ModInfo& out);
    static void read(const ser::ObjectReader& in, ParameterInfo& out);
    static void read(const ser::ObjectReader& in, CurvePointData& out);
    static void read(const ser::ObjectReader& in, MacroLink& out);
    static void read(const ser::ObjectReader& in, ModLink& out);

    // ========================================================================
    // Writers
    // ========================================================================

    static juce::DynamicObject* writeMidiEvents(
        const std::vector<MidiNote>& notes, const std::vector<MidiCCData>& cc,
        const std::vector<MidiPitchBendData>& pitchBend,
        const std::vector<MidiChannelPressureData>& pressure,
        const std::vector<MidiPolyAftertouchData>& aftertouch,
        const std::vector<MidiProgramChangeData>& programChanges);
    static juce::var serializeMidiNote(const MidiNote& data);
    static juce::var serializeMidiCCData(const MidiCCData& data);
    static juce::var serializeMidiPitchBendData(const MidiPitchBendData& data);
    static juce::var serializeMidiChannelPressureData(const MidiChannelPressureData& data);
    static juce::var serializeMidiPolyAftertouchData(const MidiPolyAftertouchData& data);
    static juce::var serializeMidiProgramChangeData(const MidiProgramChangeData& data);
    static juce::var serializeMacroLink(const MacroLink& data);
    static juce::var serializeModLink(const ModLink& data);
    static juce::var serializeBezierHandle(const BezierHandle& handle);
    static juce::var serializeChainNodePath(const ChainNodePath& path);
    static juce::var serializeMacroInfo(const MacroInfo& macro);
    static juce::var serializeParameterInfo(const ParameterInfo& data);

    // ========================================================================
    // Utility functions
    // ========================================================================

    /**
     * @brief Convert a colour to hex string for JSON
     */
    static juce::String colourToString(const juce::Colour& colour);

    /**
     * @brief Convert hex string from JSON to colour
     */
    static juce::Colour stringToColour(const juce::String& str);

    /**
     * @brief Make file path relative to project directory
     */
    static juce::String makeRelativePath(const juce::File& projectFile,
                                         const juce::File& targetFile);

    /**
     * @brief Resolve relative path from project directory
     */
    static juce::File resolveRelativePath(const juce::File& projectFile,
                                          const juce::String& relativePath);

    static thread_local juce::String lastError_;
    static thread_local ProjectLoadFailure lastLoadFailure_;
};

}  // namespace magda
