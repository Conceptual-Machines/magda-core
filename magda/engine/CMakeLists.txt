# MAGDA native audio engine (epic #1882).
#
# Dark target: nothing in the app links it yet. It is built on every configure
# so it cannot rot, and it is deliberately isolated: the C++ standard library,
# JUCE headers, the MAGDA model layer and a short list of vendored DSP
# libraries it owns copies of (Signalsmith Stretch, SoundTouch) and the SDK core. No
# Tracktion Engine, no UI, no app services. The boundary check below enforces
# that at configure time rather than leaving it to review.

add_library(magda_engine STATIC
    clip/ClipSnapshot.cpp
    clip/ClipSnapshotCompiler.cpp
    clip/ClipSnapshotDump.cpp
    clip/ClipAudioSource.cpp
    clip/ClipMidiSource.cpp
    clip/MidiClipCompiler.cpp
    clip/MidiEventList.cpp
    clip/ClipStreamFeed.cpp
    clip/ClipStretcher.cpp
    clip/ClipVoice.cpp
    trace/PlaybackTrace.cpp
    clip/ClipVoicePool.cpp
    clip/EventPlacement.cpp
    clip/FadeCurves.cpp
    clip/WarpMap.cpp
    clip/ClipSnapshot.hpp
    clip/ClipSnapshotCompiler.hpp
    clip/ClipSnapshotDump.hpp
    clip/ClipSnapshotFeed.hpp
    clip/ClipAudioSource.hpp
    clip/ClipMidiSource.hpp
    clip/SessionPlayback.hpp
    clip/ActiveNoteList.hpp
    clip/MidiClipCompiler.hpp
    clip/MidiEventList.hpp
    clip/ClipStreamFeed.hpp
    clip/ClipStretcher.hpp
    clip/ClipVoice.hpp
    clip/ClipVoicePool.hpp
    clip/EventPlacement.hpp
    clip/FadeCurves.hpp
    clip/WarpMap.hpp
    plan/RenderPlan.cpp
    plan/RackNesting.cpp
    plan/PlanCompiler.cpp
    plan/PlanDiff.cpp
    plan/PlanCrossfade.cpp
    plan/PlanHandoff.cpp
    plan/PlanDump.cpp
    plan/PlanDiffDump.cpp
    plan/RenderPlan.hpp
    plan/RackNesting.hpp
    plan/PlanCompiler.hpp
    plan/PlanDiff.hpp
    plan/PlanCrossfade.hpp
    plan/PlanDump.hpp
    plan/PlanDiffDump.hpp
    plan/TrackRouting.hpp
    exec/HandoffRing.cpp
    exec/RenderAhead.cpp
    exec/ResidentBuffers.cpp
    exec/RenderLoad.cpp
    exec/RenderProbe.cpp
    exec/AheadLaunches.cpp
    exec/PlanExecutor.cpp
    exec/ParallelPlanExecutor.cpp
    exec/BlockProfile.cpp
    exec/RenderThreadPool.cpp
    exec/RealtimePriority.cpp
    exec/PowerThrottling.cpp
    exec/PlanLayout.cpp
    exec/PlanLayoutDump.cpp
    exec/PlanValues.cpp
    exec/BandSplitter.cpp
    exec/ChokeGate.cpp
    exec/HitRouter.cpp
    exec/NoteDelayLine.cpp
    exec/ModulationLiveness.cpp
    exec/RuntimeStateStore.cpp
    exec/EngineSession.cpp
    exec/OfflineRender.cpp
    exec/PlanExecutor.hpp
    exec/PlanLayout.hpp
    exec/BandSplitter.hpp
    exec/ChokeGate.hpp
    exec/HitRouter.hpp
    exec/NoteDelayLine.hpp
    exec/KeyFilter.hpp
    exec/PlanLayoutDump.hpp
    exec/PlanValues.hpp
    exec/PlanBindings.hpp
    exec/EngineDevice.hpp
    exec/NoteFractions.hpp
    exec/RenderContext.hpp
    exec/RuntimeStateStore.hpp
    exec/EngineSession.hpp
    exec/OfflineRender.hpp
    param/ParamSpec.cpp
    param/ParamBlock.cpp
    param/ParamKey.cpp
    param/ParamResolve.cpp
    param/ParamTable.cpp
    param/ParamTableCompiler.cpp
    param/ParamTableDump.cpp
    param/ModBridge.cpp
    param/ModSources.cpp
    param/ModRuntime.cpp
    param/ParamSpec.hpp
    param/ParamBlock.hpp
    param/ParamKey.hpp
    param/ParamResolve.hpp
    param/ParamTable.hpp
    param/ParamTableCompiler.hpp
    param/ParamTableDump.hpp
    param/ModBridge.hpp
    param/ModSources.hpp
    param/ModRuntime.hpp
    tap/MeasureTap.cpp
    tap/MeasureTap.hpp
    tap/MidiActivityTap.hpp
    tap/NoteOnTap.hpp
    tap/RecordTap.cpp
    tap/RecordTap.hpp
    tap/TrackInputTap.cpp
    tap/TrackInputTap.hpp
    tap/TrackMidiTap.cpp
    tap/TrackMidiTap.hpp
    launch/FollowActions.cpp
    launch/FollowActions.hpp
    launch/LaunchHandle.cpp
    launch/LaunchHandle.hpp
    launch/LaunchRequests.hpp
    launch/SlotRuns.hpp
    launch/SessionCapture.cpp
    launch/SessionCapture.hpp
    launch/SessionLauncher.cpp
    launch/SessionLauncher.hpp
    transport/TempoMap.cpp
    transport/TransportClock.cpp
    transport/ClickGenerator.cpp
    transport/MidiClockOut.cpp
    transport/TempoMap.hpp
    transport/TransportState.hpp
    transport/TimeDomains.hpp
    transport/TransportClock.hpp
    transport/ClickGenerator.hpp
    transport/MidiClockOut.hpp
    analysis/TransientDetector.cpp
    analysis/TransientDetector.hpp
    insert/InsertCaptureSession.cpp
    insert/InsertCapturePlayback.cpp
    insert/InsertCapture.hpp
    insert/InsertCaptureSession.hpp
    insert/InsertCapturePlayback.hpp
    io/AudioFileReader.cpp
    io/AudioFileMetadata.hpp
    io/AudioFileSink.cpp
    io/AudioFileSink.hpp
    io/Mp3AudioFormat.cpp
    io/Mp3AudioFormat.hpp
    io/LiveInput.cpp
    io/LiveInput.hpp
    io/LiveInsert.cpp
    io/LiveInsert.hpp
    io/LiveOutput.hpp
    io/LiveRouting.hpp
    io/PcmQuantiser.cpp
    io/PcmQuantiser.hpp
    io/SourceLoopInfo.cpp
    io/SourceLoopInfo.hpp
    io/PrefetchStream.cpp
    io/PrefetchThread.cpp
    io/CaptureHistory.cpp
    io/CaptureRing.cpp
    io/MidiTakeRecorder.cpp
    io/RecordStream.cpp
    io/RecordThread.cpp
    io/TakeFileSink.cpp
    io/TakeRecorder.cpp
    io/SourceReaders.cpp
    io/StreamingAudioSource.cpp
    io/FileAudioSource.cpp
    io/AudioFileReader.hpp
    io/ClipPlacement.hpp
    io/PrefetchStream.hpp
    io/PrefetchThread.hpp
    io/CaptureHistory.hpp
    io/CaptureRing.hpp
    io/MidiTakeRecorder.hpp
    io/RecordDrain.hpp
    io/RecordStream.hpp
    io/RecordThread.hpp
    io/RecordingFeed.hpp
    io/TakeFileSink.hpp
    io/TakeNotes.hpp
    io/TakePasses.hpp
    io/TakeRecorder.hpp
    io/SourceReaders.hpp
    io/StreamingAudioSource.hpp
    io/FileAudioSource.hpp
)
add_library(magda::engine ALIAS magda_engine)

