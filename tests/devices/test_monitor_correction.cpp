// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <complex>
#include <numbers>

#include "AllocationWatch.hpp"
#include "DeviceTestBlock.hpp"
#include "magda/daw/audio/monitor/CorrectionProfiles.hpp"
#include "magda/daw/audio/plugins/MonitorCorrectionPlugin.hpp"

/**
 * @file test_monitor_correction.cpp
 * @brief REW corrections read, kept per output, and heard as they were designed (#3831).
 */

namespace {

namespace audio = magda::daw::audio;
using namespace magda::daw::audio::monitor;
using audio::MonitorCorrectionPlugin;
using Catch::Approx;

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;
const MonitorOutput kOutput{.device = "Interface", .channels = {0, 1}};

/// A folder of its own for each test, gone with it.
struct TempFolder {
    juce::File folder = juce::File::createTempFile("monitor-correction");
    TempFolder() {
        folder.createDirectory();
    }
    ~TempFolder() {
        folder.deleteRecursively();
    }

    juce::File text(const juce::String& name, const juce::String& contents) const {
        const auto file = folder.getChildFile(name);
        file.replaceWithText(contents);
        return file;
    }

    juce::File wav(const juce::String& name, const std::vector<std::vector<float>>& channels,
                   double rate = kRate) const {
        const auto file = folder.getChildFile(name);
        file.deleteFile();
        std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
        const auto writer = juce::WavAudioFormat().createWriterFor(
            stream,
            juce::AudioFormatWriterOptions()
                .withSampleRate(rate)
                .withNumChannels(static_cast<int>(channels.size()))
                .withBitsPerSample(32)
                .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        std::vector<const float*> pointers;
        for (const auto& channel : channels)
            pointers.push_back(channel.data());
        REQUIRE(writer != nullptr);
        REQUIRE(writer->writeFromFloatArrays(pointers.data(), static_cast<int>(channels.size()),
                                             static_cast<int>(channels.front().size())));
        return file;
    }
};

/// The impulse response of @p band at @p rate, which is what REW writes to a WAV.
std::vector<float> impulseOf(const Band& band, double rate, int length = 4096, int delay = 0) {
    const auto section = biquadFor(band, rate);
    std::vector<float> taps(static_cast<std::size_t>(length), 0.0f);
    double z1 = 0.0;
    double z2 = 0.0;
    for (int i = delay; i < length; ++i) {
        const double x = i == delay ? 1.0 : 0.0;
        const double y = (section.b0 * x) + z1;
        z1 = (section.b1 * x) - (section.a1 * y) + z2;
        z2 = (section.b2 * x) - (section.a2 * y);
        taps[static_cast<std::size_t>(i)] = static_cast<float>(y);
    }
    return taps;
}

double magnitudeAt(const std::vector<float>& taps, double frequency, double rate) {
    std::complex<double> sum;
    for (std::size_t i = 0; i < taps.size(); ++i)
        sum += static_cast<double>(taps[i]) *
               std::polar(1.0, -2.0 * std::numbers::pi * frequency * static_cast<double>(i) / rate);
    return std::abs(sum);
}

double toDb(double magnitude) {
    return 20.0 * std::log10(magnitude);
}

int peakIndex(const std::vector<float>& samples) {
    const auto peak =
        std::ranges::max_element(samples, {}, [](float value) { return std::abs(value); });
    return static_cast<int>(peak - samples.begin());
}

/// The device over a profile store of its own.
struct Rig {
    CorrectionProfiles profiles;
    MonitorCorrectionPlugin device{profiles};

    explicit Rig(const Correction& correction = {}, double rate = kRate) {
        profiles.setCurrentOutput(kOutput);
        REQUIRE_FALSE(profiles.setCorrection(correction));
        device.prepare({.sampleRate = rate, .maximumBlockSize = kBlock});
    }

