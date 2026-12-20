// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <magda/sdk/analysis/TransientDetector.hpp>
#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "../audio/analysis/PitchTracker.hpp"
#include "../core/TempoUtils.hpp"
#include "remote_clip_audio.hpp"
#include "remote_handlers.hpp"

/// @file clips.analyzeTransients and clips.analyzePitch: where a take's hits and notes fall
/// against the grid and the scale, in timeline beats (#3750).

namespace magda::remote::handlers {
namespace {

constexpr std::size_t kMaxResultBytes = 60 * 1024;
constexpr int kReadBlock = 1 << 16;
/// The pitch tracker holds the take in memory; five minutes covers a song's vocal.
constexpr double kMaxPitchSeconds = 300.0;
constexpr double kMinNoteSeconds = 0.08;
constexpr int kWorstCount = 8;

/// What the worker reads and finds; positions stay seconds into each segment until the
/// message thread places them on the clip.
struct ListeningWork {
    ClipId clipId = INVALID_CLIP_ID;
    std::vector<PlayedSegment> segments;
    float sensitivity = 0.5f;
    double minHz = 40.0;
    double maxHz = 1500.0;
    double referenceHz = 440.0;
    std::vector<std::vector<double>> onsets;
    std::vector<std::vector<audio::PitchNote>> notes;
    std::size_t frames = 0;
    std::size_t voicedFrames = 0;
    std::shared_ptr<std::atomic_bool> cancelled;
    juce::String error;
};

double rounded(double value, int places) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

juce::var object() {
    return juce::var(new juce::DynamicObject());
}

void put(juce::var& target, const char* name, const juce::var& value) {
    target.getDynamicObject()->setProperty(name, value);
}

std::unique_ptr<juce::AudioFormatReader> openReader(const PlayedSegment& segment,
                                                    juce::String& error) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(segment.file));
    if (reader == nullptr || reader->sampleRate <= 0.0)
        error = "the clip's audio file cannot be read";
    return reader;
}

/// Onsets by the detector warp markers use, over the whole file so its threshold is the same.
void findTransients(ListeningWork& work) {
    std::map<juce::String, std::vector<double>> byFile;
    for (const auto& segment : work.segments) {
        if (work.cancelled->load(std::memory_order_acquire))
            return;
        auto& found = byFile[segment.file.getFullPathName()];
        if (found.empty()) {
            const auto reader = openReader(segment, work.error);
            if (reader == nullptr)
                return;
            const int channel = playedChannels(segment.left, segment.right, *reader).front();
            juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), 1);
            const auto read = [&](float* destination, std::int64_t start, int count) {
                const auto available = static_cast<int>(std::clamp<juce::int64>(
                    reader->lengthInSamples - start, 0, static_cast<juce::int64>(count)));
                buffer.setSize(buffer.getNumChannels(), count, false, false, true);
                reader->read(&buffer, 0, available, start, true, true);
                std::copy_n(buffer.getReadPointer(channel), available, destination);
                std::fill(destination + available, destination + count, 0.0f);
                return available;
            };
            found = sdk::detectTransients(read, reader->lengthInSamples, reader->sampleRate,
                                          {.sensitivity = work.sensitivity});
        }
        auto& inSegment = work.onsets.emplace_back();
        for (const double seconds : found)
            if (seconds >= segment.sourceStart && seconds < segment.sourceEnd)
                inSegment.push_back(seconds - segment.sourceStart);
    }
}

/// The played channels of each segment, mixed to mono, through the pitch tracker.
void findNotes(ListeningWork& work) {
    for (const auto& segment : work.segments) {
        const auto reader = openReader(segment, work.error);
        if (reader == nullptr)
            return;
        const auto rate = reader->sampleRate;
        const auto channels = playedChannels(segment.left, segment.right, *reader);
        const auto first = static_cast<juce::int64>(std::llround(segment.sourceStart * rate));
        const auto end = std::min(reader->lengthInSamples,
                                  static_cast<juce::int64>(std::llround(segment.sourceEnd * rate)));
        std::vector<float> mono;
        mono.reserve(static_cast<std::size_t>(std::max<juce::int64>(0, end - first)));
        juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), kReadBlock);
        const float scale = 1.0f / static_cast<float>(channels.size());
        for (auto position = first; position < end; position += kReadBlock) {
            if (work.cancelled->load(std::memory_order_acquire))
                return;
            const auto count = static_cast<int>(std::min<juce::int64>(kReadBlock, end - position));
            reader->read(&buffer, 0, count, position, true, true);
            for (int i = 0; i < count; ++i) {
                float sum = 0.0f;
                for (const int channel : channels)
                    sum += buffer.getSample(channel, i);
                mono.push_back(sum * scale);
            }
        }
        const auto frames = audio::trackPitch(mono, rate, work.minHz, work.maxHz);
        work.frames += frames.size();
        work.voicedFrames += static_cast<std::size_t>(
            std::ranges::count_if(frames, [](const auto& frame) { return frame.hz > 0.0; }));
        work.notes.push_back(audio::segmentNotes(frames, work.referenceHz, kMinNoteSeconds));
    }
}

