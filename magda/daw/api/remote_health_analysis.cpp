// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <set>
#include <vector>

#include "../audio/analysis/ClipHealth.hpp"
#include "remote_clip_audio.hpp"
#include "remote_handlers.hpp"

namespace magda::remote::handlers {
namespace {

constexpr std::size_t kMaxResultBytes = 60 * 1024;
constexpr int kMaxClips = 16;
constexpr int kMaxRegions = 32;
constexpr int kReadBlock = 1 << 16;
/// A DC offset or a floor above this is audible once the mix compresses or boosts it.
constexpr double kDcFindingDb = -60.0;
constexpr double kNoiseFindingDb = -60.0;

struct HealthClip {
    ClipId clipId = INVALID_CLIP_ID;
    std::vector<PlayedSegment> segments;
    std::vector<audio::ClipHealthResult> results;  ///< Per segment.
    std::vector<double> rates;                     ///< Per segment.
};

struct HealthWork {
    std::vector<HealthClip> clips;
    std::shared_ptr<std::atomic_bool> cancelled;
    juce::String error;
};

double rounded(double value, int places) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

void analyse(HealthWork& work, const std::function<void(double, const juce::String&)>& progress) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    for (std::size_t c = 0; c < work.clips.size(); ++c) {
        auto& clip = work.clips[c];
        progress(static_cast<double>(c) / static_cast<double>(work.clips.size()),
                 "Checking clip " + juce::String(c + 1) + " of " + juce::String(work.clips.size()));
        for (const auto& segment : clip.segments) {
            const std::unique_ptr<juce::AudioFormatReader> reader(
                formats.createReaderFor(segment.file));
            if (reader == nullptr || reader->sampleRate <= 0.0) {
                work.error = "clip " + juce::String(clip.clipId) + "'s audio file cannot be read";
                return;
            }
            const auto rate = reader->sampleRate;
            const auto channels = playedChannels(segment.left, segment.right, *reader);
            audio::ClipHealthAnalyser analyser(rate, static_cast<int>(channels.size()));
            juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), kReadBlock);
            std::vector<const float*> pointers(channels.size());
            const auto first = static_cast<juce::int64>(std::llround(segment.sourceStart * rate));
            const auto end =
                std::min(reader->lengthInSamples,
                         static_cast<juce::int64>(std::llround(segment.sourceEnd * rate)));
            for (auto position = first; position < end; position += kReadBlock) {
                if (work.cancelled->load(std::memory_order_acquire))
                    return;
                const auto count =
                    static_cast<int>(std::min<juce::int64>(kReadBlock, end - position));
                reader->read(&buffer, 0, count, position, true, true);
                for (std::size_t i = 0; i < channels.size(); ++i)
                    pointers[i] = buffer.getReadPointer(channels[i]);
                analyser.process(pointers.data(), count);
            }
            clip.results.push_back(analyser.finish());
            clip.rates.push_back(rate);
        }
    }
    progress(1.0, {});
}

juce::var finding(const char* kind) {
    auto* object = new juce::DynamicObject();
    object->setProperty("kind", kind);
    return juce::var(object);
}