    /// Runs @p input through both channels, or through each its own.
    std::array<std::vector<float>, 2> render(const std::vector<float>& input) {
        std::array<std::vector<float>, 2> output{input, input};
        for (std::size_t start = 0; start < input.size(); start += kBlock) {
            const int count = static_cast<int>(std::min<std::size_t>(kBlock, input.size() - start));
            float* channels[] = {output[0].data() + start, output[1].data() + start};
            juce::AudioBuffer<float> buffer(channels, 2, count);
            magda::test::DeviceTestBlock block(buffer);
            device.process(block.context);
        }
        return output;
    }

    std::array<std::vector<float>, 2> impulse(int length = 8192) {
        std::vector<float> input(static_cast<std::size_t>(length), 0.0f);
        input[0] = 1.0f;
        return render(input);
    }
};

std::vector<float> sine(double frequency, int length, double rate = kRate, float level = 0.5f) {
    std::vector<float> samples(static_cast<std::size_t>(length));
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = level * static_cast<float>(std::sin(2.0 * std::numbers::pi * frequency *
                                                         static_cast<double>(i) / rate));
    return samples;
}

/// The largest second difference: a step or a corner shows here, a steady tone does not.
float roughness(const std::vector<float>& samples, std::size_t from) {
    float largest = 0.0f;
    for (std::size_t i = std::max<std::size_t>(from, 2); i < samples.size(); ++i)
        largest =
            std::max(largest, std::abs(samples[i] - (2.0f * samples[i - 1]) + samples[i - 2]));
    return largest;
}

double rms(const std::vector<float>& samples, std::size_t from) {
    double sum = 0.0;
    for (std::size_t i = from; i < samples.size(); ++i)
        sum += static_cast<double>(samples[i]) * samples[i];
    return std::sqrt(sum / static_cast<double>(samples.size() - from));
}

Correction bothSpeakers(const std::vector<Band>& bands) {
    return {.speakers = {SpeakerCorrection{.source = "l.txt", .bands = bands},
                         SpeakerCorrection{.source = "r.txt", .bands = bands}}};
}

const Band kCut{.type = BandType::Peak, .frequency = 63.0, .gainDb = -9.0, .q = 4.0};
const Band kBoost{.type = BandType::Peak, .frequency = 2500.0, .gainDb = 6.0, .q = 1.5};

constexpr const char* kSettings = R"(Filter Settings file

Room EQ V5.20
Dated: Dec 30, 2026 8:20:00 PM

Notes:

Equaliser: Generic
Average 1
Filter  1: ON  PK       Fc   63.00 Hz  Gain  -9.0 dB  Q  4.000
Filter  2: ON  PK       Fc    2500 Hz  Gain   6.0 dB  Q  1.500
Filter  3: OFF PK       Fc    1000 Hz  Gain  12.0 dB  Q  1.000
Filter  4: ON  None
)";

}  // namespace