target_compile_features(magda_engine PUBLIC cxx_std_23)

# dlopen, for rtkit's D-Bus client in exec/RealtimePriority.cpp.
target_link_libraries(magda_engine PRIVATE ${CMAKE_DL_LIBS})

# Off in every shipped build: it writes to the log from the message thread (#3368).
option(MAGDA_RENDER_PROBE "Log render ops the OS paused partway through" OFF)
target_compile_definitions(magda_engine PRIVATE MAGDA_RENDER_PROBE=$<BOOL:${MAGDA_RENDER_PROBE}>)

# magda_types carries the model-layer headers and publishes magda/daw as its
# include root, so engine sources resolve "core/<model>.hpp".
target_link_libraries(magda_engine PUBLIC magda_types)

target_include_directories(magda_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# farbot (MIT) comes from the SDK, which vendors it header-only; the SDK core
# also supplies the lock-free taps and the audio buffer view.
#
# Standing rule for the engine: nothing real-time-concurrent is hand-rolled.
target_link_libraries(magda_engine PUBLIC magda::sdk_core)

# The render pool's ready queue and worker semaphore (#2786): rigtorp MPMCQueue
# (MIT) and moodycamel LightweightSemaphore (Simplified BSD / zlib). Header-only.
target_include_directories(magda_engine PUBLIC ${CMAKE_SOURCE_DIR}/third_party/rigtorp/include
                                               ${CMAKE_SOURCE_DIR}/third_party/moodycamel/include)

# The two stretch engines (#2037). Signalsmith Stretch is header-only and MIT;
# SoundTouch is LGPL-2.1 and its own static target, which is what keeps it
# replaceable (third_party/soundtouch/SOURCES.md). Both are vendored under
# third_party/, since the boundary check below forbids reaching into Tracktion.
#
# SYSTEM so their warnings are theirs rather than ours.
target_include_directories(magda_engine SYSTEM PRIVATE
    ${CMAKE_SOURCE_DIR}/third_party/signalsmith-stretch)
target_link_libraries(magda_engine PRIVATE soundtouch)

# libmp3lame (LGPL-2.0-or-later), behind io/Mp3AudioFormat (#3033). Its own static
# target for the same reason as SoundTouch (third_party/lame/SOURCES.md).
target_link_libraries(magda_engine PRIVATE magda::mp3lame)

# Borrow JUCE's headers and defines without linking the modules: the model
# headers name juce::String and juce::Colour, the executor renders into
# juce::AudioBuffer / juce::dsp::AudioBlock and passes juce::MidiBuffer around,
# and those modules' unity sources are already compiled once in magda_daw, so
# the undefined symbols resolve at the final link instead of duplicating those
# objects here. Same arrangement magda_types uses.
#
# PUBLIC rather than PRIVATE: the executor's headers name those types, so
# anything linking magda_engine (the tests, and eventually the app) has to see
# them too.
set(MAGDA_ENGINE_JUCE_MODULES
    juce::juce_core
    juce::juce_graphics
    juce::juce_audio_basics
    juce::juce_audio_formats  # juce_dsp's own dependency, headers only
    juce::juce_dsp)

foreach(_juce_module IN LISTS MAGDA_ENGINE_JUCE_MODULES)
    target_include_directories(magda_engine PUBLIC
        $<TARGET_PROPERTY:${_juce_module},INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(magda_engine PUBLIC
        $<TARGET_PROPERTY:${_juce_module},INTERFACE_COMPILE_DEFINITIONS>)
endforeach()

# --- Dependency boundary check -----------------------------------------------
#
# Angle-bracket includes may name the standard library or JUCE, never Tracktion
# Engine. Quoted includes may only reach the model layer ("core/...") or the
# engine's own headers.

set(MAGDA_ENGINE_ALLOWED_QUOTED_PREFIXES
    "core/" "clip/" "param/" "plan/" "exec/" "transport/" "io/" "tap/" "analysis/"
    "launch/" "insert/" "trace/")

file(GLOB_RECURSE MAGDA_ENGINE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp")

foreach(_engine_source ${MAGDA_ENGINE_SOURCES})
    file(RELATIVE_PATH _engine_relative "${CMAKE_SOURCE_DIR}" "${_engine_source}")
    file(STRINGS "${_engine_source}" _engine_includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")

    foreach(_include_line ${_engine_includes})
        string(REGEX REPLACE "^[ \t]*#[ \t]*include[ \t]*[<\"]([^>\"]+)[>\"].*$" "\\1"
            _included_header "${_include_line}")

        if(_included_header MATCHES "^tracktion")
            message(FATAL_ERROR
                "\n"
                "Native engine boundary violation in ${_engine_relative}:\n"
                "    includes \"${_included_header}\"\n"
                "The engine is built to replace Tracktion Engine and must never depend on it.\n")
        endif()

        if(_include_line MATCHES "#[ \t]*include[ \t]*\"")
            set(_include_allowed FALSE)
            foreach(_allowed_prefix ${MAGDA_ENGINE_ALLOWED_QUOTED_PREFIXES})
                if(_included_header MATCHES "^${_allowed_prefix}")
                    set(_include_allowed TRUE)
                endif()
            endforeach()

            if(NOT _include_allowed)
                message(FATAL_ERROR
                    "\n"
                    "Native engine boundary violation in ${_engine_relative}:\n"
                    "    includes \"${_included_header}\"\n"
                    "The engine may only include the model layer (core/) and its own headers.\n")
            endif()
        endif()
    endforeach()
endforeach()