/// One clip's measurements over every event it plays, the worst of each, and its findings.
juce::var clipResultJson(const ClipInfo& clip, const HealthClip& health, const ClipTempo& tempo,
                         double engineRate) {
    double peak = -120.0;
    double dc = -120.0;
    std::optional<double> floor;
    juce::int64 clippedSamples = 0;
    std::set<double> rates;
    juce::Array<juce::var> regions;
    int regionCount = 0;
    for (std::size_t i = 0; i < health.results.size() && i < health.segments.size(); ++i) {
        const auto& result = health.results[i];
        peak = std::max(peak, result.peakDb);
        dc = std::max(dc, result.dcOffsetDb);
        if (result.noiseFloorDb)
            floor = std::max(floor.value_or(-200.0), *result.noiseFloorDb);
        clippedSamples += result.clippedSamples;
        rates.insert(health.rates[i]);
        for (const auto& span : result.clipped) {
            ++regionCount;
            const auto start = segmentBeat(clip, health.segments[i], span.start, tempo);
            const auto end = segmentBeat(clip, health.segments[i], span.end, tempo);
            if (regions.size() >= kMaxRegions || !start || !end)
                continue;
            auto* region = new juce::DynamicObject();
            region->setProperty("startBeat", rounded(*start, 4));
            region->setProperty("endBeat", rounded(*end, 4));
            regions.add(juce::var(region));
        }
    }

    juce::Array<juce::var> findings;
    if (clippedSamples > 0) {
        auto entry = finding("clipping");
        entry.getDynamicObject()->setProperty("clippedSamples", clippedSamples);
        entry.getDynamicObject()->setProperty("regionCount", regionCount);
        entry.getDynamicObject()->setProperty("regions", regions);
        findings.add(entry);
    }
    if (dc > kDcFindingDb) {
        auto entry = finding("dcOffset");
        entry.getDynamicObject()->setProperty("valueDb", rounded(dc, 1));
        findings.add(entry);
    }
    if (floor && *floor > kNoiseFindingDb) {
        auto entry = finding("noise");
        entry.getDynamicObject()->setProperty("valueDb", rounded(*floor, 1));
        findings.add(entry);
    }
    juce::Array<juce::var> fileRates;
    for (const double rate : rates) {
        fileRates.add(rate);
        if (engineRate > 0.0 && rate != engineRate) {
            auto entry = finding("sampleRate");
            entry.getDynamicObject()->setProperty("fileRate", rate);
            entry.getDynamicObject()->setProperty("engineRate", engineRate);
            findings.add(entry);
        }
    }

    auto* out = new juce::DynamicObject();
    out->setProperty("clipId", clip.id);
    out->setProperty("peakDb", rounded(peak, 1));
    out->setProperty("dcOffsetDb", rounded(dc, 1));
    out->setProperty("noiseFloorDb", floor ? juce::var(rounded(*floor, 1)) : juce::var());
    out->setProperty("sampleRates", fileRates);
    out->setProperty("findings", findings);
    return juce::var(out);
}

/// Why @p clip cannot be read as a straight run of its source, or empty.
std::optional<Error> refusal(const ClipInfo* clip, ClipId id) {
    if (clip == nullptr)
        return Error{ErrorCode::NotFound, "clip " + juce::String(id) + " not found", {}};
    if (!clip->isAudio())
        return Error{
            ErrorCode::ValidationFailed, "clip " + juce::String(id) + " is not an audio clip", {}};
    if (clip->view != ClipView::Arrangement)
        return Error{ErrorCode::Conflict, "only arrangement clips are analysed", {}};
    if (clip->loopEnabled)
        return Error{ErrorCode::Conflict,
                     "clip " + juce::String(id) +
                         " is looped and repeats its audio; turn its loop off first",
                     {}};
    for (const auto& event : clip->events())
        if (event.reversed)
            return Error{ErrorCode::Conflict,
                         "clip " + juce::String(id) +
                             " plays its audio backwards; un-reverse it first",
                         {}};
    return std::nullopt;
}

}  // namespace

