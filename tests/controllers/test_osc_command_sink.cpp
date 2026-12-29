// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <memory>
#include <vector>

#include "MockMagdaApi.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/osc_command_sink_live.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/audio/controllers/ControllerParamWriter.hpp"
#include "magda/daw/core/ControlTarget.hpp"
#include "magda/daw/core/MixerStripOrder.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/TrackPropertyCommands.hpp"
#include "magda/daw/core/UndoManager.hpp"

using namespace magda;
using namespace magda::osc;
using Catch::Approx;

namespace {

/// Captures level writes instead of touching the engine. The mapping from a
/// normalized value to a real gain is the writer's job and is covered where the
/// writer is; what matters here is that the right target got the right value.
class RecordingParamWriter : public ControllerParamWriter {
  public:
    struct Write {
        ControlTarget target;
        float value = 0.0f;
    };

    void write(const ResolveResult& resolved, float value) override {
        writes.push_back({resolved.target, value});
    }

    std::vector<Write> writes;
};

struct Fixture {
    Fixture() {
        auto owned = std::make_unique<RecordingParamWriter>();
        writer = owned.get();
        sink = std::make_unique<OscCommandSinkLive>(api, service, std::move(owned));
    }

    /// Adds a track at the end of the mixer, visible by default.
    TrackId addTrack(const juce::String& name, bool visibleInMix = true) {
        TrackInfo track;
        track.id = nextId++;
        track.name = name;
        track.viewSettings.setVisible(ViewMode::Mix, visibleInMix);
        api.tracks_.tracks.push_back(track);
        return track.id;
    }

    TrackInfo* track(TrackId id) {
        for (auto& t : api.tracks_.tracks)
            if (t.id == id)
                return &t;
        return nullptr;
    }

    void apply(OscCommandKind kind, int index = 0, float value = 0.0f, int subIndex = 0) {
        sink->apply(OscCommand{kind, index, subIndex}, value);
    }

    /// What the latest undo step asks the Remote API for. The mock records commands without
    /// running them.
    juce::var lastStep(const char* field) const {
        REQUIRE_FALSE(api.undo_.commands.empty());
        const auto form = api.undo_.commands.back()->editForm();
        REQUIRE(form.has_value());
        REQUIRE(form->forward.size() == 1);
        return form->forward.front().params[field];
    }

    /// Long enough after the last write that every gesture has ended.
    void liftFingers() {
        sink->gestures().finishQuiet(juce::Time::getMillisecondCounter() +
                                     OscFaderGestures::kQuietMs);
    }

    const remote::ScopedMessageThreadAssertionDisabler noMessageThread;
    test::MockMagdaApi api;
    remote::RemoteApiService service{api};
    RecordingParamWriter* writer = nullptr;
    std::unique_ptr<OscCommandSinkLive> sink;
    TrackId nextId = 1;
};

}  // namespace

// ============================================================================
// Transport
// ============================================================================

TEST_CASE("Transport commands reach the facade", "[osc][sink]") {
    Fixture f;

    f.apply(OscCommandKind::TransportPlay, 0, 1.0f);
    REQUIRE(f.api.transport_.playing);

    f.apply(OscCommandKind::TransportStop, 0, 1.0f);
    REQUIRE_FALSE(f.api.transport_.playing);

    f.apply(OscCommandKind::TransportPosition, 0, 32.5f);
    REQUIRE(f.api.transport_.positionBeats == Approx(32.5));

    f.apply(OscCommandKind::TransportTempo, 0, 174.0f);
    REQUIRE(f.api.project_.info.tempo == Approx(174.0));
}

