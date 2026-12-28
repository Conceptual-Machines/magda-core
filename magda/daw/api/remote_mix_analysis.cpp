// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <set>

#include "../audio/analysis/MaskingDetector.hpp"
#include "../audio/analysis/MixAnalysisInput.hpp"
#include "../core/Config.hpp"
#include "../core/MixAnalysisService.hpp"
#include "../core/TempoMap.hpp"
#include "../core/TrackInfo.hpp"
#include "../core/TrackManager.hpp"
#include "../core/TrackMeasurementManager.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_engine_jobs.hpp"
#include "remote_handlers.hpp"
#include "remote_jobs.hpp"
#include "track_api.hpp"
#include "transport_api.hpp"

namespace magda::remote::handlers {
namespace {

/// Below the job manager's 64 KiB result limit, so a large set gets a reason it can act on.
constexpr std::size_t kMaxResultBytes = 60 * 1024;
constexpr double kFullBandwidthRate = 44100.0;

double rounded(double value, int places) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

/// The bands under @p sampleRate's Nyquist; the rest measure nothing.
int measuredBands(double sampleRate) {
    int bands = 0;
    while (bands < daw::audio::kNumMaskingBands &&
           daw::audio::maskingBandEdgeHz(bands + 1) <= sampleRate / 2.0)
        ++bands;
    return bands;
}

juce::var trackJson(const MixAnalysisData::Track& track, int bands) {
    auto* object = new juce::DynamicObject();
    if (track.trackId >= 0)
        object->setProperty("trackId", track.trackId);
    object->setProperty("name", juce::String(track.name));
    object->setProperty("integratedLufs", rounded(track.integratedLufs, 1));
    object->setProperty("shortTermLufs", rounded(track.shortTermLufs, 1));
    object->setProperty("loudnessRange", track.loudnessRangeValid
                                             ? juce::var(rounded(track.loudnessRange, 1))
                                             : juce::var());
    object->setProperty("samplePeakDb", rounded(track.samplePeakDb, 1));
    object->setProperty("truePeakDb", track.truePeakValid ? juce::var(rounded(track.truePeakDb, 1))
                                                          : juce::var());
    object->setProperty("plr", rounded(track.plr, 1));
    object->setProperty("psr", rounded(track.psr, 1));
    object->setProperty("correlation", rounded(track.correlation, 2));
    object->setProperty("width", rounded(track.width, 2));
    object->setProperty("spectralCentroidHz", rounded(track.spectralCentroidHz, 0));
    object->setProperty("spectralFlatness", rounded(track.spectralFlatness, 2));
    object->setProperty("spectralRolloffHz", rounded(track.spectralRolloffHz, 0));

    auto* tonal = new juce::DynamicObject();
    for (std::size_t i = 0;
         i < track.tonalDb.size() && i < MixAnalysisData::Track::tonalBandLabels.size(); ++i)
        tonal->setProperty(juce::String(MixAnalysisData::Track::tonalBandLabels[i].data(),
                                        MixAnalysisData::Track::tonalBandLabels[i].size()),
                           rounded(track.tonalDb[i], 1));
    object->setProperty("tonalDb", juce::var(tonal));

    juce::Array<juce::var> bandsDb;
    for (int b = 0; b < bands && b < static_cast<int>(track.bandsDb.size()); ++b)
        bandsDb.add(rounded(track.bandsDb[static_cast<std::size_t>(b)], 1));
    object->setProperty("bandsDb", bandsDb);

    if (track.trackId >= 0) {
        juce::Array<juce::var> chain;
        for (const auto& device : track.chain)
            chain.add(juce::String(device));
        object->setProperty("chain", chain);
    }
    return juce::var(object);
}

struct MeasureShape {
    double startBeat = 0.0;
    double endBeat = 0.0;
    double sampleRate = 0.0;
};

juce::var resultJson(const MixAnalysisData& data, const MeasureShape& shape,
                     const TempoMap* tempo) {
    const int bands = measuredBands(shape.sampleRate);
    auto* out = new juce::DynamicObject();

    auto* range = new juce::DynamicObject();
    range->setProperty("startBeat", rounded(shape.startBeat, 4));
    range->setProperty("endBeat", rounded(shape.endBeat, 4));
    out->setProperty("range", juce::var(range));
    out->setProperty("sampleRate", shape.sampleRate);

    juce::Array<juce::var> edges;
    for (int edge = 0; edge <= bands; ++edge)
        edges.add(rounded(daw::audio::maskingBandEdgeHz(edge), 0));
    out->setProperty("bandEdgesHz", edges);

    if (data.master)
        out->setProperty("master", trackJson(*data.master, bands));

    juce::Array<juce::var> tracks;
    for (const auto& track : data.tracks)
        if (track.trackId >= 0)
            tracks.add(trackJson(track, bands));
    out->setProperty("tracks", tracks);

    juce::Array<juce::var> masking;
    const auto idOf = [&data](int index) {
        return index >= 0 && index < static_cast<int>(data.tracks.size())
                   ? data.tracks[static_cast<std::size_t>(index)].trackId
                   : -1;
    };
    for (const auto& pair : data.masking) {
        const auto a = idOf(pair.indexA);
        const auto b = idOf(pair.indexB);
        if (a < 0 || b < 0)
            continue;
        auto* object = new juce::DynamicObject();
        object->setProperty("trackIdA", a);
        object->setProperty("trackIdB", b);
        object->setProperty("loHz", rounded(pair.loHz, 0));
        object->setProperty("hiHz", rounded(pair.hiHz, 0));
        object->setProperty("severity", rounded(pair.severity, 2));
        masking.add(juce::var(object));
    }
    out->setProperty("masking", masking);

    // Segments are seconds into the render, which starts at the range's first beat.
    juce::Array<juce::var> timeline;
    const double startSeconds = tempo->beatToTime(shape.startBeat);
    for (const auto& segment : data.timeline) {
        auto* object = new juce::DynamicObject();
        object->setProperty("startBeat",
                            rounded(tempo->timeToBeat(startSeconds + segment.startSec), 3));
        object->setProperty("endBeat",
                            rounded(tempo->timeToBeat(startSeconds + segment.endSec), 3));
        object->setProperty("integratedLufs", rounded(segment.integratedLufs, 1));
        object->setProperty("spectralCentroidHz", rounded(segment.spectralCentroidHz, 0));
        object->setProperty("width", rounded(segment.width, 2));
        auto* tonal = new juce::DynamicObject();
        static constexpr const char* kTimelineBands[] = {"low", "mid", "high"};
        for (std::size_t i = 0; i < segment.tonalDb.size() && i < 3; ++i)
            tonal->setProperty(kTimelineBands[i], rounded(segment.tonalDb[i], 1));
        object->setProperty("tonalDb", juce::var(tonal));
        timeline.add(juce::var(object));
    }
    out->setProperty("timeline", timeline);

    juce::Array<juce::var> references;
    for (const auto& reference : data.references)
        references.add(trackJson(reference, measuredBands(kFullBandwidthRate)));
    out->setProperty("references", references);
    return juce::var(out);
}

Error startError(EngineJobStartStatus status) {
    switch (status) {
        case EngineJobStartStatus::Busy:
            return {ErrorCode::Conflict,
                    "a render, capture or measurement is already running; try again when it ends",
                    {}};
        case EngineJobStartStatus::Unsupported:
            return {ErrorCode::ValidationFailed, "this engine does not measure the mix", {}};
        case EngineJobStartStatus::Unavailable:
            return {ErrorCode::Conflict, "the audio engine is unavailable", {}};
        case EngineJobStartStatus::Failed:
        case EngineJobStartStatus::Started:
            break;
    }
    return {ErrorCode::InternalError, "the measurement could not start", {}};
}

}  // namespace

HandlerResult analysisMeasure(MagdaApi& api, const juce::var& input,
                              const RequestContext& context) {
    if (context.jobs == nullptr || context.engineJobs == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "engine render services are unavailable");
    const auto* tempo = api.project().tempoMap();
    if (tempo == nullptr)
        return HandlerResult::fail(ErrorCode::Conflict, "the project tempo map is unavailable");
    if (MixAnalysisService::getInstance().isBusy() &&
        MixAnalysisService::getInstance().busyMode() == MixAnalysisService::Mode::Offline)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the app is analysing the mix; try again when it ends");
    if (api.transport().isRecording())
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the transport is recording; stop recording first");

    daw::audio::OfflineMixAnalysis::Request request;
    request.depth = input["depth"].toString() == "master"
                        ? daw::audio::OfflineMixAnalysis::Depth::Shallow
                        : daw::audio::OfflineMixAnalysis::Depth::Deep;
    request.numSegments = static_cast<int>(input.getProperty("segments", 16));
    if (static_cast<bool>(input["fullBandwidth"]))
        request.sampleRate = kFullBandwidthRate;

    const auto& range = input["range"];
    auto start = static_cast<double>(range["start"]);
    auto end = static_cast<double>(range["end"]);
    if (range["unit"].toString() == "seconds") {
        start = tempo->timeToBeat(start);
        end = tempo->timeToBeat(end);
    }
    if (!std::isfinite(start) || !std::isfinite(end) || start < 0.0 || end <= start)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "the range is invalid");
    request.beats = BeatRange{{start}, {end}};
    const MeasureShape shape{.startBeat = start, .endBeat = end, .sampleRate = request.sampleRate};

