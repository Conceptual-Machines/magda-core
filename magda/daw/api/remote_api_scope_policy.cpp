// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_api_scope_policy.hpp"

namespace magda::remote {

namespace {

// One table, so the split of the API into scopes reads in one place (#1860).
// docs/architecture/remote-api-permissions.md describes it.
// Reads are absent: `read` is the default. A write missing here fails at startup.
constexpr ScopePolicy kWriteScopes[] = {
    // Project content. Selection is here rather than in a scope of its own:
    // it changes what the user is looking at and what their next keystroke
    // acts on, which is not something a read-only client should reach.
    {"project.setTempo", Scope::Edit},
    {"project.setTimeSignature", Scope::Edit},
    {"project.setTimeSignatureChanges", Scope::Edit},
    {"project.setLoopRange", Scope::Edit},
    {"markers.create", Scope::Edit},
    {"markers.update", Scope::Edit},
    {"markers.delete", Scope::Edit},
    {"project.new", Scope::Edit},
    {"project.close", Scope::Edit},
    {"project.open", Scope::Edit},
    {"project.save", Scope::Edit},
    {"project.saveAs", Scope::Edit},
    {"engine.renderRange", Scope::Edit},
    {"tracks.freeze", Scope::Edit},
    {"tracks.unfreeze", Scope::Edit},
    {"tracks.bounce", Scope::Edit},
    {"engine.masterCapture.start", Scope::Edit},
    {"engine.masterCapture.stop", Scope::Edit},
    {"capture.recentMaster", Scope::Edit},
    {"analysis.measure", Scope::Edit},
    {"chordTrack.ensure", Scope::Edit},
    {"chordTrack.replaceProgression", Scope::Edit},
    {"chordTrack.extract", Scope::Edit},
    {"chordTrack.sendToTrack", Scope::Edit},
    {"tracks.create", Scope::Edit},
    {"tracks.createFromPreset", Scope::Edit},
    {"tracks.applyPreset", Scope::Edit},
    {"tracks.update", Scope::Edit},
    {"tracks.delete", Scope::Edit},
    {"tracks.duplicate", Scope::Edit},
    {"tracks.group", Scope::Edit},
    {"tracks.move", Scope::Edit},
    {"routing.set", Scope::Edit},
    {"sends.create", Scope::Edit},
    {"sends.update", Scope::Edit},
    {"sends.remove", Scope::Edit},
    {"sidechains.set", Scope::Edit},
    {"clips.createMidi", Scope::Edit},
    {"clips.loadSample", Scope::Edit},
    {"clips.updateAudio", Scope::Edit},
    {"clips.setCrossfade", Scope::Edit},
    {"clips.split", Scope::Edit},
    {"clips.join", Scope::Edit},
    {"clips.addMidiNote", Scope::Edit},
    {"clips.addMidiEvents", Scope::Edit},
    {"clips.updateMidiEvents", Scope::Edit},
    {"clips.replaceMidiEvents", Scope::Edit},
    {"clips.deleteMidiEvents", Scope::Edit},
    {"clips.delete", Scope::Edit},
    {"clips.move", Scope::Edit},
    {"clips.resize", Scope::Edit},
    {"clips.duplicate", Scope::Edit},
    {"clips.update", Scope::Edit},
    {"clips.applyStates", Scope::Edit},
    {"clips.setMidiEvents", Scope::Edit},
    {"tracks.restore", Scope::Edit},
    {"devices.restore", Scope::Edit},
    {"racks.restore", Scope::Edit},
    {"chains.restore", Scope::Edit},
    {"racks.wrap", Scope::Edit},
    {"chains.placeElement", Scope::Edit},
    {"devices.setBypassState", Scope::Edit},
    {"racks.setState", Scope::Edit},
    {"devices.applyState", Scope::Edit},
    {"devices.setInsertState", Scope::Edit},
    {"devices.replaceWith", Scope::Edit},
    {"tracks.applyChainState", Scope::Edit},
    {"mods.setName", Scope::Edit},
    {"macros.setName", Scope::Edit},
    {"mods.setCurve", Scope::Edit},
    {"sidechains.setConfig", Scope::Edit},
    {"sends.setAll", Scope::Edit},
    {"routing.setStates", Scope::Edit},
    {"automation.applyStates", Scope::Edit},
    {"mods.setLinksEnabled", Scope::Edit},
    {"markers.setAll", Scope::Edit},
    {"tracks.setLayout", Scope::Edit},
    {"tracks.setEnabled", Scope::Edit},
    {"tracks.setMixerStrip", Scope::Edit},
    {"master.update", Scope::Edit},
    {"devices.setAuthoredState", Scope::Edit},
    {"devices.setPads", Scope::Edit},
    {"pads.setFader", Scope::Edit},
    {"devices.setOutputGain", Scope::Edit},
    {"session.setScenes", Scope::Edit},
    {"sources.restore", Scope::Edit},
    {"clips.transpose", Scope::Edit},
    {"clips.quantize", Scope::Edit},
    {"clips.sliceNotes", Scope::Edit},
    {"grooves.upsert", Scope::Edit},
    // Focused-macro writes edit device state; cycling focus changes what
    // the user is looking at, the same reasoning as selection.set.
    {"focused.setMacro", Scope::Edit},
    {"focused.cycleDevice", Scope::Edit},
    {"racks.create", Scope::Edit},
    {"racks.remove", Scope::Edit},
    {"racks.setBypassed", Scope::Edit},
    {"racks.update", Scope::Edit},
    {"chains.create", Scope::Edit},
    {"chains.remove", Scope::Edit},
    {"chains.update", Scope::Edit},
    {"devices.add", Scope::Edit},
    {"devices.applyPreset", Scope::Edit},
    // Both reach a client path, as engine.renderRange does (#3628).
    {"devices.saveState", Scope::Edit},
    {"devices.loadState", Scope::Edit},
    {"devices.replace", Scope::Edit},
    {"pads.create", Scope::Edit},
    {"pads.setDevice", Scope::Edit},
    {"pads.setSample", Scope::Edit},
    {"pads.clear", Scope::Edit},
    {"pads.swap", Scope::Edit},
    {"pads.update", Scope::Edit},
    {"devices.remove", Scope::Edit},
    {"devices.move", Scope::Edit},
    {"devices.setBypassed", Scope::Edit},
    {"devices.setInsert", Scope::Edit},
    {"devices.setParameter", Scope::Edit},
    {"devices.setParameters", Scope::Edit},
    {"devices.setParameterConfig", Scope::Edit},
    {"mods.create", Scope::Edit},
    {"mods.update", Scope::Edit},
    {"mods.remove", Scope::Edit},
    {"mods.link", Scope::Edit},
    {"mods.unlink", Scope::Edit},
    {"macros.setValue", Scope::Edit},
    {"macros.link", Scope::Edit},
    {"macros.unlink", Scope::Edit},
    // Opening a plugin editor changes no project content, but it takes
    // over part of the user's screen — an edit-grade intrusion, not
    // something a read-only client should reach.
    {"devices.openEditor", Scope::Edit},
    {"devices.closeEditor", Scope::Edit},
    {"selection.set", Scope::Edit},
    // Like the selection: nothing durable, but it changes what the user is looking at.
    {"view.set", Scope::Edit},
    {"automation.createLane", Scope::Edit},
    {"automation.addPoint", Scope::Edit},
    {"automation.setPoints", Scope::Edit},
    {"automation.clearLane", Scope::Edit},
    {"automation.deleteLane", Scope::Edit},
    {"automation.createClip", Scope::Edit},
    {"automation.deleteClip", Scope::Edit},
    {"automation.moveClip", Scope::Edit},
    {"automation.resizeClip", Scope::Edit},
    {"automation.duplicateClip", Scope::Edit},
    {"automation.updateClip", Scope::Edit},
    {"session.createScene", Scope::Edit},
    {"session.updateScene", Scope::Edit},
    {"session.moveScene", Scope::Edit},
    {"session.duplicateScene", Scope::Edit},
    {"session.deleteScene", Scope::Edit},
    {"session.updateClipSettings", Scope::Edit},

    // The timeline. Separable from editing because a remote that only
    // starts and stops playback is a thing people actually want, and it
    // must not also be able to delete a track.
    {"transport.play", Scope::Transport},
    {"transport.stop", Scope::Transport},
    {"transport.setRecording", Scope::Transport},
    {"transport.setLoopEnabled", Scope::Transport},
    {"transport.setMetronomeEnabled", Scope::Transport},
    {"transport.seek", Scope::Transport},
    {"transport.seekRelative", Scope::Transport},

    // Clip launching. Neither editing nor the timeline transport: a
    // performance controller firing scenes changes no project content and
    // does not move the playhead.
    {"session.launchClip", Scope::Session},
    {"session.stopClip", Scope::Session},
    {"session.stopTrack", Scope::Session},
    {"session.stopAll", Scope::Session},
    {"session.launchScene", Scope::Session},
    {"session.returnToArrangement", Scope::Session},
    {"session.armSlotRecording", Scope::Session},
    {"session.beginSlotRecording", Scope::Session},
    {"session.stopSlotRecording", Scope::Session},
    {"session.beginPerformanceCapture", Scope::Session},
    {"session.stopPerformanceCapture", Scope::Session},

    // Physical MIDI ports. The scope existed before any operation did
    // (#1860); these are the operations it was declared for.
    {"midi.send", Scope::HardwareMidi},
    {"midi.sendSysEx", Scope::HardwareMidi},
    {"batch.apply", Scope::Edit},
    {"history.undo", Scope::Edit},
    {"history.redo", Scope::Edit},
    {"history.applyStep", Scope::Edit},
    {"proposals.propose", Scope::Edit},
};

}  // namespace

std::span<const ScopePolicy> writeScopePolicy() {
    return kWriteScopes;
}

}  // namespace magda::remote