TEST_CASE("REW filter settings text becomes its bands", "[monitor-correction][3831]") {
    const auto bands = parseFilterSettings(kSettings);
    REQUIRE(bands.has_value());
    CHECK(*bands == std::vector<Band>{kCut, kBoost});

    SECTION("a locale's decimal comma and grouped thousands") {
        const auto text =
            juce::String(juce::CharPointer_UTF8("Filter 1: ON PK Fc 28,6 Hz Gain -14,0 dB Q 6,71\n"
                                                "Filter 2: ON PK Fc 1.234 Hz Gain -3,5 dB Q 2,000\n"
                                                "Filter 3: ON PK Fc 1\xc2\xa0"
                                                "234,5 Hz Gain 2,5 dB Q 1,41\n"));
        const auto parsed = parseFilterSettings(text);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 3);
        CHECK((*parsed)[0].frequency == Approx(28.6));
        CHECK((*parsed)[0].gainDb == Approx(-14.0));
        CHECK((*parsed)[0].q == Approx(6.71));
        CHECK((*parsed)[1].frequency == Approx(1234.0));
        CHECK((*parsed)[1].q == Approx(2.0));
        CHECK((*parsed)[2].frequency == Approx(1234.5));
    }

    SECTION("shelves and passes") {
        const auto parsed = parseFilterSettings("Filter 1: ON LS Fc 100 Hz Gain 4.0 dB\n"
                                                "Filter 2: ON HP Fc 30 Hz\n"
                                                "Filter 3: ON HSQ Fc 30 Hz Gain 1 dB Q 1\n");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().problem == ImportProblem::UnsupportedFilter);
        CHECK(parsed.error().detail == "HSQ");

        const auto known = parseFilterSettings("Filter 1: ON LS Fc 100 Hz Gain 4.0 dB\n"
                                               "Filter 2: ON HP Fc 30 Hz\n");
        REQUIRE(known.has_value());
        CHECK((*known)[0].type == BandType::LowShelf);
        CHECK((*known)[1].type == BandType::HighPass);
        CHECK((*known)[1].q == Approx(std::numbers::sqrt2 / 2.0));
        CHECK(toDb(biquadFor((*known)[0], kRate).magnitude(1.0e-6)) == Approx(4.0).margin(0.01));
        CHECK(
            toDb(biquadFor((*known)[0], kRate).magnitude(2.0 * std::numbers::pi * 100.0 / kRate)) ==
            Approx(2.0).margin(0.01));
    }

    SECTION("what it cannot use") {
        CHECK(parseFilterSettings("Freq SPL\n20 80.1\n").error().problem ==
              ImportProblem::NoFilters);
        CHECK(parseFilterSettings("Filter 1: ON PK Fc 100 Hz Gain 3 dB\n").error().problem ==
              ImportProblem::IncompleteFilter);
        CHECK(parseFilterSettings("Filter 1: ON PK Fc 100 Hz Gain 3 dB Q 0\n").error().problem ==
              ImportProblem::IncompleteFilter);
    }
}

TEST_CASE("A settings file is heard as designed, with no latency", "[monitor-correction][3831]") {
    const TempFolder folder;
    CorrectionProfiles profiles;
    profiles.setCurrentOutput(kOutput);
    REQUIRE_FALSE(profiles.import(folder.text("room.txt", kSettings), ImportTarget::Both));

    const double rate = GENERATE_COPY(44100.0, 48000.0, 96000.0);
    Rig rig(*profiles.current(), rate);
    CHECK(rig.device.latencySamples() == 0);

    const auto output = rig.impulse(32768);
    const double trim = -6.0;  // What the 6 dB boost needs.
    for (const double frequency : {20.0, 63.0, 200.0, 1000.0, 2500.0, 10000.0}) {
        const double radians = 2.0 * std::numbers::pi * frequency / rate;
        const double designed = toDb(biquadFor(kCut, rate).magnitude(radians) *
                                     biquadFor(kBoost, rate).magnitude(radians));
        for (const auto& channel : output)
            CHECK(toDb(magnitudeAt(channel, frequency, rate)) ==
                  Approx(designed + trim).margin(0.05));
    }
}

TEST_CASE("An impulse response is heard as designed, at any device rate",
          "[monitor-correction][3831]") {
    const TempFolder folder;
    // Left cuts, right boosts, both 40 samples in.
    const double fileRate = GENERATE(44100.0, 48000.0, 96000.0);
    const double deviceRate = GENERATE(44100.0, 48000.0, 96000.0);
    const auto file = folder.wav(
        "room.wav", {impulseOf(kCut, fileRate, 32768, 40), impulseOf(kBoost, fileRate, 32768, 40)},
        fileRate);
    CorrectionProfiles profiles;
    profiles.setCurrentOutput(kOutput);
    REQUIRE_FALSE(profiles.import(file, ImportTarget::Both));

    Rig rig(*profiles.current(), deviceRate);
    const auto output = rig.impulse(100000);
    CAPTURE(fileRate, deviceRate);
    CHECK(rig.device.latencySamples() == peakIndex(output[0]));
    CHECK(peakIndex(output[0]) == peakIndex(output[1]));

    const Band designed[] = {kCut, kBoost};
    for (std::size_t channel = 0; channel < 2; ++channel)
        for (const double frequency : {20.0, 63.0, 200.0, 1000.0, 2500.0, 10000.0, 18000.0}) {
            CAPTURE(channel, frequency);
            const double expected =
                toDb(biquadFor(designed[channel], fileRate)
                         .magnitude(2.0 * std::numbers::pi * frequency / fileRate));
            CHECK(toDb(magnitudeAt(output[channel], frequency, deviceRate)) ==
                  Approx(expected - 6.0).margin(0.1));
        }
}