TEST_CASE("Transport toggles set from a value and flip without one", "[osc][sink]") {
    Fixture f;

    f.apply(OscCommandKind::TransportLoop, 0, 1.0f);
    REQUIRE(f.api.transport_.loopEnabled);
    f.apply(OscCommandKind::TransportLoop, 0, 0.0f);
    REQUIRE_FALSE(f.api.transport_.loopEnabled);

    // A momentary button sends no argument at all; the state has to flip from
    // whatever it currently is rather than latching one way.
    f.apply(OscCommandKind::TransportLoop, 0, kOscToggleRequest);
    REQUIRE(f.api.transport_.loopEnabled);
    f.apply(OscCommandKind::TransportLoop, 0, kOscToggleRequest);
    REQUIRE_FALSE(f.api.transport_.loopEnabled);

    f.apply(OscCommandKind::TransportRecord, 0, kOscToggleRequest);
    REQUIRE(f.api.transport_.recording);
}

// ============================================================================
// Track addressing
// ============================================================================

TEST_CASE("Track numbers are mixer positions, not ids", "[osc][sink]") {
    Fixture f;
    const auto first = f.addTrack("Drums");
    const auto second = f.addTrack("Bass");
    const auto third = f.addTrack("Keys");

    f.apply(OscCommandKind::TrackVolume, 1, 0.5f);
    f.apply(OscCommandKind::TrackVolume, 3, 0.9f);

    REQUIRE(f.writer->writes.size() == 2);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == first);
    REQUIRE(f.writer->writes[1].target.devicePath.trackId == third);
    REQUIRE(second != INVALID_TRACK_ID);
}

TEST_CASE("Deleting a track renumbers the ones after it", "[osc][sink]") {
    // The reason positions are the public namespace at all: ids are sparse
    // after a delete, and a template's eight faders are not.
    Fixture f;
    f.addTrack("Drums");
    const auto second = f.addTrack("Bass");
    const auto third = f.addTrack("Keys");

    f.api.tracks_.tracks.erase(f.api.tracks_.tracks.begin());  // delete "Drums"

    f.apply(OscCommandKind::TrackVolume, 1, 0.5f);
    f.apply(OscCommandKind::TrackVolume, 2, 0.5f);

    REQUIRE(f.writer->writes.size() == 2);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == second);
    REQUIRE(f.writer->writes[1].target.devicePath.trackId == third);
}

TEST_CASE("Tracks hidden in the mixer take no position", "[osc][sink]") {
    // A fader that appeared to do nothing because it landed on a strip the
    // user cannot see would be indistinguishable from a broken template.
    Fixture f;
    f.addTrack("Drums");
    f.addTrack("Hidden", /*visibleInMix*/ false);
    const auto visible = f.addTrack("Keys");

    f.apply(OscCommandKind::TrackVolume, 2, 0.5f);

    REQUIRE(f.writer->writes.size() == 1);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == visible);
}

TEST_CASE("Aux returns take no position among the strips", "[osc][sink]") {
    // The mixer draws aux returns in their own section, so an aux mid-list must
    // not consume a fader - otherwise every strip after it drives the track one
    // to the left of the one the user is looking at.
    Fixture f;
    f.addTrack("Drums");
    auto& aux = f.api.tracks_.tracks.emplace_back();
    aux.id = f.nextId++;
    aux.name = "Reverb";
    aux.type = TrackType::Aux;
    aux.viewSettings.setVisible(ViewMode::Mix, true);
    const auto keys = f.addTrack("Keys");

    f.apply(OscCommandKind::TrackVolume, 2, 0.5f);

    REQUIRE(f.writer->writes.size() == 1);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == keys);
}

TEST_CASE("The chord track has the first position and a separator has none", "[osc][sink]") {
    // A fader lands on the strip the user sees at that position, and the chord
    // strip is the first one wherever it sits in the track list (#3228).
    Fixture f;
    const auto drums = f.addTrack("Drums");
    const auto chord = f.addTrack("Chords");
    f.track(chord)->type = TrackType::Chord;
    const auto separator = f.addTrack("");
    f.track(separator)->type = TrackType::Separator;
    const auto keys = f.addTrack("Keys");

    f.apply(OscCommandKind::TrackVolume, 1, 0.5f);
    f.apply(OscCommandKind::TrackVolume, 2, 0.5f);
    f.apply(OscCommandKind::TrackVolume, 3, 0.5f);
    f.apply(OscCommandKind::TrackVolume, 4, 0.5f);

    REQUIRE(f.writer->writes.size() == 3);
    CHECK(f.writer->writes[0].target.devicePath.trackId == chord);
    CHECK(f.writer->writes[1].target.devicePath.trackId == drums);
    CHECK(f.writer->writes[2].target.devicePath.trackId == keys);
}