    if (const auto* ids = input["trackIds"].getArray()) {
        std::set<TrackId> seen;
        for (const auto& id : *ids) {
            const auto trackId = static_cast<TrackId>(static_cast<int>(id));
            const auto* track = api.tracks().getTrack(trackId);
            if (track == nullptr)
                return HandlerResult::fail(ErrorCode::NotFound,
                                           "track " + juce::String(trackId) + " not found");
            if (trackId == MASTER_TRACK_ID || !traitsOf(track->type).isRendered)
                return HandlerResult::fail(ErrorCode::ValidationFailed,
                                           "track " + juce::String(trackId) +
                                               " has no audio of its own to measure");
            if (seen.insert(trackId).second)
                request.trackSet.push_back(trackId);
        }
    }
    if (request.depth == daw::audio::OfflineMixAnalysis::Depth::Shallow &&
        !request.trackSet.empty())
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "depth master measures the master only; leave out trackIds");

    if (const auto* paths = input["references"].getArray()) {
        for (const auto& path : *paths) {
            const auto text = path.toString();
            if (!juce::File::isAbsolutePath(text))
                return HandlerResult::fail(ErrorCode::ValidationFailed,
                                           "reference paths must be absolute: " + text);
            const juce::File file(text);
            if (!file.existsAsFile())
                return HandlerResult::fail(ErrorCode::NotFound, "no reference file at " + text);
            request.references.push_back(file);
        }
    }

    auto cancelled = std::make_shared<std::atomic_bool>(false);
    const auto jobId =
        context.jobs->accept({.kind = "analysis.measure",
                              .ownerClientId = context.clientId,
                              .requiredScope = Scope::Edit,
                              .acceptedRevision = context.revision,
                              .revisionPolicy = JobRevisionPolicy::StableUntilCompletion,
                              .projectBound = true,
                              .cancellable = true},
                             [cancelled] { cancelled->store(true, std::memory_order_release); });
    if (jobId.isEmpty())
        return HandlerResult::fail(ErrorCode::InternalError, "measurement job was not accepted");

    auto jobs = context.jobsOwner;
    auto revision = context.revisionOwner;
    auto* live = &api;
    const auto started = context.engineJobs->measureMix(
        std::move(request), cancelled,
        [jobs, jobId](double progress, const juce::String& stage) {
            if (jobs)
                jobs->reportProgress(jobId, std::clamp(progress, 0.0, 1.0), stage);
        },
        [jobs, revision, jobId, shape, live](const MixMeasureOutcome& outcome) {
            if (!jobs)
                return;
            const auto now =
                revision ? revision->load(std::memory_order_acquire) : INITIAL_REVISION;
            if (outcome.status == EngineJobResultStatus::Cancelled)
                return void(jobs->fail(
                    jobId, {ErrorCode::Cancelled, "measurement was cancelled", {}}, now));
            if (outcome.status != EngineJobResultStatus::Succeeded)
                return void(jobs->fail(jobId, {ErrorCode::InternalError, outcome.error, {}}, now));
            const auto* tempoNow = live->project().tempoMap();
            if (tempoNow == nullptr)
                return void(jobs->fail(
                    jobId, {ErrorCode::Conflict, "the project tempo map is unavailable", {}}, now));
            auto result = resultJson(outcome.data, shape, tempoNow);
            if (juce::JSON::toString(result, true).getNumBytesAsUTF8() > kMaxResultBytes)
                return void(jobs->fail(jobId,
                                       {ErrorCode::ValidationFailed,
                                        "the measurement is too large for one result; measure "
                                        "fewer tracks at once with trackIds",
                                        {}},
                                       now));
            jobs->complete(jobId, std::move(result), now);
        });

    if (started == EngineJobStartStatus::Started)
        context.jobs->markRunning(jobId);
    else
        context.jobs->fail(jobId, startError(started), context.revision);
    Error error;
    const auto job = context.jobs->get(jobId, context.clientId, context.scopes, error);
    return job ? HandlerResult::unchanged(toJson(*job)) : HandlerResult::fail(std::move(error));
}