TEST_CASE("Each speaker takes its own file, and one without an impulse response stays in time",
          "[monitor-correction][3831]") {
    const TempFolder folder;
    Rig rig;
    REQUIRE_FALSE(rig.profiles.import(folder.wav("left.wav", {impulseOf(kCut, kRate, 4096, 200)}),
                                      ImportTarget::Left));
    REQUIRE_FALSE(rig.profiles.import(folder.text("right.txt", kSettings), ImportTarget::Right));
    CHECK(rig.profiles.current()->speakers[0].source == "left.wav");
    CHECK(rig.profiles.current()->speakers[1].bands.size() == 2);

    Rig fresh(*rig.profiles.current());
    CHECK(fresh.device.latencySamples() == 200);
    const auto output = fresh.impulse();
    CHECK(peakIndex(output[0]) == 200);
    CHECK(peakIndex(output[1]) == 200);
}

TEST_CASE("A file that cannot be used leaves the correction as it was",
          "[monitor-correction][3831]") {
    const TempFolder folder;
    CorrectionProfiles profiles;
    const auto good = folder.text("good.txt", kSettings);
    CHECK(profiles.import(good, ImportTarget::Both)->problem == ImportProblem::NoOutput);
    profiles.setCurrentOutput(kOutput);
    REQUIRE_FALSE(profiles.import(good, ImportTarget::Both));
    const auto before = profiles.current();

    const auto refused = [&](const juce::File& file, ImportTarget target) {
        const auto problem = profiles.import(file, target);
        REQUIRE(problem.has_value());
        CHECK(profiles.current() == before);
        return problem->problem;
    };
    const auto taps = impulseOf(kCut, kRate, 512);
    auto broken = taps;
    broken[10] = std::numeric_limits<float>::quiet_NaN();

    CHECK(refused(folder.folder.getChildFile("missing.wav"), ImportTarget::Both) ==
          ImportProblem::Unreadable);
    CHECK(refused(folder.text("noise.wav", "not audio"), ImportTarget::Both) ==
          ImportProblem::Unreadable);
    CHECK(refused(folder.text("spl.txt", "20 80.1"), ImportTarget::Both) ==
          ImportProblem::NoFilters);
    CHECK(refused(folder.wav("quad.wav", {taps, taps, taps, taps}), ImportTarget::Both) ==
          ImportProblem::TooManyChannels);
    CHECK(refused(folder.wav("stereo.wav", {taps, taps}), ImportTarget::Left) ==
          ImportProblem::StereoForOneSpeaker);
    CHECK(refused(folder.wav("half.wav", {taps, std::vector<float>(512, 0.0f)}),
                  ImportTarget::Both) == ImportProblem::Silent);
    CHECK(refused(folder.wav("nan.wav", {broken}), ImportTarget::Both) ==
          ImportProblem::InvalidSamples);
    CHECK(refused(folder.wav("long.wav", {std::vector<float>(262145, 0.5f)}), ImportTarget::Both) ==
          ImportProblem::TooLong);
}