TEST_CASE("The section beside the master holds the aux returns and the chord leads the strips",
          "[osc][sink]") {
    // Wherever each sits in the track list.
    Fixture f;
    const auto drums = f.addTrack("Drums");
    const auto firstAux = f.addTrack("Reverb");
    f.track(firstAux)->type = TrackType::Aux;
    const auto chord = f.addTrack("Chords");
    f.track(chord)->type = TrackType::Chord;
    const auto secondAux = f.addTrack("Delay");
    f.track(secondAux)->type = TrackType::Aux;
    const auto hiddenAux = f.addTrack("Hidden");
    f.track(hiddenAux)->type = TrackType::Aux;
    f.track(hiddenAux)->viewSettings.setVisible(ViewMode::Mix, false);

    const auto& tracks = f.api.tracks_.tracks;
    CHECK(pinnedStripOrder(tracks, ViewMode::Mix) == std::vector<TrackId>{firstAux, secondAux});
    CHECK(mixerStripOrder(tracks, ViewMode::Mix) == std::vector<TrackId>{chord, drums});
}

TEST_CASE("Children of a collapsed group take no position", "[osc][sink]") {
    // The mixer is not drawing them, so a fader landing on one is the "appears
    // to do nothing" case this addressing exists to avoid.
    Fixture f;
    const auto group = f.addTrack("Bus");
    f.track(group)->type = TrackType::Group;
    f.track(group)->viewSettings.setCollapsed(ViewMode::Mix, true);

    const auto child = f.addTrack("Kick");
    f.track(child)->parentId = group;
    f.track(group)->childIds.push_back(child);

    const auto after = f.addTrack("Keys");

    // Strip 1 is the group itself; strip 2 skips its hidden child.
    f.apply(OscCommandKind::TrackVolume, 1, 0.5f);
    f.apply(OscCommandKind::TrackVolume, 2, 0.5f);

    REQUIRE(f.writer->writes.size() == 2);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == group);
    REQUIRE(f.writer->writes[1].target.devicePath.trackId == after);

    // Expanded, the child is a strip again and everything after it shifts.
    f.writer->writes.clear();
    f.track(group)->viewSettings.setCollapsed(ViewMode::Mix, false);
    f.apply(OscCommandKind::TrackVolume, 2, 0.5f);

    REQUIRE(f.writer->writes.size() == 1);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == child);
}

TEST_CASE("A position with no track behind it is ignored", "[osc][sink]") {
    // A sixteen-strip template pointed at a two-track project drives two
    // faders rather than failing.
    Fixture f;
    f.addTrack("Drums");

    f.apply(OscCommandKind::TrackVolume, 9, 0.5f);
    f.apply(OscCommandKind::TrackMute, 9, 1.0f);

    REQUIRE(f.writer->writes.empty());
    REQUIRE(f.api.tracks_.muteWrites.empty());
}

// ============================================================================
// Track controls
// ============================================================================

TEST_CASE("Volume and pan become level writes on the right target", "[osc][sink]") {
    Fixture f;
    const auto id = f.addTrack("Drums");

    f.apply(OscCommandKind::TrackVolume, 1, 0.62f);
    f.apply(OscCommandKind::TrackPan, 1, 0.25f);

    REQUIRE(f.writer->writes.size() == 2);
    REQUIRE(f.writer->writes[0].target.kind == ControlTarget::Kind::TrackVolume);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == id);
    REQUIRE(f.writer->writes[0].value == Approx(0.62f));
    REQUIRE(f.writer->writes[1].target.kind == ControlTarget::Kind::TrackPan);
    REQUIRE(f.writer->writes[1].value == Approx(0.25f));
}

