// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "JsonWriter.hpp"

#include <typeinfo>

namespace magda::ser {
namespace {

void writeEscapedByte(juce::OutputStream& out, unsigned char c) {
    switch (c) {
        case '"':
            out.write("\\\"", 2);
            break;
        case '\\':
            out.write("\\\\", 2);
            break;
        case '\b':
            out.write("\\b", 2);
            break;
        case '\f':
            out.write("\\f", 2);
            break;
        case '\t':
            out.write("\\t", 2);
            break;
        case '\r':
            out.write("\\r", 2);
            break;
        case '\n':
            out.write("\\n", 2);
            break;
        default: {
            // JUCE's other ASCII control characters: \u and four lowercase hex digits.
            static constexpr char hex[] = "0123456789abcdef";
            const char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0xf]};
            out.write(escaped, sizeof(escaped));
        }
    }
}

// JUCE's default UTF-8 encoding writes every character from U+0020 up unchanged, and the
// bytes of a multi-byte UTF-8 sequence are all 0x80 or above, so only single bytes below
// 0x20, '"' and '\\' break a run.
void writeString(juce::OutputStream& out, const char* text) {
    out.writeByte('"');
    const char* run = text;
    const char* p = text;
    for (; *p != 0; ++p) {
        const auto c = static_cast<unsigned char>(*p);
        if (c >= 0x20 && c != '"' && c != '\\')
            continue;
        out.write(run, static_cast<size_t>(p - run));
        writeEscapedByte(out, c);
        run = p + 1;
    }
    out.write(run, static_cast<size_t>(p - run));
    out.writeByte('"');
}

}  // namespace

void writeJson(juce::OutputStream& out, const juce::var& value) {
    if (value.isString()) {
        writeString(out, value.toString().toRawUTF8());
    } else if (const auto* array = value.getArray()) {
        out.writeByte('[');
        for (int i = 0; i < array->size(); ++i) {
            if (i > 0)
                out.write(", ", 2);
            writeJson(out, array->getReference(i));
        }
        out.writeByte(']');
    } else if (auto* object = value.getDynamicObject();
               object != nullptr && typeid(*object) == typeid(juce::DynamicObject)) {
        out.writeByte('{');
        const auto& properties = object->getProperties();
        for (int i = 0; i < properties.size(); ++i) {
            if (i > 0)
                out.write(", ", 2);
            writeString(out, properties.getName(i).toString().toRawUTF8());
            out.write(": ", 2);
            writeJson(out, properties.getValueAt(i));
        }
        out.writeByte('}');
    } else {
        // Numbers, bools, null, and objects that override writeAsJSON: JUCE's own writer.
        juce::JSON::writeToStream(out, value, true);
    }
}

juce::String toJsonText(const juce::var& value) {
    juce::MemoryOutputStream text(1 << 16);
    writeJson(text, value);
    return text.toUTF8();
}

}  // namespace magda::ser