TEST_CASE("Corrections are kept per output, on disk", "[monitor-correction][3831]") {
    const TempFolder folder;
    const auto store = folder.folder.getChildFile("store");
    const MonitorOutput secondPair{.device = "Interface", .channels = {2, 3}};
    const MonitorOutput headphones{.device = "Headphones", .channels = {0, 1}};
    {
        CorrectionProfiles profiles;
        profiles.setDirectory(store);
        profiles.setCurrentOutput(kOutput);
        REQUIRE_FALSE(profiles.import(
            folder.wav("room.wav", {impulseOf(kCut, 44100.0, 600)}, 44100.0), ImportTarget::Both));
        profiles.setCurrentOutput(secondPair);
        CHECK(profiles.current() == nullptr);
        REQUIRE_FALSE(profiles.import(folder.text("room.txt", kSettings), ImportTarget::Right));
    }

    CorrectionProfiles again;
    again.setDirectory(store);
    again.setCurrentOutput(kOutput);
    REQUIRE(again.current() != nullptr);
    CHECK(again.current()->speakers[0].taps == impulseOf(kCut, 44100.0, 600));
    CHECK(again.current()->speakers[0].tapRate == 44100.0);
    CHECK(again.current()->speakers[1].source == "room.wav");
    again.setCurrentOutput(secondPair);
    REQUIRE(again.current() != nullptr);
    CHECK(again.current()->speakers[0].isEmpty());
    CHECK(again.current()->speakers[1].bands == std::vector<Band>{kCut, kBoost});
    again.setCurrentOutput(headphones);
    CHECK(again.current() == nullptr);

    SECTION("removing one leaves no file of it behind") {
        again.setCurrentOutput(kOutput);
        REQUIRE_FALSE(again.setCorrection({}));
        CHECK(again.current() == nullptr);
        CHECK(store.findChildFiles(juce::File::findFiles, false, "*.wav").isEmpty());
    }
    SECTION("a damaged index is no corrections rather than a failure") {
        store.getChildFile("profiles.json").replaceWithText("{ not json");
        CorrectionProfiles damaged;
        damaged.setDirectory(store);
        damaged.setCurrentOutput(kOutput);
        CHECK(damaged.current() == nullptr);
        CHECK_FALSE(damaged.import(folder.text("room.txt", kSettings), ImportTarget::Both));
    }
    SECTION("a folder that cannot be written is an error, and changes nothing") {
        CorrectionProfiles blocked;
        blocked.setDirectory(folder.text("a-file", "in the way"));
        blocked.setCurrentOutput(kOutput);
        const auto problem = blocked.import(folder.text("room.txt", kSettings), ImportTarget::Both);
        REQUIRE(problem.has_value());
        CHECK(problem->problem == ImportProblem::NotSaved);
        CHECK(blocked.current() == nullptr);
    }
}

TEST_CASE("Without a profile the output passes untouched", "[monitor-correction][3831]") {
    Rig rig;
    const auto input = sine(997.0, 4096);
    const auto output = rig.render(input);
    CHECK(output[0] == input);
    CHECK(output[1] == input);
    CHECK(rig.device.latencySamples() == 0);
}

TEST_CASE("A boost is trimmed so a full-scale tone cannot clip", "[monitor-correction][3831]") {
    const double frequency = GENERATE(63.0, 900.0, 2500.0, 2600.0, 12000.0);
    Rig rig(
        bothSpeakers({kBoost, {.type = BandType::HighShelf, .frequency = 8000.0, .gainDb = 5.0}}));
    const auto output = rig.render(sine(frequency, 48000, kRate, 1.0f));
    const auto loudest = std::abs(output[0][static_cast<std::size_t>(peakIndex(std::vector<float>(
                                                output[0].begin() + 24000, output[0].end()))) +
                                            24000]);
    CHECK(loudest <= 1.0005f);
}

TEST_CASE("Bypass is as loud as the correction and as late", "[monitor-correction][3831]") {
    Correction correction = bothSpeakers({});
    for (auto& speaker : correction.speakers) {
        speaker.taps = impulseOf({.type = BandType::LowShelf, .frequency = 300.0, .gainDb = -8.0},
                                 kRate, 4096, 64);
        speaker.tapRate = kRate;
    }
    // Pink noise, weighted as loudness is measured.
    std::vector<float> pink(96000);
    juce::Random random(3831);
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f;
    for (auto& sample : pink) {
        const float white = (random.nextFloat() * 2.0f) - 1.0f;
        b0 = (0.99765f * b0) + (white * 0.0990460f);
        b1 = (0.96300f * b1) + (white * 0.2965164f);
        b2 = (0.57000f * b2) + (white * 1.0526913f);
        sample = (b0 + b1 + b2 + (white * 0.1848f)) * 0.1f;
    }
    const auto weighted = [](std::vector<float> samples) {
        for (const auto& section : {Biquad{1.53512485958697, -2.69169618940638, 1.19839281085285,
                                           -1.69065929318241, 0.73248077421585},
                                    Biquad{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621}}) {
            double z1 = 0.0, z2 = 0.0;
            for (auto& sample : samples) {
                const double x = sample;
                const double y = (section.b0 * x) + z1;
                z1 = (section.b1 * x) - (section.a1 * y) + z2;
                z2 = (section.b2 * x) - (section.a2 * y);
                sample = static_cast<float>(y);
            }
        }
        return rms(samples, 9600);
    };

    Rig corrected(correction);
    Rig bypassed(correction);
    bypassed.device.setBypassed(true);
    CHECK(toDb(weighted(corrected.render(pink)[0]) / weighted(bypassed.render(pink)[0])) ==
          Approx(0.0).margin(0.3));

    Rig dry(correction);
    dry.device.setBypassed(true);
    const auto impulse = dry.impulse();
    CHECK(peakIndex(impulse[0]) == 64);
    CHECK(impulse[0][63] == 0.0f);
    CHECK(impulse[0][65] == 0.0f);
}

