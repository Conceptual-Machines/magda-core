// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/ControlTarget.hpp"
#include "device_api.hpp"
#include "remote_api.hpp"

namespace magda {
class MagdaApi;

namespace remote {
/// The operations a `batch.apply` step may name (#3377).
const std::vector<juce::String>& batchStepOperations();
}  // namespace remote

namespace remote::handlers {

HandlerResult batchApply(MagdaApi&, const juce::var&, const RequestContext&);
/// The batch checks run before any step, for steps that will run later (#3488).
std::optional<Error> checkBatchSteps(const juce::var& steps, const RequestContext& context);
/** @brief checkBatchSteps for steps that may name any edit, batch or not (#3927). */
std::optional<Error> checkEditSteps(const juce::var& steps, const RequestContext& context);
/**
 * @brief @p params with each `{"$ref": "N.field"}` replaced from the earlier steps' @p results.
 * @param missing Set to the reference that has no value, if one has none.
 */
juce::var resolveStepReferences(const juce::var& params, const std::vector<juce::var>& results,
                                juce::String& missing);

/// Every parameter for a client granted all-params, else those selected for agents (#3623).
ParameterAccess parameterAccess(const RequestContext& context);

/// Conflict when the user holds the control behind @p target, so the agent retries later (#3489).
std::optional<HandlerResult> refuseIfHeld(MagdaApi& api, const ControlTarget& target,
                                          const juce::String& control);

/**
 * @brief Implementations behind the operations declared in `OperationRegistry`.
 *
 * One free function per declared operation, wired into its `OperationDescriptor`
 * at registry construction. They are declared here rather than defined inline in
 * the registry constructor purely to keep that constructor readable — the
 * descriptor still owns the pointer, so there is no name-keyed lookup a
 * transport could diverge from.
 *
 * Every handler runs on the JUCE message thread with input already validated
 * against the operation's `inputSchema`. That means a handler may read a
 * required field directly: schema validation has established it is present and
 * of the declared type. What it must still check is *semantic* validity —
 * whether the id names something that exists — which is where `NotFound` and
 * `Conflict` come from.
 */

// System
HandlerResult systemDescribe(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineHealth(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult metersRead(MagdaApi&, const juce::var&, const RequestContext&);

// Asynchronous jobs
HandlerResult jobsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult jobsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult jobsCancel(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineRenderRange(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksFreeze(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksUnfreeze(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksBounce(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineMasterCaptureStart(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineMasterCaptureStop(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult captureRecentMaster(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult engineMasterCaptureStatus(MagdaApi&, const juce::var&, const RequestContext&);

// Project
HandlerResult projectGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectNew(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectClose(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectOpen(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSaveAs(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSave(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetTempo(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetTimeSignature(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetTimeSignatureChanges(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult projectSetLoopRange(MagdaApi&, const juce::var&, const RequestContext&);

// Timeline markers
HandlerResult markersList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersDelete(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult markersSetAll(MagdaApi&, const juce::var&, const RequestContext&);

// Images of the session (#3699)
HandlerResult timelineImage(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult uiScreenshot(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult viewGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult viewSet(MagdaApi&, const juce::var&, const RequestContext&);

// Saved track-chain presets
HandlerResult trackPresetsList(MagdaApi&, const juce::var&, const RequestContext&);

// Tracks
HandlerResult tracksList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksCreateFromPreset(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksApplyPreset(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksDelete(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksDuplicate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksGroup(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksMove(MagdaApi&, const juce::var&, const RequestContext&);

// Track audio/MIDI routing
HandlerResult routingListEndpoints(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult routingGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult routingSet(MagdaApi&, const juce::var&, const RequestContext&);

// Track sends
HandlerResult sendsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sendsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sendsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sendsRemove(MagdaApi&, const juce::var&, const RequestContext&);

// Device/rack sidechains
HandlerResult sidechainsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sidechainsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sidechainsSet(MagdaApi&, const juce::var&, const RequestContext&);

// Singleton chord track
HandlerResult chordTrackGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackEnsure(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackReplaceProgression(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackDetect(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackExtract(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chordTrackSendToTrack(MagdaApi&, const juce::var&, const RequestContext&);

// Clips
HandlerResult clipsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsCreateMidi(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsLoadSample(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsUpdateAudio(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSetCrossfade(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSplit(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsJoin(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAnalyzeSpeech(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAnalyzePhase(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAnalyzeHealth(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAnalyzeTransients(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAnalyzePitch(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsWaveformImage(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSpectrogramImage(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult analysisMeasure(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult analysisMeasurePass(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyUndo(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyEdits(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyApplyStep(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsApplyStates(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSetMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult tracksRestore(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesRestore(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult historyRedo(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult proposalsPropose(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult proposalsGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAddMidiNote(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsListMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsAddMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsUpdateMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsReplaceMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsDeleteMidiEvents(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsDelete(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsMove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsResize(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsDuplicate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsTranspose(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsQuantize(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult clipsSliceNotes(MagdaApi&, const juce::var&, const RequestContext&);

// Devices and racks
HandlerResult devicesList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsSetDevice(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsSetSample(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsClear(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsSwap(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult padsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesCatalog(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicePresetsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicePresetsSave(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesApplyPreset(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSaveState(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesLoadState(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesReplace(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesAdd(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesMove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetBypassed(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetInsert(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesListParameters(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetParameter(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetParameters(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesReadTelemetry(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesSetParameterConfig(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesOpenEditor(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesCloseEditor(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult devicesGetEditorState(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsLink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult modsUnlink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosSetValue(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosLink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult macrosUnlink(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksSetBypassed(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult racksUpdate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chainsCreate(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chainsRemove(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult chainsUpdate(MagdaApi&, const juce::var&, const RequestContext&);

// Selection
HandlerResult selectionGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult selectionSet(MagdaApi&, const juce::var&, const RequestContext&);

// Transport
HandlerResult transportGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportPlay(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportStop(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSetRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSetLoopEnabled(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSetMetronomeEnabled(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSeek(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult transportSeekRelative(MagdaApi&, const juce::var&, const RequestContext&);

// Session
HandlerResult sessionGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionLaunchClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopTrack(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopAll(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionLaunchScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionUpdateClipSettings(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionReturnToArrangement(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionCreateScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionUpdateScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionMoveScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionDuplicateScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionDeleteScene(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionRecordingCapabilities(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionArmSlotRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionBeginSlotRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopSlotRecording(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionBeginPerformanceCapture(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult sessionStopPerformanceCapture(MagdaApi&, const juce::var&, const RequestContext&);

// Automation
HandlerResult automationListLanes(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationGetLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationCreateLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationAddPoint(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationSetPoints(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationClearLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationDeleteLane(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationListClips(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationGetClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationCreateClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationDeleteClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationMoveClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationResizeClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationDuplicateClip(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult automationUpdateClip(MagdaApi&, const juce::var&, const RequestContext&);

// Grooves
HandlerResult groovesList(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult groovesUpsert(MagdaApi&, const juce::var&, const RequestContext&);

// Focused device macros
HandlerResult focusedGet(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult focusedSetMacro(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult focusedCycleDevice(MagdaApi&, const juce::var&, const RequestContext&);

// Hardware MIDI out
HandlerResult midiListOutputPorts(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiSend(MagdaApi&, const juce::var&, const RequestContext&);
HandlerResult midiSendSysEx(MagdaApi&, const juce::var&, const RequestContext&);

}  // namespace remote::handlers
}  // namespace magda