TEST_CASE("Mute and solo set from a value and flip without one", "[osc][sink]") {
    Fixture f;
    const auto id = f.addTrack("Drums");

    f.apply(OscCommandKind::TrackMute, 1, 1.0f);
    REQUIRE(f.api.undo_.commands.size() == 1);
    REQUIRE(static_cast<int>(f.lastStep("trackId")) == id);
    REQUIRE(static_cast<bool>(f.lastStep("muted")));

    // The flip reads the state off the track it is addressing, so seed it.
    f.track(id)->muted = true;
    f.apply(OscCommandKind::TrackMute, 1, kOscToggleRequest);
    REQUIRE(f.api.undo_.commands.size() == 2);
    REQUIRE_FALSE(static_cast<bool>(f.lastStep("muted")));

    f.apply(OscCommandKind::TrackSolo, 1, kOscToggleRequest);
    REQUIRE(f.api.undo_.commands.size() == 3);
    REQUIRE(static_cast<bool>(f.lastStep("soloed")));

    // Nobody's name is on the step: the surface is under the user's own hand.
    REQUIRE(f.api.undo_.compoundAuthors.back().isEmpty());
}

TEST_CASE("Record arm goes through the Remote API's own check", "[osc][sink]") {
    Fixture f;
    const auto audio = f.addTrack("Vocal");
    const auto group = f.addTrack("Drums");
    f.track(group)->type = TrackType::Group;

    f.apply(OscCommandKind::TrackArm, 1, 1.0f);
    REQUIRE(f.api.undo_.commands.size() == 1);
    REQUIRE(static_cast<int>(f.lastStep("trackId")) == audio);
    REQUIRE(static_cast<bool>(f.lastStep("recordArmed")));

    f.apply(OscCommandKind::TrackArm, 2, 1.0f);
    REQUIRE(f.api.undo_.commands.size() == 1);
}

// ============================================================================
// Session
// ============================================================================

TEST_CASE("Clips launch by mixer position and scene number", "[osc][sink]") {
    Fixture f;
    f.addTrack("Drums");
    const auto bass = f.addTrack("Bass");
    ClipInfo clip;
    clip.id = 42;
    clip.trackId = bass;
    f.api.clips_.clips[clip.id] = clip;
    f.api.session_.slots[{bass, 2}] = clip.id;

    f.apply(OscCommandKind::ClipLaunch, 2, 1.0f, /*scene*/ 3);
    REQUIRE(f.api.session_.launchedClips == std::vector<ClipId>{42});

    f.apply(OscCommandKind::ClipLaunch, 2, 1.0f, /*scene*/ 1);  // an empty slot
    f.apply(OscCommandKind::ClipLaunch, 9, 1.0f, /*scene*/ 3);  // no such strip
    REQUIRE(f.api.session_.launchedClips.size() == 1);

    f.apply(OscCommandKind::TrackClipStop, 2, 1.0f);
    REQUIRE(f.api.session_.stoppedTracks == std::vector<TrackId>{bass});
}

TEST_CASE("Scenes launch by number, and only the ones the project has", "[osc][sink]") {
    Fixture f;
    f.api.project_.info.scenes = {{1, "Intro", 0}, {2, "Verse", 0}};

    f.apply(OscCommandKind::SceneLaunch, 2, 1.0f);
    f.apply(OscCommandKind::SceneLaunch, 3, 1.0f);
    REQUIRE(f.api.session_.launchedScenes == std::vector<int>{1});

    f.apply(OscCommandKind::SessionStop, 0, 1.0f);
    REQUIRE(f.api.session_.stopAllCalls == 1);
}

// ============================================================================
// Fader gestures
// ============================================================================