namespace {

struct PassWork {
    juce::AudioBuffer<float> audio;
    double sampleRate = 0.0;
    int segments = 16;
    MixAnalysisData data;
    std::vector<MixAnalysisData::Track> tracks;
    std::vector<MixAnalysisData::MaskingPair> masking;
    std::shared_ptr<std::atomic_bool> cancelled;
};

/// Each track's reading for the pass that began at @p clock, and the masking between them (#3502).
void measurePassTracks(MagdaApi& api, double clock, PassWork& work) {
    const auto& measurement = TrackMeasurementManager::getInstance();
    const auto& model = TrackManager::getInstance();
    std::vector<daw::audio::TrackBandEnergies> bands;
    for (const auto& info : api.tracks().getTracks()) {
        if (info.id == MASTER_TRACK_ID || !traitsOf(info.type).isRendered)
            continue;
        const auto levels = measurement.getPassSnapshot(info.id, clock);
        if (!levels || !levels->valid)
            continue;
        MixAnalysisData::Track track;
        track.trackId = info.id;
        track.name = info.name.toStdString();
        track.role = model.getMixRole(info.id);
        track.chain = model.getChainSummary(info.id);
        daw::audio::MixAnalysisInput::applyLevels(track, *levels);
        if (const auto passBands = measurement.getPassMaskingBands(info.id, clock)) {
            track.bandsDb.assign(passBands->begin(), passBands->end());
            bands.push_back({static_cast<int>(work.tracks.size()), info.name, *passBands});
        }
        work.tracks.push_back(std::move(track));
    }
    for (const auto& f : daw::audio::detectMasking(bands))
        work.masking.push_back({f.nameA.toStdString(), f.nameB.toStdString(), f.loHz, f.hiHz,
                                f.severity, f.trackA, f.trackB});
}

/// Frames past which audio was rendered after now: the ring plus what render-ahead holds back.
std::int64_t cursorNow(const RecentPasses& passes) {
    const auto ahead = Config::getInstance().getRenderAheadMs() * passes.sampleRate / 1000.0;
    return passes.writtenFrames + static_cast<std::int64_t>(std::ceil(ahead));
}

HandlerResult noPass(const juce::String& message, std::int64_t cursor) {
    auto* details = new juce::DynamicObject();
    details->setProperty("cursor", static_cast<juce::int64>(cursor));
    return HandlerResult::fail(Error{ErrorCode::Conflict, message, {}, juce::var(details)});
}

}  // namespace

