// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

#include "../audio/analysis/PhaseAlignment.hpp"
#include "remote_clip_audio.hpp"
#include "remote_handlers.hpp"

namespace magda::remote::handlers {
namespace {

/// Enough of a take to find a stable offset; longer only costs time.
constexpr double kMaxSeconds = 30.0;
constexpr double kDefaultMaxOffsetMs = 20.0;
constexpr double kBeatEpsilon = 1.0e-6;
constexpr int kReadBlock = 1 << 16;

/// The stretch of one clip's source the analysed range plays.
struct PhaseSource {
    juce::File file;
    double sourceStart = 0.0;
    bool left = true;
    bool right = true;
};

struct PhaseWork {
    std::array<PhaseSource, 2> sources;  ///< The reference, then the clip.
    double seconds = 0.0;
    double maxOffsetMs = kDefaultMaxOffsetMs;
    std::shared_ptr<std::atomic_bool> cancelled;
    audio::PhaseAlignment alignment;
    double sampleRate = 0.0;
    Error error;
};

double rounded(double value, int places) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

/// The event that plays all of [@p first, @p last], or null.
const AudioEvent* eventCovering(const ClipInfo& clip, double first, double last,
                                const ClipTempo& tempo) {
    for (const auto& event : clip.events()) {
        const double start = clip.placement.startBeat + event.startBeat;
        const double end = std::min(clip.placement.startBeat + event.endBeat(),
                                    beatOf(clip, event, event.sourceDurationSeconds(), tempo));
        if (start <= first + kBeatEpsilon && last <= end + kBeatEpsilon)
            return &event;
    }
    return nullptr;
}

/// Mono samples of @p source from its start; @p offset is how far the read start is past it.
bool readMono(const PhaseSource& source, double seconds, juce::AudioFormatManager& formats,
              std::vector<float>& out, double& rate, double& offset, const std::atomic_bool& stop) {
    const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(source.file));
    if (reader == nullptr || reader->sampleRate <= 0.0)
        return false;
    rate = reader->sampleRate;
    const double exact = source.sourceStart * rate;
    const auto first = static_cast<juce::int64>(std::llround(exact));
    offset = static_cast<double>(first) - exact;
    const auto count = static_cast<int>(
        std::min<juce::int64>(std::llround(seconds * rate), reader->lengthInSamples - first));
    out.assign(static_cast<std::size_t>(std::max(count, 0)), 0.0f);
    const auto channels = playedChannels(source.left, source.right, *reader);
    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), kReadBlock);
    for (int done = 0; done < count; done += kReadBlock) {
        if (stop.load(std::memory_order_acquire))
            return true;
        const int block = std::min(kReadBlock, count - done);
        reader->read(&buffer, 0, block, first + done, true, true);
        for (const int channel : channels)
            juce::FloatVectorOperations::addWithMultiply(
                out.data() + done, buffer.getReadPointer(channel),
                1.0f / static_cast<float>(channels.size()), block);
    }
    return true;
}

void analyse(PhaseWork& work, const std::function<void(double, const juce::String&)>& progress) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    progress(0.0, "Reading " + juce::String(work.seconds, 1) + " s of both clips");
    std::array<std::vector<float>, 2> mono;
    std::array<double, 2> rates{};
    std::array<double, 2> offsets{};
    for (std::size_t i = 0; i < 2; ++i)
        if (!readMono(work.sources[i], work.seconds, formats, mono[i], rates[i], offsets[i],
                      *work.cancelled)) {
            work.error = {ErrorCode::InternalError, "a clip's audio file cannot be read", {}};
            return;
        }
    if (rates[0] != rates[1]) {
        work.error = {ErrorCode::Conflict, "the clips' files differ in sample rate", {}};
        return;
    }
    if (work.cancelled->load(std::memory_order_acquire))
        return;
    progress(0.5, "Correlating");
    work.sampleRate = rates[0];
    const int maxLag = static_cast<int>(std::lround(work.maxOffsetMs / 1000.0 * rates[0]));
    work.alignment = audio::findPhaseAlignment(mono[0], mono[1], maxLag);
    // Sample i of each read plays offsets[k] samples after its source start.
    work.alignment.offsetSamples += offsets[1] - offsets[0];
    progress(1.0, {});
}

/// @p clipEvent maps @p clip's source to the timeline, read from @p clipSourceStart.
juce::var resultJson(const ClipInfo& clip, ClipId referenceId, double startBeat, double endBeat,
                     const PhaseWork& work, const AudioEvent& clipEvent, double clipSourceStart,
                     const ClipTempo& tempo) {
    const auto& found = work.alignment;
    const double seconds = found.offsetSamples / work.sampleRate;
    const double offsetBeats = beatOf(clip, clipEvent, clipSourceStart + seconds, tempo) -
                               beatOf(clip, clipEvent, clipSourceStart, tempo);
    auto* out = new juce::DynamicObject();
    out->setProperty("clipId", clip.id);
    out->setProperty("referenceClipId", referenceId);
    out->setProperty("startBeat", rounded(startBeat, 4));
    out->setProperty("endBeat", rounded(endBeat, 4));
    out->setProperty("sampleRate", work.sampleRate);
    out->setProperty("offsetSamples", rounded(found.offsetSamples, 2));
    out->setProperty("offsetMs", rounded(seconds * 1000.0, 3));
    out->setProperty("offsetBeats", rounded(offsetBeats, 6));
    out->setProperty("inverted", found.inverted);
    out->setProperty("correlation", rounded(found.correlation, 2));
    out->setProperty("confidence", rounded(found.confidence, 2));
    return juce::var(out);
}