/// A position as timeline.image gives one: the beat, its bar, and the beat in that bar.
juce::var position(double beat, double beatsPerBar) {
    const auto bar = std::floor(beat / beatsPerBar);
    auto result = object();
    put(result, "beat", rounded(beat, 4));
    put(result, "bar", static_cast<int>(bar) + 1);
    put(result, "beatInBar", rounded(beat - bar * beatsPerBar + 1.0, 3));
    return result;
}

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

using Analyse = void (*)(ListeningWork&);
using Report = std::function<juce::var(MagdaApi&, const ClipInfo&, const ListeningWork&)>;

/// The clip and range a request names, ready for the worker; a failure when it cannot be read.
std::variant<std::shared_ptr<ListeningWork>, Error> prepare(MagdaApi& api, const juce::var& input) {
    const auto clipId = static_cast<ClipId>(static_cast<int>(input["clipId"]));
    const auto* clip = api.clips().getClip(clipId);
    if (auto error = refusal(clip, clipId))
        return *error;
    const auto tempo = clipTempo(api, *clip);
    if (!isValidBpm(tempo.bpm))
        return Error{ErrorCode::Conflict, "the project has no tempo at the clip", {}};
    const double first = std::max(clip->placement.startBeat,
                                  static_cast<double>(input.getProperty("startBeat", 0.0)));
    double last = clip->placement.endBeat();
    if (!input["endBeat"].isVoid())
        last = std::min(last, static_cast<double>(input["endBeat"]));
    if (last <= first)
        return Error{ErrorCode::ValidationFailed, "the clip does not play in that range", {}};
    auto work = std::make_shared<ListeningWork>();
    work->clipId = clipId;
    work->segments = playedSegments(*clip, first, last, tempo);
    if (work->segments.empty())
        return Error{ErrorCode::Conflict, "the clip plays no audio in that range", {}};
    work->cancelled = std::make_shared<std::atomic_bool>(false);
    return work;
}

