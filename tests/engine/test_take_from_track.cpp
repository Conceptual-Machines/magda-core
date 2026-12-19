// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>

#include "EngineSessionScaffold.hpp"
#include "exec/EngineSession.hpp"
#include "io/TakeRecorder.hpp"
#include "tap/RecordTap.hpp"
#include "tap/TrackInputTap.hpp"
#include "transport/TempoMap.hpp"
#include "transport/TransportState.hpp"

// An audio track whose input is another track records that track's output (#3632).

using namespace magda;
using namespace magda::engine;

namespace {

constexpr double kSampleRate = 8000.0;
constexpr int kBlockSize = 64;
constexpr int kNumChannels = 2;
constexpr TrackId kSource = 1;
constexpr TrackId kRecorder = 2;
constexpr TakeKey kTakeKey{kRecorder, RecordMaterial::audio};

/// The source track's clips: each sample is one past its place on the block clock, so a take
/// that drops, repeats or shifts a sample shows it.
class ClockSource final : public EngineAudioSource {
  public:
    void render(const BlockInfo& block, juce::dsp::AudioBlock<float> out) override {
        for (std::size_t channel = 0; channel < out.getNumChannels(); ++channel)
            for (std::size_t i = 0; i < out.getNumSamples(); ++i)
                out.setSample(static_cast<int>(channel), static_cast<int>(i),
                              block.playing
                                  ? static_cast<float>((block.monotonicSamples.start.sample +
                                                        static_cast<std::int64_t>(i) + 1) *
                                                       1.0e-4)
                                  : 0.0f);
    }
};

class Factory final : public RuntimeStateFactory {
  public:
    std::unique_ptr<EngineAudioSource> createClipAudioSource(TrackId trackId) override {
        return trackId == kSource ? std::make_unique<ClockSource>() : nullptr;
    }
};

juce::AudioBuffer<float> readBack(const juce::File& file) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    REQUIRE(reader != nullptr);
    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels),
                                    static_cast<int>(reader->lengthInSamples));
    reader->read(&buffer, 0, buffer.getNumSamples(), 0, true, true);
    return buffer;
}

/// Records @p numSamples of track 2, whose input is track 1, and reads the take back. The take
/// starts after @p playedBefore samples have played.
juce::AudioBuffer<float> recordFromTrack(int renderAhead, int numSamples, int playedBefore = 0) {
    Factory factory;
    EngineSession session(factory);
    if (renderAhead > 0)
        session.setRenderAhead(renderAhead, false);

    auto source = test::makeTrack(kSource);
    auto recorder = test::makeTrack(kRecorder);
    recorder.audioInputDevice = "track:" + juce::String(kSource);
    recorder.recordArmed = true;
    const RenderContext context{kSampleRate, kBlockSize, kNumChannels};
    REQUIRE(
        test::publishProject(session, {source, recorder}, test::makeMaster(), context).published);

    auto* tap = session.trackInputTap(kRecorder);
    REQUIRE(tap != nullptr);

    TransportSnapshot transport;
    transport.tempo = engine::TempoMap({{0.0, 120.0, 0.0f}}, {{0.0, 4, 4}});
    transport.request.generation = 1;
    transport.request.playing = true;
    transport.request.locate = true;
    session.publishTransport(transport);

    juce::AudioBuffer<float> out(kNumChannels, kBlockSize);
    const auto run = [&](int samples) {
        for (int done = 0; done < samples; done += kBlockSize) {
            session.process(kBlockSize, out);
            session.renderAheadOnce();
        }
    };
    run(playedBefore);

    const auto directory = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("magda_take_from_track")
                               .getChildFile(juce::String(renderAhead));
    directory.deleteRecursively();
    directory.createDirectory();
    session.startTake(kTakeKey, {}, [&](RecordTap& recordTap) {
        TakeRecorderSettings settings;
        settings.channels = {0, 1};
        settings.trackInput = tap;
        settings.directory = directory;
        settings.file.format = AudioFileFormat::wav;
        settings.file.bitDepth = 32;
        return std::make_unique<TakeRecorder>(session.liveInputs(), context, recordTap,
                                              std::move(settings));
    });
    CHECK(tap->held());
    run(numSamples);

    auto closed = session.stopTake(kTakeKey);
    auto* take = dynamic_cast<TakeRecorder*>(closed.take.get());
    REQUIRE(take != nullptr);
    const auto recorded = take->finish();
    REQUIRE_FALSE(recorded.failed);
    REQUIRE_FALSE(recorded.empty());
    closed.take.reset();
    CHECK_FALSE(tap->held());
    return readBack(recorded.file);
}

/// Every sample one step past the last, at whatever gain the source track's fader puts on it.
void requireUnbroken(const juce::AudioBuffer<float>& stored) {
    REQUIRE(stored.getNumSamples() > 2);
    const auto step = stored.getSample(0, 1) - stored.getSample(0, 0);
    REQUIRE(step > 0.0f);
    for (int i = 1; i < stored.getNumSamples(); ++i)
        REQUIRE(std::abs((stored.getSample(0, i) - stored.getSample(0, i - 1)) - step) <
                step * 1.0e-2f);
}

}  // namespace

TEST_CASE("A track whose input is another track records that track's output",
          "[engine][record][3632]") {
    SECTION("rendered at the callback") {
        const auto stored = recordFromTrack(0, 1024);
        CHECK(stored.getNumSamples() == 1024);
        requireUnbroken(stored);
    }

    SECTION("rendered ahead of it") {
        const auto stored = recordFromTrack(3, 1024);
        CHECK(stored.getNumSamples() == 1024);
        requireUnbroken(stored);
    }

    SECTION("started while playing, over blocks rendered before it started") {
        const auto stored = recordFromTrack(3, 1024, 512);
        CHECK(stored.getNumSamples() >= 1024 - kBlockSize);
        requireUnbroken(stored);
    }
}

TEST_CASE("A track input tap reads silence where no block wrote", "[engine][record][3632]") {
    TrackInputTap tap;
    tap.prepare(1, kSampleRate);
    std::array<float, kBlockSize> samples{};
    samples.fill(0.5f);
    const float* channels[] = {samples.data()};
    BlockInfo block;
    block.monotonicSamples = {{0}, {kBlockSize}};
    tap.write(ConstBufferView(channels, 1, kBlockSize), block);

    juce::AudioBuffer<float> read(1, kBlockSize);
    tap.read({0}, juce::dsp::AudioBlock<float>(read));
    CHECK(read.getSample(0, kBlockSize - 1) == 0.5f);

    // A source that stopped feeding it: the next block was never written, so it is silence
    // rather than what the ring held a second ago.
    tap.read({kBlockSize}, juce::dsp::AudioBlock<float>(read));
    CHECK(read.getMagnitude(0, kBlockSize) == 0.0f);
}
