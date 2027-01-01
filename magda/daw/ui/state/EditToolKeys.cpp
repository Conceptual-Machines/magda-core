// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "EditToolKeys.hpp"

#include <algorithm>
#include <memory>

#include "core/Config.hpp"

namespace magda {

namespace {

/** @brief @p surface's name in config.json. */
const char* idOf(EditSurface surface) {
    switch (surface) {
        case EditSurface::Arrangement:
            return "arrangement";
        case EditSurface::MidiEditor:
            return "midiEditor";
        case EditSurface::AudioEditor:
            return "audioEditor";
        case EditSurface::GainEnvelope:
            return "gainEnvelope";
    }
    return "";
}

/** @brief @p tool's name in config.json. */
const char* idOf(EditTool tool) {
    switch (tool) {
        case EditTool::Pointer:
            return "pointer";
        case EditTool::Pencil:
            return "pencil";
        case EditTool::Slice:
            return "slice";
        case EditTool::Glue:
            return "glue";
        case EditTool::Erase:
            return "erase";
        case EditTool::Line:
            return "line";
        case EditTool::Flat:
            return "flat";
        case EditTool::Marker:
            return "marker";
        case EditTool::Label:
            return "label";
        case EditTool::Move:
            return "move";
        case EditTool::Range:
            return "range";
    }
    return "";
}

juce::Identifier savedKey(EditSurface surface, EditTool tool) {
    return juce::String(idOf(surface)) + "." + idOf(tool);
}

}  // namespace

const std::vector<EditTool>& editToolsOf(EditSurface surface) {
    static const std::vector<EditTool> clips{EditTool::Pointer, EditTool::Pencil, EditTool::Slice,
                                             EditTool::Glue,    EditTool::Erase,  EditTool::Move,
                                             EditTool::Range};
    static const std::vector<EditTool> notes{EditTool::Pointer, EditTool::Pencil, EditTool::Slice,
                                             EditTool::Glue, EditTool::Erase};
    static const std::vector<EditTool> audio{EditTool::Pointer, EditTool::Label, EditTool::Marker};
    static const std::vector<EditTool> envelope{EditTool::Line, EditTool::Pencil, EditTool::Flat};
    switch (surface) {
        case EditSurface::AudioEditor:
            return audio;
        case EditSurface::GainEnvelope:
            return envelope;
        case EditSurface::Arrangement:
            return clips;
        case EditSurface::MidiEditor:
            break;
    }
    return notes;
}

EditToolKeyMap::EditToolKeyMap() {
    resetToDefaults();
}

const std::vector<juce::KeyPress>& EditToolKeyMap::keysFor(EditSurface surface,
                                                           EditTool tool) const {
    static const std::vector<juce::KeyPress> none;
    const auto it = keys_.find({surface, tool});
    return it != keys_.end() ? it->second : none;
}

std::optional<EditTool> EditToolKeyMap::toolFor(EditSurface surface,
                                                const juce::KeyPress& key) const {
    for (const auto tool : editToolsOf(surface))
        if (const auto& keys = keysFor(surface, tool); std::ranges::find(keys, key) != keys.end())
            return tool;
    return std::nullopt;
}

void EditToolKeyMap::addKey(EditSurface surface, EditTool tool, const juce::KeyPress& key) {
    // Without the character, so caps lock doesn't stop the key matching.
    const juce::KeyPress bare(key.getKeyCode(), key.getModifiers().withoutMouseButtons(), 0);
    auto& keys = keys_[{surface, tool}];
    if (std::ranges::find(keys, bare) == keys.end())
        keys.push_back(bare);
}

void EditToolKeyMap::removeKey(EditSurface surface, EditTool tool, int index) {
    auto& keys = keys_[{surface, tool}];
    if (juce::isPositiveAndBelow(index, static_cast<int>(keys.size())))
        keys.erase(keys.begin() + index);
}

void EditToolKeyMap::resetToDefaults() {
    keys_.clear();
    for (const auto surface : kEditSurfaces) {
        int code = '1';
        for (const auto tool : editToolsOf(surface))
            keys_[{surface, tool}] = {juce::KeyPress(code++)};
    }
}

juce::var EditToolKeyMap::toVar() const {
    const EditToolKeyMap defaults;
    auto saved = std::make_unique<juce::DynamicObject>();
    for (const auto surface : kEditSurfaces)
        for (const auto tool : editToolsOf(surface)) {
            const auto& keys = keysFor(surface, tool);
            if (keys == defaults.keysFor(surface, tool))
                continue;
            juce::Array<juce::var> descriptions;
            for (const auto& key : keys)
                descriptions.add(key.getTextDescription());
            saved->setProperty(savedKey(surface, tool), descriptions);
        }
    if (saved->getProperties().isEmpty())
        return {};
    return juce::var(saved.release());
}

void EditToolKeyMap::loadFromVar(const juce::var& saved) {
    resetToDefaults();
    for (const auto surface : kEditSurfaces)
        for (const auto tool : editToolsOf(surface)) {
            const auto* descriptions = saved[savedKey(surface, tool)].getArray();
            if (descriptions == nullptr)
                continue;
            keys_[{surface, tool}].clear();
            for (const auto& description : *descriptions)
                if (const auto key = juce::KeyPress::createFromDescription(description.toString());
                    key.isValid())
                    addKey(surface, tool, key);
        }
}

EditToolKeys& EditToolKeys::getInstance() {
    static EditToolKeys instance;
    return instance;
}

void EditToolKeys::set(const EditToolKeyMap& map) {
    map_ = map;
    sendChangeMessage();
}

void EditToolKeys::loadFromConfig() {
    EditToolKeyMap map;
    map.loadFromVar(Config::getInstance().getEditToolKeys());
    set(map);
}

}  // namespace magda