/// Runs @p analyse as a read job and answers with @p report once the clip is known unchanged.
HandlerResult runJob(MagdaApi& api, const RequestContext& context, const char* kind,
                     std::shared_ptr<ListeningWork> work, Analyse analyse, Report report) {
    if (context.jobs == nullptr || context.engineJobs == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "engine file services are unavailable");
    const auto before = juce::JSON::toString(clipJson(api, *api.clips().getClip(work->clipId)));
    const auto jobId = context.jobs->accept(
        {.kind = kind,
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
    const auto owner = context.clientId;
    auto* live = &api;
    const auto started = context.engineJobs->runFileTask(
        [work, analyse, jobs, jobId] {
            if (jobs)
                jobs->reportProgress(jobId, 0.0, "Listening to the clip");
            analyse(*work);
        },
        work->cancelled,
        [work, jobs, revision, jobId, owner, before, live, report] {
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
            const auto* clip = live->clips().getClip(work->clipId);
            if (clip == nullptr || juce::JSON::toString(clipJson(*live, *clip)) != before)
                return void(jobs->fail(
                    jobId, {ErrorCode::Conflict, "the clip changed while it was analysed", {}},
                    now));
            auto result = report(*live, *clip, *work);
            fitReport(result, result.hasProperty("notes") ? "notes" : "onsets", kMaxResultBytes);
            if (jsonBytes(result) > kMaxResultBytes)
                return void(jobs->fail(jobId,
                                       {ErrorCode::ValidationFailed,
                                        "the report is too large for one result; analyse a "
                                        "shorter range",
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

/// The first and last beat the segments play.
void putRange(juce::var& result, const ListeningWork& work) {
    put(result, "clipId", work.clipId);
    put(result, "startBeat", rounded(work.segments.front().firstBeat, 4));
    put(result, "endBeat", rounded(work.segments.back().lastBeat, 4));
}

std::pair<double, double> pitchRange(const juce::String& instrument) {
    if (instrument == "bass")
        return {28.0, 450.0};
    if (instrument == "voice")
        return {70.0, 1100.0};
    if (instrument == "guitar")
        return {70.0, 1400.0};
    return {40.0, 1500.0};
}

/// The worst entries first, by @p weight.
juce::Array<juce::var> worst(std::vector<std::pair<double, juce::var>> entries) {
    std::ranges::stable_sort(entries,
                             [](const auto& a, const auto& b) { return a.first > b.first; });
    juce::Array<juce::var> top;
    for (std::size_t i = 0; i < entries.size() && i < kWorstCount; ++i)
        top.add(entries[i].second);
    return top;
}

}  // namespace

HandlerResult clipsAnalyzeTransients(MagdaApi& api, const juce::var& input,
                                     const RequestContext& context) {
    auto prepared = prepare(api, input);
    if (auto* error = std::get_if<Error>(&prepared))
        return HandlerResult::fail(std::move(*error));
    auto work = std::get<std::shared_ptr<ListeningWork>>(std::move(prepared));
    const auto* clip = api.clips().getClip(work->clipId);
    work->sensitivity =
        clip->primaryEvent() != nullptr ? clip->primaryEvent()->beatSensitivity : 0.5f;
    if (!input["sensitivity"].isVoid())
        work->sensitivity = static_cast<float>(static_cast<double>(input["sensitivity"]));
    const double grid = input.getProperty("gridBeats", 0.25);
    const double tolerance = input.getProperty("toleranceTicks", 20.0);
    const int limit = input.getProperty("limit", 200);

    return runJob(
        api, context, "clips.analyzeTransients", work, &findTransients,
        [grid, tolerance, limit](MagdaApi& live, const ClipInfo& clip, const ListeningWork& done) {
            const auto& info = live.project().getCurrentProjectInfo();
            const double beatsPerBar = info.beatsPerBar();
            // Offsets in the ticks the transport shows, 480 to a signature beat.
            const double ticksPerBeat =
                TICKS_PER_SIGNATURE_BEAT / signatureBeatLength(info.timeSignatureDenominator);
            const auto tempo = clipTempo(live, clip);
            juce::Array<juce::var> onsets;
            std::vector<double> offsets;
            std::vector<std::pair<double, juce::var>> off;
            for (std::size_t s = 0; s < done.segments.size() && s < done.onsets.size(); ++s)
                for (const double seconds : done.onsets[s]) {
                    const auto beat = segmentBeat(clip, done.segments[s], seconds, tempo);
                    if (!beat)
                        continue;
                    const double barStart = std::floor(*beat / beatsPerBar) * beatsPerBar;
                    const double gridBeat = barStart + std::round((*beat - barStart) / grid) * grid;
                    const double ticks = (*beat - gridBeat) * ticksPerBeat;
                    auto entry = position(*beat, beatsPerBar);
                    put(entry, "gridBeat", rounded(gridBeat, 4));
                    put(entry, "offsetTicks", rounded(ticks, 1));
                    offsets.push_back(ticks);
                    off.emplace_back(std::abs(ticks), entry);
                    if (onsets.size() < limit)
                        onsets.add(entry);
                }

            auto result = object();
            putRange(result, done);
            put(result, "sensitivity", rounded(done.sensitivity, 3));
            put(result, "gridBeats", grid);
            put(result, "onsetCount", static_cast<int>(offsets.size()));
            put(result, "onsets", onsets);
            put(result, "truncated", static_cast<int>(offsets.size()) > limit);
            if (!offsets.empty()) {
                const auto count = static_cast<double>(offsets.size());
                double mean = 0.0;
                for (const double ticks : offsets)
                    mean += ticks / count;
                double variance = 0.0;
                for (const double ticks : offsets)
                    variance += (ticks - mean) * (ticks - mean) / count;
                const auto within = std::ranges::count_if(
                    offsets, [tolerance](double ticks) { return std::abs(ticks) <= tolerance; });
                auto timing = object();
                put(timing, "meanOffsetTicks", rounded(mean, 1));
                put(timing, "spreadTicks", rounded(std::sqrt(variance), 1));
                put(timing, "toleranceTicks", tolerance);
                put(timing, "percentWithinTolerance",
                    rounded(100.0 * static_cast<double>(within) / count, 1));
                put(timing, "mostOff", worst(std::move(off)));
                put(result, "timing", timing);
            }
            return result;
        });
}

HandlerResult clipsAnalyzePitch(MagdaApi& api, const juce::var& input,
                                const RequestContext& context) {
    auto prepared = prepare(api, input);
    if (auto* error = std::get_if<Error>(&prepared))
        return HandlerResult::fail(std::move(*error));
    auto work = std::get<std::shared_ptr<ListeningWork>>(std::move(prepared));
    double seconds = 0.0;
    for (const auto& segment : work->segments)
        seconds += segment.sourceEnd - segment.sourceStart;
    if (seconds > kMaxPitchSeconds)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "the range plays more than 5 minutes of audio; give a "
                                   "startBeat and endBeat around the part to check");
    const auto instrument = input.getProperty("instrument", "auto").toString();
    std::tie(work->minHz, work->maxHz) = pitchRange(instrument);
    work->referenceHz = input.getProperty("referenceHz", 440.0);
    const int limit = input.getProperty("limit", 200);

    return runJob(
        api, context, "clips.analyzePitch", work, &findNotes,
        [instrument, limit](MagdaApi& live, const ClipInfo& clip, const ListeningWork& done) {
            const double beatsPerBar = live.project().getCurrentProjectInfo().beatsPerBar();
            const auto tempo = clipTempo(live, clip);
            juce::Array<juce::var> notes;
            std::vector<double> cents;
            std::vector<std::pair<double, juce::var>> outOfTune;
            for (std::size_t s = 0; s < done.segments.size() && s < done.notes.size(); ++s)
                for (const auto& note : done.notes[s]) {
                    const auto start = segmentBeat(clip, done.segments[s], note.start, tempo);
                    const auto end = segmentBeat(clip, done.segments[s], note.end, tempo);
                    if (!start || !end)
                        continue;
                    auto entry = position(*start, beatsPerBar);
                    put(entry, "lengthBeats", rounded(*end - *start, 4));
                    put(entry, "note", juce::String(audio::noteName(note.midi)));
                    put(entry, "midi", note.midi);
                    put(entry, "hz", rounded(note.hz, 1));
                    put(entry, "cents", rounded(note.cents, 1));
                    put(entry, "spreadCents", rounded(note.centsSpread, 1));
                    put(entry, "clarity", rounded(note.clarity, 2));
                    cents.push_back(note.cents);
                    // A short blip counts less than a held note that is as far off.
                    const double held = std::min(1.0, (note.end - note.start) / 0.3);
                    outOfTune.emplace_back(std::abs(note.cents) * held, entry);
                    if (notes.size() < limit)
                        notes.add(entry);
                }

            auto result = object();
            putRange(result, done);
            put(result, "instrument", instrument);
            put(result, "referenceHz", done.referenceHz);
            put(result, "voicedPercent",
                done.frames == 0 ? 0.0
                                 : rounded(100.0 * static_cast<double>(done.voicedFrames) /
                                               static_cast<double>(done.frames),
                                           1));
            put(result, "noteCount", static_cast<int>(cents.size()));
            put(result, "notes", notes);
            put(result, "truncated", static_cast<int>(cents.size()) > limit);
            if (!cents.empty()) {
                const auto count = static_cast<double>(cents.size());
                double mean = 0.0;
                std::vector<double> absolute;
                for (const double c : cents) {
                    mean += c / count;
                    absolute.push_back(std::abs(c));
                }
                std::ranges::sort(absolute);
                const auto within = [&](double limitCents) {
                    return rounded(100.0 *
                                       static_cast<double>(std::ranges::count_if(
                                           absolute, [=](double c) { return c <= limitCents; })) /
                                       count,
                                   1);
                };
                auto tuning = object();
                put(tuning, "meanCents", rounded(mean, 1));
                put(tuning, "medianAbsCents", rounded(absolute[absolute.size() / 2], 1));
                put(tuning, "percentWithin10Cents", within(10.0));
                put(tuning, "percentWithin25Cents", within(25.0));
                put(tuning, "mostOutOfTune", worst(std::move(outOfTune)));
                put(result, "tuning", tuning);
            }
            return result;
        });
}

}  // namespace magda::remote::handlers
