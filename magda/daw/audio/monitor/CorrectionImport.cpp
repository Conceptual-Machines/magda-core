// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "CorrectionImport.hpp"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <regex>
#include <string>

namespace magda::daw::audio::monitor {

namespace {

constexpr juce::int64 kMaxTaps = 262144;
constexpr juce::int64 kMaxTextBytes = 1 << 20;
constexpr double kButterworthQ = 0.7071067811865476;

using Speakers = std::vector<SpeakerCorrection>;  ///< One for a mono source, or left and right.

std::unexpected<ImportError> failure(ImportProblem problem, const juce::String& detail = {}) {
    return std::unexpected(ImportError{problem, detail});
}

/// Drops the spaces some locales group thousands with, so a number is one token.
juce::String withoutGroupingSpaces(const juce::String& text) {
    return text.removeCharacters(juce::String(juce::CharPointer_UTF8("\xc2\xa0\xe2\x80\xaf"
                                                                     "\xe2\x80\x89'")));
}

/// The number after @p label, whose decimal mark is a point or a comma.
std::optional<double> numberAfter(const std::string& text, const char* label) {
    std::smatch match;
    const std::regex pattern(std::string(label) + R"(\s*([-+]?[0-9][0-9.,]*))", std::regex::icase);
    if (!std::regex_search(text, match, pattern))
        return std::nullopt;
    auto digits = match[1].str();
    // With both marks present the last is the decimal one.
    if (const auto mark = digits.find_last_of(".,"); mark != std::string::npos) {
        auto whole = digits.substr(0, mark);
        std::erase_if(whole, [](char c) { return c == '.' || c == ','; });
        digits = whole + '.' + digits.substr(mark + 1);
    }
    return juce::String(digits).getDoubleValue();
}

/// Fc, where REW may group thousands: "1.234 Hz" is 1234 and not 1.234.
std::optional<double> centreFrequency(const std::string& text) {
    std::smatch grouped;
    static const std::regex pattern(R"(Fc\s*([0-9]{1,2})[.,]([0-9]{3})\s*(Hz|$))",
                                    std::regex::icase);
    if (std::regex_search(text, grouped, pattern))
        return juce::String(grouped[1].str() + grouped[2].str()).getDoubleValue();
    return numberAfter(text, R"(\bFc)");
}

double qFromBandwidth(double octaves) {
    return 1.0 / (2.0 * std::sinh(std::log(2.0) * 0.5 * octaves));
}

double qFromShelfSlope(double slope, double gainDb) {
    const double amp = std::pow(10.0, gainDb / 40.0);
    return 1.0 / std::sqrt(((amp + (1.0 / amp)) * ((1.0 / slope) - 1.0)) + 2.0);
}

struct FilterType {
    BandType type = BandType::Peak;
    std::optional<double> defaultQ{};
    std::optional<double> shelfSlope{};  ///< In the cookbook's S, where 12 dB per octave is one.
    bool cornerFrequency = false;        ///< Fc is the shelf's corner, not the middle of its slope.
};

/// REW's name for a filter, in the terms of a band, or null for one there is no band for.
std::optional<FilterType> filterTypeFor(const juce::String& name) {
    const auto id = name.toUpperCase().removeCharacters(" \t");
    if (id == "PK" || id == "PEQ" || id == "MODAL")
        return FilterType{.type = BandType::Peak};
    if (id == "LP" || id == "LPQ")
        return FilterType{.type = BandType::LowPass, .defaultQ = kButterworthQ};
    if (id == "HP" || id == "HPQ")
        return FilterType{.type = BandType::HighPass, .defaultQ = kButterworthQ};
    if (id == "LP1")
        return FilterType{.type = BandType::LowPassFirstOrder, .defaultQ = kButterworthQ};
    if (id == "HP1")
        return FilterType{.type = BandType::HighPassFirstOrder, .defaultQ = kButterworthQ};
    if (id == "NO")
        return FilterType{.type = BandType::Notch, .defaultQ = 30.0};
    if (id == "AP")
        return FilterType{.type = BandType::AllPass};

    const bool low = id.startsWith("LS");
    if (!low && !id.startsWith("HS"))
        return std::nullopt;
    FilterType shelf{.type = low ? BandType::LowShelf : BandType::HighShelf};
    const auto variant = id.substring(2);
    if (variant.isEmpty() || variant == "C") {
        shelf.shelfSlope = 0.9;
    } else if (variant == "6DB" || variant == "12DB") {
        shelf.shelfSlope = variant == "6DB" ? 0.5 : 1.0;
        shelf.cornerFrequency = true;
    } else {
        return std::nullopt;
    }
    return shelf;
}

bool isShelf(BandType type) {
    return type == BandType::LowShelf || type == BandType::HighShelf;
}

/// The band @p settings describe, or null when a value it needs is missing or out of range.
std::optional<Band> bandFrom(const FilterType& type, const std::string& settings) {
    Band band{.type = type.type};
    const auto frequency = centreFrequency(settings);
    const auto gain = numberAfter(settings, R"(\bGain)");
    auto q = numberAfter(settings, R"(\bQ)");
    if (const auto bandwidth = numberAfter(settings, R"(\bBW\s*Oct)"); !q && bandwidth)
        q = qFromBandwidth(*bandwidth);

    const bool needsGain = type.type == BandType::Peak || isShelf(type.type);
    if (!frequency || *frequency <= 0.0 || (needsGain && !gain))
        return std::nullopt;
    band.frequency = *frequency;
    band.gainDb = needsGain ? *gain : 0.0;

    if (!q && type.shelfSlope) {
        q = qFromShelfSlope(*type.shelfSlope, band.gainDb);
        if (type.cornerFrequency) {
            const double toMiddle = std::pow(10.0, std::abs(band.gainDb) / 80.0 / *type.shelfSlope);
            band.frequency *= type.type == BandType::LowShelf ? toMiddle : 1.0 / toMiddle;
        }
    }
    if (!q)
        q = type.defaultQ;
    if (!q || !std::isfinite(*q) || *q <= 0.0)
        return std::nullopt;
    band.q = *q;
    return band;
}

std::expected<Speakers, ImportError> readFilterSettings(const juce::File& file) {
    auto bands = parseFilterSettings(file.loadFileAsString());
    if (!bands)
        return std::unexpected(bands.error());
    return Speakers{SpeakerCorrection{.source = file.getFileName(), .bands = std::move(*bands)}};
}

std::expected<Speakers, ImportError> readImpulseResponse(const juce::File& file,
                                                         juce::AudioFormatReader& reader) {
    if (reader.sampleRate <= 0.0 || reader.lengthInSamples <= 0 || reader.bitsPerSample > 32)
        return failure(ImportProblem::Unreadable);
    if (reader.numChannels > kSpeakers)
        return failure(ImportProblem::TooManyChannels);
    if (reader.lengthInSamples > kMaxTaps)
        return failure(ImportProblem::TooLong);

    const auto length = static_cast<int>(reader.lengthInSamples);
    juce::AudioBuffer<float> audio(static_cast<int>(reader.numChannels), length);
    if (!reader.read(&audio, 0, length, 0, true, true))
        return failure(ImportProblem::Unreadable);

    Speakers speakers;
    for (int channel = 0; channel < audio.getNumChannels(); ++channel) {
        const auto* samples = audio.getReadPointer(channel);
        if (!std::all_of(samples, samples + length, [](float x) { return std::isfinite(x); }))
            return failure(ImportProblem::InvalidSamples);
        if (audio.getMagnitude(channel, 0, length) < 1.0e-6f)
            return failure(ImportProblem::Silent);
        speakers.push_back({.source = file.getFileName(),
                            .taps = std::vector<float>(samples, samples + length),
                            .tapRate = reader.sampleRate});
    }
    return speakers;
}

std::expected<Speakers, ImportError> readCorrectionFile(const juce::File& file) {
    auto stream = file.createInputStream();
    if (stream == nullptr)
        return failure(ImportProblem::Unreadable);
    juce::WavAudioFormat wav;
    if (const std::unique_ptr<juce::AudioFormatReader> reader{
            wav.createReaderFor(stream.release(), true)})
        return readImpulseResponse(file, *reader);
    if (file.hasFileExtension("wav;wave") || file.getSize() > kMaxTextBytes)
        return failure(ImportProblem::Unreadable);
    return readFilterSettings(file);
}

}  // namespace

std::expected<std::vector<Band>, ImportError> parseFilterSettings(const juce::String& text) {
    static const std::regex filterLine(R"(^\s*Filter\s*[0-9]*\s*:\s*ON\s+(.*?)\s*$)",
                                       std::regex::icase);
    static const std::regex typeAndSettings(R"(^(.*?)\s*(\bFc\b.*)?$)", std::regex::icase);

    std::vector<Band> bands;
    for (const auto& rawLine : juce::StringArray::fromLines(text)) {
        const auto line = withoutGroupingSpaces(rawLine).toStdString();
        std::smatch filter;
        if (!std::regex_match(line, filter, filterLine))
            continue;
        const auto body = filter[1].str();
        std::smatch parts;
        std::regex_match(body, parts, typeAndSettings);
        const auto name = juce::String(parts[1].str()).trim();
        if (name.equalsIgnoreCase("None"))
            continue;

        const auto type = filterTypeFor(name);
        if (!type)
            return failure(ImportProblem::UnsupportedFilter, name);
        const auto band = bandFrom(*type, parts[2].str());
        if (!band)
            return failure(ImportProblem::IncompleteFilter, rawLine.trim());
        bands.push_back(*band);
    }
    if (bands.empty())
        return failure(ImportProblem::NoFilters);
    return bands;
}

std::expected<Correction, ImportError> importCorrection(const juce::File& file, ImportTarget target,
                                                        const Correction& current) {
    auto speakers = readCorrectionFile(file);
    if (!speakers)
        return std::unexpected(speakers.error());
    if (target != ImportTarget::Both && speakers->size() > 1)
        return failure(ImportProblem::StereoForOneSpeaker);

    auto result = current;
    if (target != ImportTarget::Right)
        result.speakers[0] = speakers->front();
    if (target != ImportTarget::Left)
        result.speakers[1] = speakers->back();
    return result;
}

}  // namespace magda::daw::audio::monitor