/// Why @p clip cannot be read as a straight run of its source, or empty.
juce::String refusal(const ClipInfo* clip, ClipId id) {
    if (clip == nullptr)
        return "clip " + juce::String(id) + " not found";
    if (!clip->isAudio())
        return "clip " + juce::String(id) + " is not an audio clip";
    if (clip->view != ClipView::Arrangement)
        return "only arrangement clips are analysed";
    if (clip->loopEnabled)
        return "a looped clip repeats its audio; turn its loop off first";
    for (const auto& event : clip->events())
        if (event.reversed)
            return "a reversed clip plays its audio backwards; un-reverse it first";
    return {};
}

}  // namespace

HandlerResult clipsAnalyzePhase(MagdaApi& api, const juce::var& input,
                                const RequestContext& context) {
    const auto clipId = static_cast<ClipId>(static_cast<int>(input["clipId"]));
    const auto referenceId = static_cast<ClipId>(static_cast<int>(input["referenceClipId"]));
    if (clipId == referenceId)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "clipId and referenceClipId name the same clip");
    const auto* clip = api.clips().getClip(clipId);
    const auto* reference = api.clips().getClip(referenceId);
    for (const auto& [candidate, id] : {std::pair{clip, clipId}, std::pair{reference, referenceId}})
        if (const auto reason = refusal(candidate, id); reason.isNotEmpty())
            return HandlerResult::fail(candidate == nullptr   ? ErrorCode::NotFound
                                       : candidate->isAudio() ? ErrorCode::Conflict
                                                              : ErrorCode::ValidationFailed,
                                       reason);
    if (context.jobs == nullptr || context.engineJobs == nullptr)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "engine file services are unavailable");
    const auto tempo = clipTempo(api, *reference);
    if (!isValidBpm(tempo.bpm))
        return HandlerResult::fail(ErrorCode::Conflict, "the project has no tempo at the clips");

    const double first = std::max({clip->placement.startBeat, reference->placement.startBeat,
                                   static_cast<double>(input.getProperty("startBeat", 0.0))});
    double last = std::min(clip->placement.endBeat(), reference->placement.endBeat());
    if (!input["endBeat"].isVoid())
        last = std::min(last, static_cast<double>(input["endBeat"]));
    if (last <= first)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "the clips do not play together in that range");

    auto work = std::make_shared<PhaseWork>();
    if (!input["maxOffsetMs"].isVoid())
        work->maxOffsetMs = static_cast<double>(input["maxOffsetMs"]);
    std::array<double, 2> durations{};
    std::array<const ClipInfo*, 2> clips{reference, clip};
    std::array<const AudioEvent*, 2> events{};
    for (std::size_t i = 0; i < 2; ++i) {
        const auto* event = eventCovering(*clips[i], first, last, tempo);
        events[i] = event;
        if (event == nullptr)
            return HandlerResult::fail(ErrorCode::Conflict,
                                       "clip " + juce::String(clips[i]->id) +
                                           " changes event inside the range; give a startBeat "
                                           "and endBeat inside one event of each clip");
        const double duration = event->sourceDurationSeconds();
        const double start = secondsAt(*clips[i], *event, first, tempo, duration);
        durations[i] = secondsAt(*clips[i], *event, last, tempo, duration) - start;
        work->sources[i] = {.file = juce::File(event->sourceFilePath()),
                            .sourceStart = start,
                            .left = event->leftChannelActive,
                            .right = event->rightChannelActive};
    }
    if (std::abs(durations[0] - durations[1]) > 1.0e-4 * std::max(durations[0], durations[1]))
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the clips play their audio at different speeds; analyse "
                                   "clips that are not stretched");
    work->seconds = std::min(durations[0], kMaxSeconds);
    const double analysedEnd = std::min(
        last, beatOf(*reference, *events[0], work->sources[0].sourceStart + work->seconds, tempo));
    const AudioEvent clipEvent = *events[1];
    const double clipSourceStart = work->sources[1].sourceStart;

    work->cancelled = std::make_shared<std::atomic_bool>(false);
    const auto jobId = context.jobs->accept(
        {.kind = "clips.analyzePhase",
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
    const auto before = juce::JSON::toString(clipJson(api, *clip)) +
                        juce::JSON::toString(clipJson(api, *reference));
    auto* live = &api;
    const auto started = context.engineJobs->runFileTask(
        [work, jobs, jobId] {
            analyse(*work, [&](double progress, const juce::String& stage) {
                if (jobs)
                    jobs->reportProgress(jobId, progress, stage);
            });
        },
        work->cancelled,
        [work, jobs, revision, jobId, owner, before, live, clipId, referenceId, first, analysedEnd,
         clipEvent, clipSourceStart] {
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
            if (work->error.message.isNotEmpty())
                return void(jobs->fail(jobId, work->error, now));
            const auto* current = live->clips().getClip(clipId);
            const auto* currentReference = live->clips().getClip(referenceId);
            if (current == nullptr || currentReference == nullptr ||
                juce::JSON::toString(clipJson(*live, *current)) +
                        juce::JSON::toString(clipJson(*live, *currentReference)) !=
                    before)
                return void(jobs->fail(
                    jobId, {ErrorCode::Conflict, "a clip changed while it was analysed", {}}, now));
            if (!work->alignment.valid)
                return void(jobs->fail(jobId,
                                       {ErrorCode::ValidationFailed,
                                        "a clip is silent in that range; analyse a range where "
                                        "both play",
                                        {}},
                                       now));
            jobs->complete(jobId,
                           resultJson(*current, referenceId, first, analysedEnd, *work, clipEvent,
                                      clipSourceStart, clipTempo(*live, *currentReference)),
                           now);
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
