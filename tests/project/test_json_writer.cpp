// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <iterator>
#include <limits>

#include "magda/daw/project/serialization/JsonWriter.hpp"
#include "magda/daw/project/serialization/ProjectStore.hpp"

using magda::ser::toJsonText;

namespace {

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> properties) {
    auto* result = new juce::DynamicObject();
    for (const auto& [name, value] : properties)
        result->setProperty(name, value);
    return juce::var(result);
}

juce::var array(std::initializer_list<juce::var> items) {
    juce::Array<juce::var> result;
    for (const auto& item : items)
        result.add(item);
    return result;
}

void requireSameAsJuce(const juce::var& value) {
    const auto expected = juce::JSON::toString(value, true);
    const auto written = toJsonText(value);
    REQUIRE(written.getNumBytesAsUTF8() == expected.getNumBytesAsUTF8());
    REQUIRE(written == expected);
}

juce::String randomText(juce::Random& random) {
    // Weighted towards what needs escaping, plus 2-, 3- and 4-byte UTF-8.
    static const juce::juce_wchar pool[] = {0x01, 0x08, 0x09,  0x0a,  0x0b,   0x0c,   0x0d,
                                            0x1f, '"',  '\\',  '/',   ' ',    'a',    '~',
                                            0x7f, 0xe9, 0x7ff, 0x800, 0x65e5, 0xfffd, 0x1f3b8};
    juce::String text;
    const auto length = random.nextInt(40);
    for (int i = 0; i < length; ++i)
        text += juce::String::charToString(
            random.nextInt(3) == 0 ? pool[random.nextInt(static_cast<int>(std::size(pool)))]
                                   : static_cast<juce::juce_wchar>(0x20 + random.nextInt(0x5f)));
    return text;
}

juce::var randomValue(juce::Random& random, int depth) {
    switch (random.nextInt(depth > 0 ? 9 : 6)) {
        case 0:
            return randomText(random);
        case 1:
            return random.nextInt();
        case 2:
            return random.nextInt64();
        case 3:
            return (random.nextDouble() - 0.5) * std::pow(10.0, random.nextInt(40) - 20);
        case 4:
            return random.nextBool();
        case 5:
            return {};
        case 6:
        case 7: {
            auto* result = new juce::DynamicObject();
            const auto size = random.nextInt(6);
            for (int i = 0; i < size; ++i)
                result->setProperty(randomText(random) + juce::String(i),
                                    randomValue(random, depth - 1));
            return juce::var(result);
        }
        default: {
            juce::Array<juce::var> result;
            const auto size = random.nextInt(6);
            for (int i = 0; i < size; ++i)
                result.add(randomValue(random, depth - 1));
            return result;
        }
    }
}

struct CustomJson : juce::DynamicObject {
    void writeAsJSON(juce::OutputStream& out, const juce::JSON::FormatOptions&) override {
        out << "\"custom\"";
    }
};

}  // namespace

TEST_CASE("JSON writer matches juce::JSON::toString on one line", "[project][json]") {
    SECTION("scalars and empty containers") {
        for (const auto& value :
             {juce::var(), juce::var::undefined(), juce::var(true), juce::var(false), juce::var(0),
              juce::var(-42), juce::var(static_cast<juce::int64>(1) << 53), juce::var(0.1),
              juce::var(-0.0), juce::var(1e300), juce::var(1e-300), juce::var(123456789.123456789),
              juce::var(std::numeric_limits<double>::quiet_NaN()),
              juce::var(std::numeric_limits<double>::infinity()), juce::var(juce::String()),
              juce::var(juce::Array<juce::var>()), juce::var(new juce::DynamicObject())})
            requireSameAsJuce(value);
    }

    SECTION("every ASCII character, in a value and in a key") {
        juce::String all;
        for (juce::juce_wchar c = 1; c < 128; ++c)
            all += juce::String::charToString(c);
        requireSameAsJuce(all);
        requireSameAsJuce(object({{all.toRawUTF8(), all}}));
    }

    SECTION("non-ASCII text stays UTF-8") {
        requireSameAsJuce(
            juce::String(juce::CharPointer_UTF8("caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac "
                                                "\xf0\x9f\x8e\xb8")));
    }

    SECTION("nested documents") {
        requireSameAsJuce(
            object({{"tracks", array({object({{"name", "Bass"}}), object({{"empty", {}}})})},
                    {"tempo", 120.5},
                    {"state", "line\none\t\"quoted\""}}));
    }

    SECTION("generated documents") {
        juce::Random random(3675);
        for (int i = 0; i < 200; ++i)
            requireSameAsJuce(randomValue(random, 5));
    }

    SECTION("an object that writes its own JSON is left to it") {
        requireSameAsJuce(juce::var(new CustomJson()));
    }
}

TEST_CASE("Project store canonical text is unchanged by the JSON writer", "[project][json]") {
    // Already in key order, so JUCE's text is the canonical text slices were hashed from.
    const auto value = object({{"a", 1}, {"b", array({"x\ny", 2.5})}, {"c", {}}});
    REQUIRE(magda::ProjectStore::canonical(value) == juce::JSON::toString(value, true));
}

TEST_CASE("A streamed compressed write matches the written text", "[project][json]") {
    const auto value =
        object({{"name", juce::String::fromUTF8("x\"y\xc3\xa9")}, {"items", array({1, 2.5, {}})}});
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("magda-json-writer-" + juce::Uuid().toString());
    REQUIRE(dir.createDirectory().wasOk());
    const auto streamed = dir.getChildFile("streamed.mgd");
    const auto fromText = dir.getChildFile("text.mgd");

    juce::String error;
    REQUIRE(magda::writeCompressedText(
        streamed, [&value](juce::OutputStream& out) { magda::ser::writeJson(out, value); }, error));
    REQUIRE(magda::writeCompressedText(fromText, toJsonText(value), error));

    const auto decompress = [](const juce::File& file) {
        juce::FileInputStream input(file);
        juce::GZIPDecompressorInputStream gzip(input);
        return gzip.readEntireStreamAsString();
    };
    CHECK(decompress(streamed) == juce::JSON::toString(value, true));
    CHECK(decompress(streamed) == decompress(fromText));
    dir.deleteRecursively();
}

TEST_CASE("JSON writer benchmark on a real project", "[.jsonbench]") {
    // MAGDA_BENCH_MGD names a saved .mgd; a large plug-in state shows the difference.
    const auto path = juce::SystemStats::getEnvironmentVariable("MAGDA_BENCH_MGD", {});
    REQUIRE(path.isNotEmpty());
    juce::FileInputStream input{juce::File(path)};
    juce::GZIPDecompressorInputStream gzip(input);
    const auto json = juce::JSON::parse(gzip.readEntireStreamAsString());
    REQUIRE(json.isObject());

    auto start = juce::Time::getMillisecondCounterHiRes();
    const auto expected = juce::JSON::toString(json, true);
    const auto juceMs = juce::Time::getMillisecondCounterHiRes() - start;
    start = juce::Time::getMillisecondCounterHiRes();
    const auto written = toJsonText(json);
    const auto writerMs = juce::Time::getMillisecondCounterHiRes() - start;

    WARN(juce::String(expected.getNumBytesAsUTF8() / 1.0e6, 1)
         << " MB of JSON: juce::JSON " << juce::String(juce::roundToInt(juceMs))
         << " ms, JsonWriter " << juce::String(juce::roundToInt(writerMs)) << " ms");
    REQUIRE(written == expected);
}