TEST_CASE("Two faders moved together are one undo step each", "[osc][sink]") {
    Fixture f;
    const auto first = f.addTrack("Drums");
    const auto second = f.addTrack("Bass");

    for (int step = 1; step <= 10; ++step) {
        f.apply(OscCommandKind::TrackVolume, 1, 0.05f * static_cast<float>(step));
        f.track(first)->volume = 0.05f * static_cast<float>(step);
        f.apply(OscCommandKind::TrackPan, 2, 0.05f * static_cast<float>(step));
        f.track(second)->pan = 0.05f * static_cast<float>(step);
    }
    REQUIRE(f.writer->writes.size() == 20);
    REQUIRE(f.api.undo_.commands.empty());

    // Still under the finger.
    f.sink->gestures().finishQuiet(juce::Time::getMillisecondCounter());
    REQUIRE(f.api.undo_.commands.empty());

    f.liftFingers();
    REQUIRE(f.api.undo_.commands.size() == 2);
    REQUIRE(static_cast<int>(f.lastStep("trackId")) == second);
    REQUIRE(static_cast<double>(f.lastStep("pan")) == Approx(0.5));

    f.liftFingers();
    REQUIRE(f.api.undo_.commands.size() == 2);
}

TEST_CASE("A fader put back where it started leaves no undo step", "[osc][sink]") {
    Fixture f;
    const auto id = f.addTrack("Drums");
    const float start = f.track(id)->volume;

    f.apply(OscCommandKind::TrackVolume, 1, 0.2f);
    f.track(id)->volume = 0.1f;
    f.apply(OscCommandKind::TrackVolume, 1, 0.7f);
    f.track(id)->volume = start;

    f.liftFingers();
    REQUIRE(f.api.undo_.commands.empty());
}

TEST_CASE("A tempo gesture undoes to where it started", "[osc][sink]") {
    Fixture f;
    f.api.project_.info.tempo = 120.0;
    f.apply(OscCommandKind::TransportTempo, 0, 130.0f);
    f.apply(OscCommandKind::TransportTempo, 0, 140.0f);
    f.liftFingers();

    REQUIRE(f.api.undo_.commands.size() == 1);
    REQUIRE(f.api.project_.info.tempo == Approx(140.0));
    f.api.undo_.commands.back()->undo();
    REQUIRE(f.api.project_.info.tempo == Approx(120.0));
}

TEST_CASE("Undo in the live model takes each surface control back", "[osc][sink]") {
    const remote::ScopedMessageThreadAssertionDisabler noMessageThread;
    auto& tracks = TrackManager::getInstance();
    auto& history = UndoManager::getInstance();
    tracks.clearAllTracks();
    history.clearHistory();

    MagdaApiLive api;
    remote::RemoteApiService service{api};
    OscCommandSinkLive sink{api, service, std::make_unique<DefaultControllerParamWriter>()};
    const auto id = tracks.createTrack("Drums", TrackType::Media);
    const float volume = tracks.getTrack(id)->volume;

    for (const float value : {0.6f, 0.4f, 0.2f}) {
        sink.apply({OscCommandKind::TrackVolume, 1, 0}, value);
        sink.apply({OscCommandKind::TrackPan, 1, 0}, value);
    }
    const float movedVolume = tracks.getTrack(id)->volume;
    const float movedPan = tracks.getTrack(id)->pan;
    REQUIRE(movedVolume != Approx(volume));
    REQUIRE(movedPan == Approx(-0.6f));
    sink.gestures().finishQuiet(juce::Time::getMillisecondCounter() + OscFaderGestures::kQuietMs);
    sink.apply({OscCommandKind::TrackMute, 1, 0}, 1.0f);
    REQUIRE(tracks.getTrack(id)->muted);

    REQUIRE(history.undo());
    REQUIRE_FALSE(tracks.getTrack(id)->muted);
    REQUIRE(tracks.getTrack(id)->pan == Approx(movedPan));
    REQUIRE(history.undo());
    REQUIRE(tracks.getTrack(id)->pan == Approx(0.0f));
    REQUIRE(tracks.getTrack(id)->volume == Approx(movedVolume));
    REQUIRE(history.undo());
    REQUIRE(tracks.getTrack(id)->volume == Approx(volume));
    REQUIRE_FALSE(history.canUndo());

    tracks.clearAllTracks();
    history.clearHistory();
}

