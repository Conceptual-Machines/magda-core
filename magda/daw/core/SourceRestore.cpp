// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SourceRestore.hpp"

#include <set>

#include "SourcePool.hpp"

namespace magda {

std::optional<EditOperation> sourcesRestoreOperation(const std::vector<ClipInfo>& clips) {
    std::set<SourceId> ids;
    for (const auto& clip : clips)
        if (clip.isAudio())
            for (const auto& event : clip.audio().events)
                if (event.sourceId != INVALID_SOURCE_ID)
                    ids.insert(event.sourceId);
    juce::Array<juce::var> sources;
    for (const auto id : ids) {
        const auto* source = SourcePool::getInstance().get(id);
        if (source == nullptr)
            continue;
        sources.add(editParams({{"id", source->id},
                                {"filePath", source->filePath},
                                {"durationSeconds", source->durationSeconds},
                                {"sampleRate", source->sampleRate},
                                {"detectedBpm", source->detectedBpm},
                                {"detectedKeyRoot", juce::String(source->detectedKeyRoot)},
                                {"detectedKeyScale", juce::String(source->detectedKeyScale)}}));
    }
    if (sources.isEmpty())
        return std::nullopt;
    return EditOperation{"sources.restore", editParams({{"sources", sources}})};
}

std::optional<std::vector<Source>> readSourcesRestore(const juce::var& params,
                                                      juce::String& error) {
    std::vector<Source> out;
    for (const auto& item : *params["sources"].getArray()) {
        Source source;
        source.id = static_cast<SourceId>(static_cast<int>(item["id"]));
        source.filePath = item["filePath"].toString();
        source.durationSeconds = static_cast<double>(item["durationSeconds"]);
        source.sampleRate = static_cast<double>(item["sampleRate"]);
        source.detectedBpm = static_cast<double>(item["detectedBpm"]);
        source.detectedKeyRoot = item["detectedKeyRoot"].toString().toStdString();
        source.detectedKeyScale = item["detectedKeyScale"].toString().toStdString();
        if (source.id == INVALID_SOURCE_ID || !juce::File::isAbsolutePath(source.filePath)) {
            error = "source " + juce::String(source.id) + " needs an id and an absolute filePath";
            return std::nullopt;
        }
        out.push_back(std::move(source));
    }
    return out;
}

std::optional<juce::String> poolSources(const std::vector<Source>& sources) {
    auto& pool = SourcePool::getInstance();
    for (const auto& source : sources) {
        const auto byPath = pool.findByPath(source.filePath);
        const auto* byId = pool.get(source.id);
        if (byPath == source.id)
            continue;
        if (byPath != INVALID_SOURCE_ID || byId != nullptr)
            return "source " + juce::String(source.id) + " or its file is pooled as another source";
    }
    for (const auto& source : sources)
        if (pool.get(source.id) == nullptr)
            pool.insert(source);
    return std::nullopt;
}

}  // namespace magda