TEST_CASE("Toggling and changing the correction makes no click", "[monitor-correction][3831]") {
    const auto input = sine(200.0, 96000);
    Correction impulse = bothSpeakers({});
    for (auto& speaker : impulse.speakers) {
        speaker.taps = impulseOf(kCut, kRate, 8192, 30);
        speaker.tapRate = kRate;
    }
    const auto start = bothSpeakers({kCut, kBoost});

    Rig rig(start);
    const float steady = roughness(input, 0);
    const auto settle = rig.render(input);

    // Each change lands mid-tone, and the tone carries on through it.
    const auto afterChange = [&](auto&& change) {
        auto lead = sine(200.0, 9600);
        const auto before = rig.render(lead);
        change();
        const auto after = rig.render(input);
        std::vector<float> joined(before[0].end() - 2400, before[0].end());
        joined.insert(joined.end(), after[0].begin(), after[0].end());
        return roughness(joined, 0);
    };
    CHECK(afterChange([&] { rig.device.setBypassed(true); }) < steady * 1.3f);
    CHECK(afterChange([&] { rig.device.setBypassed(false); }) < steady * 1.3f);
    CHECK(afterChange([&] { REQUIRE_FALSE(rig.profiles.setCorrection(impulse)); }) < steady * 1.3f);
    CHECK(rig.device.latencySamples() == 30);
    CHECK(afterChange([&] { REQUIRE_FALSE(rig.profiles.setCorrection({})); }) < steady * 1.3f);
    CHECK(afterChange([&] { REQUIRE_FALSE(rig.profiles.setCorrection(start)); }) < steady * 1.3f);
    CHECK(afterChange([&] { rig.profiles.setCurrentOutput({"Other", {0, 1}}); }) < steady * 1.3f);

    // The last change has no profile, so what is heard is the input again.
    const auto end = rig.render(input);
    CHECK(end[0] == input);
}

TEST_CASE("Nothing is allocated or freed on the audio thread", "[monitor-correction][3831]") {
    if (!magda::test::allocationWatchWorks())
        SKIP("the allocator is not counted here");

    Correction impulse = bothSpeakers({});
    for (auto& speaker : impulse.speakers) {
        speaker.taps = impulseOf(kCut, 44100.0, 20000, 30);
        speaker.tapRate = 44100.0;
    }
    Rig rig(impulse);
    juce::AudioBuffer<float> buffer(2, kBlock);
    magda::test::DeviceTestBlock block(buffer);
    const auto heapTraffic = [&] {
        const magda::test::AllocationWatch watch;
        for (int i = 0; i < 400; ++i)
            rig.device.process(block.context);
        return watch.total();
    };

    CHECK(heapTraffic() == 0);
    REQUIRE_FALSE(rig.profiles.setCorrection(bothSpeakers({kCut, kBoost})));
    CHECK(heapTraffic() == 0);
    REQUIRE_FALSE(rig.profiles.setCorrection(impulse));
    CHECK(heapTraffic() == 0);
    rig.device.setBypassed(true);
    CHECK(heapTraffic() == 0);
    REQUIRE_FALSE(rig.profiles.setCorrection({}));
    CHECK(heapTraffic() == 0);
}