TEST_CASE("Two moves of one fader are two undo steps", "[osc][sink]") {
    const remote::ScopedMessageThreadAssertionDisabler noMessageThread;
    auto& tracks = TrackManager::getInstance();
    auto& history = UndoManager::getInstance();
    tracks.clearAllTracks();
    history.clearHistory();

    MagdaApiLive api;
    remote::RemoteApiService service{api};
    OscCommandSinkLive sink{api, service, std::make_unique<DefaultControllerParamWriter>()};
    const auto id = tracks.createTrack("Drums", TrackType::Media);
    const float start = tracks.getTrack(id)->volume;
    const auto move = [&](float value) {
        sink.apply({OscCommandKind::TrackVolume, 1, 0}, value);
        sink.gestures().finishQuiet(juce::Time::getMillisecondCounter() +
                                    OscFaderGestures::kQuietMs);
        return tracks.getTrack(id)->volume;
    };

    const float first = move(0.6f);
    const float second = move(0.2f);
    REQUIRE(first != Approx(second));

    REQUIRE(history.undo());
    REQUIRE(tracks.getTrack(id)->volume == Approx(first));
    REQUIRE(history.undo());
    REQUIRE(tracks.getTrack(id)->volume == Approx(start));
    REQUIRE(history.redo());
    REQUIRE(tracks.getTrack(id)->volume == Approx(first));

    tracks.clearAllTracks();
    history.clearHistory();
}

TEST_CASE("A gesture does not outlive its project", "[osc][sink]") {
    Fixture f;
    const auto id = f.addTrack("Drums");
    f.apply(OscCommandKind::TrackVolume, 1, 0.2f);
    f.track(id)->volume = 0.1f;

    // The new project has a track with the same id, and nothing has flushed the change yet.
    f.service.projectReplaced();
    f.liftFingers();
    REQUIRE(f.api.undo_.commands.empty());

    // A value that lands while a project is loading belongs to neither.
    f.service.projectReplacementStarted();
    f.apply(OscCommandKind::TrackVolume, 1, 0.5f);
    f.track(id)->volume = 0.3f;
    f.service.projectReplaced();
    f.liftFingers();
    REQUIRE(f.api.undo_.commands.empty());

    // The same fader in the new project starts from the new project's value.
    f.apply(OscCommandKind::TrackVolume, 1, 0.6f);
    f.track(id)->volume = 0.4f;
    f.liftFingers();
    REQUIRE(f.api.undo_.commands.size() == 1);
}

TEST_CASE("A control the user is holding refuses the surface", "[osc][sink]") {
    Fixture f;
    const auto id = f.addTrack("Drums");
    f.api.project_.info.tempo = 120.0;
    f.api.automation_.held = {ControlTarget::trackVolume(id), ControlTarget::tempo()};

    f.apply(OscCommandKind::TrackVolume, 1, 0.2f);
    f.apply(OscCommandKind::TransportTempo, 0, 90.0f);
    REQUIRE(f.writer->writes.empty());
    REQUIRE(f.api.project_.info.tempo == Approx(120.0));

    f.apply(OscCommandKind::TrackPan, 1, 0.2f);
    REQUIRE(f.writer->writes.size() == 1);
}

TEST_CASE("Sends are addressed by position and written by bus", "[osc][sink]") {
    // Send 1 on the surface is the track's first send. Its aux bus number is
    // whatever the routing happens to have assigned, and that is what the
    // model writes through.
    Fixture f;
    const auto id = f.addTrack("Drums");
    f.track(id)->sends.push_back(SendInfo{/*busIndex*/ 4, 1.0f, false, INVALID_TRACK_ID});
    f.track(id)->sends.push_back(SendInfo{/*busIndex*/ 7, 1.0f, false, INVALID_TRACK_ID});

    f.apply(OscCommandKind::TrackSend, 1, 0.3f, /*subIndex*/ 2);

    REQUIRE(f.writer->writes.size() == 1);
    REQUIRE(f.writer->writes[0].target.kind == ControlTarget::Kind::SendLevel);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == id);
    REQUIRE(f.writer->writes[0].target.sendBusIndex == 7);
    REQUIRE(f.writer->writes[0].value == Approx(0.3f));
}