HandlerResult clipsAnalyzeHealth(MagdaApi& api, const juce::var& input,
                                 const RequestContext& context) {
    const auto* ids = input["clipIds"].getArray();
    if (ids == nullptr || ids->isEmpty() || ids->size() > kMaxClips)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "clipIds names 1 to " + juce::String(kMaxClips) + " clips");
    if (context.jobs == nullptr || context.engineJobs == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "engine file services are unavailable");

    auto work = std::make_shared<HealthWork>();
    std::set<ClipId> seen;
    juce::String before;
    for (const auto& value : *ids) {
        const auto clipId = static_cast<ClipId>(static_cast<int>(value));
        if (!seen.insert(clipId).second)
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "clip " + juce::String(clipId) + " is named twice");
        const auto* clip = api.clips().getClip(clipId);
        if (auto error = refusal(clip, clipId))
            return HandlerResult::fail(std::move(*error));
        const auto tempo = clipTempo(api, *clip);
        if (!isValidBpm(tempo.bpm))
            return HandlerResult::fail(ErrorCode::Conflict, "the project has no tempo at the clip");
        HealthClip health{.clipId = clipId,
                          .segments = playedSegments(*clip, clip->placement.startBeat,
                                                     clip->placement.endBeat(), tempo)};
        if (health.segments.empty())
            return HandlerResult::fail(ErrorCode::Conflict,
                                       "clip " + juce::String(clipId) + " plays no audio");
        work->clips.push_back(std::move(health));
        before += juce::JSON::toString(clipJson(api, *clip));
    }

    work->cancelled = std::make_shared<std::atomic_bool>(false);
    const auto jobId = context.jobs->accept(
        {.kind = "clips.analyzeHealth",
         .ownerClientId = context.clientId,
         .requiredScope = Scope::Read,
         .acceptedRevision = context.revision,
         .revisionPolicy = JobRevisionPolicy::CheckAtStartOnly,
         .projectBound = true,
         .cancellable = true},
        [cancelled = work->cancelled] { cancelled->store(true, std::memory_order_release); });
    if (jobId.isEmpty())
        return HandlerResult::fail(ErrorCode::InternalError, "analysis job was not accepted");

    auto jobs = context.jobsOwner;
    auto revision = context.revisionOwner;
    auto engineJobs = context.engineJobsOwner;
    const auto owner = context.clientId;
    auto* live = &api;
    const auto started = context.engineJobs->runFileTask(
        [work, jobs, jobId] {
            analyse(*work, [&](double progress, const juce::String& stage) {
                if (jobs)
                    jobs->reportProgress(jobId, progress, stage);
            });
        },
        work->cancelled,
        [work, jobs, revision, engineJobs, jobId, owner, before, live] {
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
                return void(
                    jobs->fail(jobId, {ErrorCode::Cancelled, "analysis was cancelled", {}}, now));
            if (work->error.isNotEmpty())
                return void(jobs->fail(jobId, {ErrorCode::InternalError, work->error, {}}, now));
            juce::String after;
            std::vector<const ClipInfo*> current;
            for (const auto& clip : work->clips) {
                current.push_back(live->clips().getClip(clip.clipId));
                if (current.back() != nullptr)
                    after += juce::JSON::toString(clipJson(*live, *current.back()));
            }
            if (after != before || std::ranges::contains(current, nullptr))
                return void(jobs->fail(
                    jobId, {ErrorCode::Conflict, "a clip changed while it was analysed", {}}, now));

            const double engineRate = engineJobs ? engineJobs->deviceSampleRate() : 0.0;
            juce::Array<juce::var> clips;
            for (std::size_t i = 0; i < work->clips.size(); ++i)
                clips.add(clipResultJson(*current[i], work->clips[i], clipTempo(*live, *current[i]),
                                         engineRate));
            auto* out = new juce::DynamicObject();
            out->setProperty("engineSampleRate",
                             engineRate > 0.0 ? juce::var(engineRate) : juce::var());
            out->setProperty("clips", clips);
            juce::var result(out);
            if (juce::JSON::toString(result, true).getNumBytesAsUTF8() > kMaxResultBytes)
                return void(jobs->fail(jobId,
                                       {ErrorCode::ValidationFailed,
                                        "the report is too large for one result; check fewer "
                                        "clips at once",
                                        {}},
                                       now));
            jobs->complete(jobId, std::move(result), now);
        });

    if (started == EngineJobStartStatus::Started)
        context.jobs->markRunning(jobId);
    else
        context.jobs->fail(jobId, analysisStartError(started), context.revision);
    Error error;
    const auto job = context.jobs->get(jobId, context.clientId, context.scopes, error);
    return job ? HandlerResult::unchanged(toJson(*job)) : HandlerResult::fail(std::move(error));
}

}  // namespace magda::remote::handlers