HandlerResult analysisMeasurePass(MagdaApi& api, const juce::var& input,
                                  const RequestContext& context) {
    if (context.jobs == nullptr || context.engineJobs == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "engine render services are unavailable");
    if (api.project().tempoMap() == nullptr)
        return HandlerResult::fail(ErrorCode::Conflict, "the project tempo map is unavailable");

    const auto passes = context.engineJobs->recentPasses();
    if (passes.sampleRate <= 0.0)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the recent-audio buffer is off; turn it on to measure what "
                                   "was played");
    const auto cursor = cursorNow(passes);
    // Tracks measure from the next pass on, until this client disconnects.
    TrackMeasurementManager::getInstance().acquireLease(context.clientId);

    std::optional<std::int64_t> after;
    if (input.hasProperty("after"))
        after = static_cast<std::int64_t>(static_cast<juce::int64>(input["after"]));
    const RecentPasses::Pass* chosen = nullptr;
    for (const auto& pass : passes.passes)
        if (!after || pass.first >= *after)
            chosen = &pass;
    if (chosen == nullptr)
        return noPass(after ? "no pass has finished since that cursor; play the range through "
                              "once more"
                            : "no finished pass is in the buffer; play the range through, or stop "
                              "the transport",
                      cursor);

    if (chosen->end - chosen->first > std::numeric_limits<int>::max())
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "the pass is too long for one buffer; measure it with "
                                   "analysis.measure");

    auto work = std::make_shared<PassWork>();
    work->sampleRate = passes.sampleRate;
    work->segments = static_cast<int>(input.getProperty("segments", 16));
    work->cancelled = std::make_shared<std::atomic_bool>(false);
    if (!context.engineJobs->readRecent(chosen->first, chosen->end - chosen->first, work->audio))
        return noPass("the pass has left the buffer", cursor);
    measurePassTracks(api, chosen->clock, *work);

    const auto jobId = context.jobs->accept(
        {.kind = "analysis.measurePass",
         .ownerClientId = context.clientId,
         .requiredScope = Scope::Read,
         .acceptedRevision = context.revision,
         .revisionPolicy = JobRevisionPolicy::CheckAtStartOnly,
         .projectBound = true,
         .cancellable = true},
        [cancelled = work->cancelled] { cancelled->store(true, std::memory_order_release); });
    if (jobId.isEmpty())
        return HandlerResult::fail(ErrorCode::InternalError, "measurement job was not accepted");

    auto jobs = context.jobsOwner;
    auto revision = context.revisionOwner;
    const auto owner = context.clientId;
    const MeasureShape shape{
        .startBeat = chosen->startBeat, .endBeat = chosen->endBeat, .sampleRate = work->sampleRate};
    const auto passId = chosen->first;
    auto* live = &api;
    const auto started = context.engineJobs->runFileTask(
        [work] {
            daw::audio::MixAnalysisInput::Options options;
            options.numSegments = work->segments;
            work->data = daw::audio::MixAnalysisInput::build(work->sampleRate, {}, &work->audio, {},
                                                             options);
            work->data.tracks = std::move(work->tracks);
            work->data.masking = std::move(work->masking);
        },
        work->cancelled,
        [work, jobs, revision, jobId, owner, shape, passId, cursor, live] {
            if (!jobs)
                return;
            const auto now =
                revision ? revision->load(std::memory_order_acquire) : INITIAL_REVISION;
            Error lookup;
            const auto job = jobs->get(jobId, owner, allScopes(), lookup);
            if (!job ||
                (job->state != RemoteJobState::Accepted && job->state != RemoteJobState::Running))
                return;
            if (work->cancelled->load(std::memory_order_acquire))
                return void(jobs->fail(
                    jobId, {ErrorCode::Cancelled, "measurement was cancelled", {}}, now));
            const auto* tempo = live->project().tempoMap();
            if (tempo == nullptr)
                return void(jobs->fail(
                    jobId, {ErrorCode::Conflict, "the project tempo map is unavailable", {}}, now));
            auto result = resultJson(work->data, shape, tempo);
            if (auto* object = result.getDynamicObject()) {
                object->setProperty("passId", static_cast<juce::int64>(passId));
                object->setProperty("cursor", static_cast<juce::int64>(cursor));
            }
            jobs->complete(jobId, std::move(result), now);
        });

    if (started == EngineJobStartStatus::Started)
        context.jobs->markRunning(jobId);
    else
        context.jobs->fail(jobId, startError(started), context.revision);
    Error error;
    const auto job = context.jobs->get(jobId, context.clientId, context.scopes, error);
    return job ? HandlerResult::unchanged(toJson(*job)) : HandlerResult::fail(std::move(error));
}

}  // namespace magda::remote::handlers