TEST_CASE("A send the track does not have is ignored", "[osc][sink]") {
    Fixture f;
    const auto id = f.addTrack("Drums");
    f.track(id)->sends.push_back(SendInfo{4, 1.0f, false, INVALID_TRACK_ID});

    f.apply(OscCommandKind::TrackSend, 1, 0.3f, /*subIndex*/ 3);

    REQUIRE(f.writer->writes.empty());
}

// ============================================================================
// Master and focused device
// ============================================================================

TEST_CASE("Master addresses reach the master strip", "[osc][sink]") {
    Fixture f;

    f.apply(OscCommandKind::MasterVolume, 0, 0.8f);
    f.apply(OscCommandKind::MasterPan, 0, 0.5f);

    REQUIRE(f.writer->writes.size() == 2);
    REQUIRE(f.writer->writes[0].target.kind == ControlTarget::Kind::TrackVolume);
    REQUIRE(f.writer->writes[0].target.devicePath.trackId == MASTER_TRACK_ID);
    REQUIRE(f.writer->writes[1].target.kind == ControlTarget::Kind::TrackPan);
    REQUIRE(f.writer->writes[1].target.devicePath.trackId == MASTER_TRACK_ID);
}

TEST_CASE("Focused macros are numbered from 1 on the wire", "[osc][sink]") {
    Fixture f;

    f.apply(OscCommandKind::FocusedMacro, 1, 0.4f);
    f.apply(OscCommandKind::FocusedMacro, 16, 0.9f);

    REQUIRE(f.api.focused_.macroWrites.size() == 2);
    REQUIRE(f.api.focused_.macroWrites[0].idx == 0);
    REQUIRE(f.api.focused_.macroWrites[0].value == Approx(0.4f));
    REQUIRE(f.api.focused_.macroWrites[1].idx == 15);
}

TEST_CASE("A seek argument no bar count can hold is bounded, not wrapped", "[osc][sink]") {
    // OSC is unauthenticated UDP, so the argument is whatever a packet says.
    // A float reaches 3.4e38 and lround is a domain error past the range of a long -
    // unspecified, and LONG_MIN for either sign on x86 and ARM, which would
    // send a huge *forward* seek to the start of the project.
    Fixture f;
    f.api.transport_.positionBeats = 64.0;
    f.api.transport_.beatsPerBar = 4.0;

    f.apply(OscCommandKind::TransportSeekBars, 0, 1.0e30f);
    REQUIRE(f.api.transport_.lastBarOffset == magda::TransportApi::kMaxBarOffset);
    REQUIRE(f.api.transport_.positionBeats > 64.0);

    f.api.transport_.positionBeats = 64.0;
    f.apply(OscCommandKind::TransportSeekBars, 0, -1.0e30f);
    REQUIRE(f.api.transport_.lastBarOffset == -magda::TransportApi::kMaxBarOffset);
    REQUIRE(f.api.transport_.positionBeats == Approx(0.0));
}

TEST_CASE("A non-finite seek argument moves nothing", "[osc][sink]") {
    // A clamp cannot catch NaN - every comparison against it is false, so it
    // would reach the same domain error the clamp exists to prevent.
    Fixture f;
    f.api.transport_.positionBeats = 32.0;

    for (const auto value :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
          -std::numeric_limits<float>::infinity()}) {
        f.apply(OscCommandKind::TransportSeekBars, 0, value);
        f.apply(OscCommandKind::TransportSeekBeats, 0, value);
        REQUIRE(f.api.transport_.positionBeats == Approx(32.0));
    }
}
