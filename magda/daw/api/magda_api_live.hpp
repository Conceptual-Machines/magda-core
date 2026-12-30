// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "alias_api_live.hpp"
#include "automation_api_live.hpp"
#include "clip_api_live.hpp"
#include "device_api_live.hpp"
#include "focused_api_live.hpp"
#include "groove_api_live.hpp"
#include "magda_api.hpp"
#include "midi_api_live.hpp"
#include "plugin_api_live.hpp"
#include "project_api_live.hpp"
#include "selection_api_live.hpp"
#include "session_api_live.hpp"
#include "track_api_live.hpp"
#include "transport_api_live.hpp"
#include "undo_api_live.hpp"
#include "view_api_live.hpp"

namespace magda {

class MidiBridge;

/// Live implementation: every sub-interface forwards to the matching MAGDA singleton.
class MagdaApiLive : public MagdaApi {
  public:
    SelectionApi& selection() override {
        return selection_;
    }
    AutomationApi& automation() override {
        return automation_;
    }
    AliasApi& aliases() override {
        return aliases_;
    }
    TrackApi& tracks() override {
        return tracks_;
    }
    ClipApi& clips() override {
        return clips_;
    }
    SessionApi& session() override {
        return session_;
    }
    ProjectApi& project() override {
        return project_;
    }
    UndoApi& undo() override {
        return undo_;
    }
    MidiApi& midi() override {
        return midi_;
    }
    TransportApi& transport() override {
        return transport_;
    }
    FocusedApi& focused() override {
        return focused_;
    }
    PluginApi& plugins() override {
        return plugins_;
    }
    DeviceApi& devices() override {
        return devices_;
    }
    GrooveApi& grooves() override {
        return grooves_;
    }
    ViewApi& view() override {
        return view_;
    }

    /** Wire the MidiBridge into the live MidiApi. Owned externally by the
     *  engine wrapper; safe to leave unset in headless tests. */
    void setMidiBridge(MidiBridge* bridge) {
        midi_.setMidiBridge(bridge);
    }

    void setDefaultMidiOutputPort(const juce::String& port) {
        midi_.setDefaultOutputPort(port);
    }

    /** Wire tempo writes through the owning engine before ProjectInfo is updated. */
    void setProjectTempoWriter(std::function<void(double)> writer) {
        project_.setEngineTempoWriter(std::move(writer));
    }

    /** Wire time-signature writes through the owning engine before ProjectInfo is updated. */
    void setProjectTimeSignatureWriter(std::function<void(int, int)> writer) {
        project_.setEngineTimeSignatureWriter(std::move(writer));
    }

    /** Wire loop-range writes through the owning engine before ProjectInfo is updated. */
    void setProjectLoopRangeWriter(std::function<void(double, double)> writer) {
        project_.setEngineLoopRangeWriter(std::move(writer));
    }

    /** Wire an opened project's loop on/off through the owning engine. */
    void setProjectLoopEnabledWriter(std::function<void(bool)> writer) {
        project_.setEngineLoopEnabledWriter(std::move(writer));
    }

    /** Wire an opened, new or closed project's timeline through the UI's timeline controller. */
    void setProjectRestorer(std::function<void(const ProjectInfo&)> restore) {
        project_.setProjectRestorer(std::move(restore));
    }

    /** Wire the owning engine's tempo map, read on each call. */
    void setProjectTempoMap(std::function<const TempoMap*()> getter) {
        project_.setEngineTempoMap(std::move(getter));
    }

    /** Wire transport dispatchers through TimelineController in the application,
     *  or through engine callbacks when no window is attached. */
    void setTransportPlayDispatcher(TransportApiLive::TransportFn fn) {
        transport_.setPlayDispatcher(std::move(fn));
    }
    void setTransportStopDispatcher(TransportApiLive::TransportFn fn) {
        transport_.setStopDispatcher(std::move(fn));
    }
    void setTransportLoopDispatcher(std::function<void(bool)> fn) {
        transport_.setLoopDispatcher(std::move(fn));
    }
    void setTransportMetronomeDispatcher(std::function<void(bool)> fn) {
        transport_.setMetronomeDispatcher(std::move(fn));
    }
    void setTransportSeekDispatcher(std::function<void(double)> fn) {
        transport_.setSeekDispatcher(std::move(fn));
    }
    void setTransportRecordDispatcher(std::function<void(bool)> fn) {
        transport_.setRecordDispatcher(std::move(fn));
    }
    void setTransportEngineState(TransportApiLive::EngineState state) {
        transport_.setEngineState(std::move(state));
    }
    void notifyTransportStateChanged() {
        transport_.notifyStateChanged();
    }
    void setProjectLoopRangeDispatcher(std::function<void(double, double)> fn) {
        project_.setLoopRangeDispatcher(std::move(fn));
    }
    void setProjectMeterDispatchers(std::function<void(double)> tempo,
                                    std::function<void(int, int)> timeSignature,
                                    ProjectApiLive::TimeSignatureChangesFn timeSignatureChanges) {
        project_.setMeterDispatchers(std::move(tempo), std::move(timeSignature),
                                     std::move(timeSignatureChanges));
    }
    /** The arrangement image and window capture, which need the app's UI (#3699). */
    void setViewHooks(ViewApiLive::TimelineFn timeline, ViewApiLive::CaptureFn capture) {
        view_.setHooks(std::move(timeline), std::move(capture));
    }
    void setClipImageHook(ViewApiLive::ClipImageFn clipImage) {
        view_.setClipImageHook(std::move(clipImage));
    }

    void setProjectMarkersAccess(std::function<std::vector<ProjectTimelineMarker>()> read,
                                 std::function<void(std::vector<ProjectTimelineMarker>)> write) {
        project_.setMarkersAccess(std::move(read), std::move(write));
    }

  private:
    SelectionApiLive selection_;
    AutomationApiLive automation_;
    AliasApiLive aliases_;
    TrackApiLive tracks_;
    ClipApiLive clips_;
    SessionApiLive session_;
    ProjectApiLive project_;
    UndoApiLive undo_;
    MidiApiLive midi_;
    TransportApiLive transport_;
    FocusedApiLive focused_;
    PluginApiLive plugins_;
    DeviceApiLive devices_;
    GrooveApiLive grooves_;
    ViewApiLive view_;
};

}  // namespace magda
