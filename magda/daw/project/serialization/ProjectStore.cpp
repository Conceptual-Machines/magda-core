// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ProjectStore.hpp"

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <vector>

#include "JsonWriter.hpp"

namespace magda {
namespace {

constexpr int kStoreVersion = 1;
const juce::Identifier kStoreKey{"magdaStore"};
const juce::Identifier kBlobRef{"$blob"};
const juce::Identifier kPluginState{"pluginState"};

/// Top-level fields that change on every save: the manifest carries them, not the project slice.
bool isHeadKey(const juce::Identifier& name) {
    return name == juce::Identifier("magdaVersion") || name == juce::Identifier("schemaVersion") ||
           name == juce::Identifier("lastModified");
}

juce::var sortedKeys(const juce::var& value) {
    if (const auto* object = value.getDynamicObject()) {
        const auto& properties = object->getProperties();
        std::vector<int> order(static_cast<size_t>(properties.size()));
        std::iota(order.begin(), order.end(), 0);
        std::ranges::sort(order, [&properties](int a, int b) {
            return properties.getName(a).toString() < properties.getName(b).toString();
        });
        auto* sorted = new juce::DynamicObject();
        for (const auto i : order)
            sorted->setProperty(properties.getName(i), sortedKeys(properties.getValueAt(i)));
        return sorted;
    }
    if (const auto* array = value.getArray()) {
        juce::Array<juce::var> sorted;
        for (const auto& item : *array)
            sorted.add(sortedKeys(item));
        return sorted;
    }
    return value;
}

juce::String hashOf(const juce::String& text) {
    const auto* utf8 = text.toRawUTF8();
    return juce::SHA256(utf8, std::strlen(utf8)).toHexString();
}

bool isHash(const juce::String& text) {
    return text.length() == 64 && text.containsOnly("0123456789abcdef");
}

juce::var blobRef(const juce::String& hash) {
    auto* ref = new juce::DynamicObject();
    ref->setProperty(kBlobRef, hash);
    return ref;
}

bool hasProperty(const juce::var& object, const char* name) {
    const auto* dynamic = object.getDynamicObject();
    return dynamic != nullptr && dynamic->hasProperty(name);
}

/** @brief One document array split by track, with the runs that put it back in order. */
struct Partition {
    std::map<juce::String, juce::Array<juce::var>> groups;
    std::vector<std::pair<juce::String, int>> runs;

    void add(const juce::String& key, const juce::var& element) {
        groups[key].add(element);
        if (!runs.empty() && runs.back().first == key)
            ++runs.back().second;
        else
            runs.emplace_back(key, 1);
    }

    juce::var runsVar() const {
        juce::Array<juce::var> out;
        for (const auto& [key, count] : runs)
            out.add(juce::Array<juce::var>{key, count});
        return out;
    }
};

/// The elements of @p groups in the order @p runs gives; nullopt when the two disagree.
std::optional<juce::Array<juce::var>> interleave(
    const std::map<juce::String, juce::Array<juce::var>>& groups, const juce::var& runs,
    juce::String& error) {
    if (error.isNotEmpty())
        return std::nullopt;
    std::map<juce::String, int> taken;
    juce::Array<juce::var> out;
    const auto* list = runs.getArray();
    for (int r = 0; list != nullptr && r < list->size(); ++r) {
        const auto& run = list->getReference(r);
        const auto key = run[0].toString();
        const auto count = static_cast<int>(run[1]);
        const auto group = groups.find(key);
        auto& next = taken[key];
        if (group == groups.end() || count < 0 || next + count > group->second.size()) {
            error = "The manifest orders more elements of track " + key + " than its slice holds";
            return std::nullopt;
        }
        for (int i = 0; i < count; ++i)
            out.add(group->second[next++]);
    }
    for (const auto& [key, elements] : groups)
        if (taken[key] != elements.size()) {
            error = "The manifest leaves elements of track " + key + " out of its order";
            return std::nullopt;
        }
    return out;
}

/// A frozen manifest's file, `v<number>`; a crashed write's temporary file is not one.
bool isVersionFile(const juce::File& file) {
    const auto name = file.getFileName();
    return name.startsWith("v") && name.length() > 1 &&
           name.substring(1).containsOnly("0123456789");
}

/// Passes writes on to @p target and remembers whether one failed.
class CheckedStream : public juce::OutputStream {
  public:
    explicit CheckedStream(juce::OutputStream& target) : target_(target) {}

    bool failed() const {
        return failed_;
    }
    bool write(const void* data, size_t bytes) override {
        const bool written = target_.write(data, bytes);
        failed_ = failed_ || !written;
        return written;
    }
    void flush() override {
        target_.flush();
    }
    juce::int64 getPosition() override {
        return target_.getPosition();
    }
    bool setPosition(juce::int64 position) override {
        return target_.setPosition(position);
    }

  private:
    juce::OutputStream& target_;
    bool failed_ = false;
};

bool isAutomation(const juce::var& value) {
    const auto* object = value.getDynamicObject();
    return object != nullptr && object->getProperties().size() == 2 && value["lanes"].isArray() &&
           value["clips"].isArray();
}

/// Whether @p name is stored in a slice of its own rather than in the project slice.
bool splitsOut(const juce::Identifier& name, const juce::var& value) {
    if (name == juce::Identifier("tracks") || name == juce::Identifier("clips"))
        return value.isArray();
    if (name == juce::Identifier("masterTrack"))
        return value.isObject();
    if (name == juce::Identifier("automation"))
        return isAutomation(value);
    return name == juce::Identifier("sources");
}

}  // namespace

ProjectStore::ProjectStore(const juce::File& projectFile)
    : projectFile_(projectFile), objects_(directory().getChildFile("objects")) {}

juce::File ProjectStore::directory() const {
    return projectFile_.getSiblingFile(projectFile_.getFileNameWithoutExtension() + "_Versions");
}

juce::File ProjectStore::manifestsDirectory() const {
    return directory().getChildFile("manifests");
}

bool ProjectStore::exists() const {
    return directory().isDirectory();
}

bool ProjectStore::isManifest(const juce::var& json) {
    return hasProperty(json, "magdaStore");
}

juce::String ProjectStore::canonical(const juce::var& value) {
    return ser::toJsonText(sortedKeys(value));
}

juce::File ProjectStore::blobFile(const juce::String& hash) const {
    return objects_.getChildFile(hash.substring(0, 2)).getChildFile(hash.substring(2));
}

juce::String ProjectStore::put(const juce::var& value, juce::String& error) {
    const auto text = canonical(value);
    auto hash = hashOf(text);
    const auto file = blobFile(hash);
    if (file.existsAsFile())
        return hash;
    if (!file.getParentDirectory().createDirectory()) {
        error = "Failed to create " + file.getParentDirectory().getFullPathName();
        return {};
    }
    if (!writeCompressedText(file, text, error))
        return {};
    ++blobsWritten_;
    return hash;
}

std::optional<juce::var> ProjectStore::get(const juce::String& hash, juce::String& error) const {
    if (!isHash(hash)) {
        error = "The manifest names an invalid slice: " + hash;
        return std::nullopt;
    }
    juce::FileInputStream input(blobFile(hash));
    if (!input.openedOk()) {
        error = "Slice " + hash + " is missing from " + objects_.getFullPathName();
        return std::nullopt;
    }
    juce::GZIPDecompressorInputStream gzip(input);
    const auto text = gzip.readEntireStreamAsString();
    // fromString, not parse: a plugin state's slice is a bare JSON string.
    auto value = hashOf(text) == hash ? juce::JSON::fromString(text) : juce::var();
    if (value.isVoid()) {
        error = "Slice " + hash + " is corrupt";
        return std::nullopt;
    }
    return value;
}

std::optional<juce::var> ProjectStore::writeSlices(const juce::var& document, juce::String& error) {
    blobsWritten_ = 0;
    const auto* source = document.getDynamicObject();
    if (source == nullptr) {
        error = "The project document is not a JSON object";
        return std::nullopt;
    }

    juce::String failure;
    std::set<juce::String> objects;
    const auto store = [&](const juce::var& value) {
        auto hash = put(value, failure);
        if (hash.isNotEmpty())
            objects.insert(hash);
        return hash;
    };
    // Each plugin's state is a slice of its own, so one knob change rewrites one blob.
    std::function<juce::var(const juce::var&)> statesApart = [&](const juce::var& value) {
        if (const auto* object = value.getDynamicObject()) {
            auto* out = new juce::DynamicObject();
            for (const auto& property : object->getProperties()) {
                const auto isState = property.name == kPluginState && property.value.isString() &&
                                     property.value.toString().isNotEmpty();
                out->setProperty(property.name, isState ? blobRef(store(property.value))
                                                        : statesApart(property.value));
            }
            return juce::var(out);
        }
        if (const auto* array = value.getArray()) {
            juce::Array<juce::var> out;
            for (const auto& item : *array)
                out.add(statesApart(item));
            return juce::var(out);
        }
        return value;
    };
    const auto slices = [&store](const std::map<juce::String, juce::var>& byTrack) {
        auto* out = new juce::DynamicObject();
        for (const auto& [key, value] : byTrack)
            out->setProperty(key, store(value));
        return juce::var(out);
    };

    auto* manifest = new juce::DynamicObject();
    juce::var result(manifest);
    manifest->setProperty(kStoreKey, kStoreVersion);
    auto* head = new juce::DynamicObject();
    auto* project = new juce::DynamicObject();
    for (const auto& property : source->getProperties()) {
        if (isHeadKey(property.name))
            head->setProperty(property.name, property.value);
        else if (!splitsOut(property.name, property.value))
            project->setProperty(property.name, property.value);
    }
    manifest->setProperty("head", juce::var(head));
    manifest->setProperty("project", store(juce::var(project)));
    auto* order = new juce::DynamicObject();

    if (source->hasProperty("sources"))
        manifest->setProperty("sources", store(document["sources"]));
    if (splitsOut("masterTrack", document["masterTrack"]))
        manifest->setProperty("masterTrack", store(statesApart(document["masterTrack"])));

    if (splitsOut("tracks", document["tracks"])) {
        juce::Array<juce::var> tracks;
        for (const auto& track : *document["tracks"].getArray())
            tracks.add(store(statesApart(track)));
        manifest->setProperty("tracks", tracks);
    }

    if (splitsOut("clips", document["clips"])) {
        Partition clips;
        for (const auto& clip : *document["clips"].getArray())
            clips.add(clip["trackId"].toString(), clip);
        std::map<juce::String, juce::var> byTrack;
        for (const auto& [key, elements] : clips.groups)
            byTrack[key] = elements;
        manifest->setProperty("clips", slices(byTrack));
        order->setProperty("clips", clips.runsVar());
    }

    if (const auto& automation = document["automation"]; isAutomation(automation)) {
        Partition lanes, laneClips;
        std::map<juce::String, juce::String> trackOfLane;
        for (const auto& lane : *automation["lanes"].getArray()) {
            const auto key = lane["target"]["trackId"].toString();
            trackOfLane[lane["id"].toString()] = key;
            lanes.add(key, lane);
        }
        for (const auto& clip : *automation["clips"].getArray())
            laneClips.add(trackOfLane[clip["laneId"].toString()], clip);
        std::map<juce::String, juce::var> byTrack;
        const auto slice = [&](const juce::String& key) {
            auto& entry = byTrack[key];
            if (entry.isVoid()) {
                auto* object = new juce::DynamicObject();
                object->setProperty("lanes", juce::Array<juce::var>{});
                object->setProperty("clips", juce::Array<juce::var>{});
                entry = object;
            }
            return entry;
        };
        for (const auto& [key, elements] : lanes.groups)
            slice(key).getDynamicObject()->setProperty("lanes", elements);
        for (const auto& [key, elements] : laneClips.groups)
            slice(key).getDynamicObject()->setProperty("clips", elements);
        manifest->setProperty("automation", slices(byTrack));
        order->setProperty("automationLanes", lanes.runsVar());
        order->setProperty("automationClips", laneClips.runsVar());
    }
    manifest->setProperty("order", juce::var(order));

    if (failure.isNotEmpty()) {
        error = failure;
        return std::nullopt;
    }
    juce::Array<juce::var> names;
    for (const auto& hash : objects)
        names.add(hash);
    manifest->setProperty("objects", names);
    return result;
}

bool ProjectStore::swapManifest(const juce::var& manifest, juce::String& error) {
    return writeCompressedText(projectFile_, ser::toJsonText(manifest), error);
}

bool ProjectStore::save(const juce::var& document, juce::String& error) {
    const auto manifest = writeSlices(document, error);
    if (!manifest || !swapManifest(*manifest, error))
        return false;
    collectGarbage(*manifest);
    return true;
}

std::optional<juce::var> ProjectStore::resolve(const juce::var& manifest,
                                               juce::String& error) const {
    // The caller's string can still hold an earlier failure, which would stop every slice here.
    error.clear();
    if (static_cast<int>(manifest[kStoreKey]) > kStoreVersion) {
        error = "The project was saved by a newer version of MAGDA";
        return std::nullopt;
    }
    const auto load = [&](const juce::var& hash) {
        if (error.isNotEmpty())
            return juce::var();
        const auto value = get(hash.toString(), error);
        return value ? *value : juce::var();
    };
    std::function<juce::var(const juce::var&)> statesIn = [&](const juce::var& value) {
        if (auto* object = value.getDynamicObject()) {
            if (object->getProperties().size() == 1 && object->hasProperty(kBlobRef))
                return load(object->getProperty(kBlobRef));
            auto& properties = object->getProperties();
            for (int i = 0; i < properties.size(); ++i) {
                auto* slot = properties.getVarPointerAt(i);
                *slot = statesIn(*slot);
            }
        } else if (auto* array = value.getArray()) {
            for (auto& item : *array)
                item = statesIn(item);
        }
        return value;
    };
    const auto groups = [&](const juce::var& byTrack) {
        std::map<juce::String, juce::var> out;
        if (const auto* object = byTrack.getDynamicObject())
            for (const auto& property : object->getProperties())
                out[property.name.toString()] = load(property.value);
        return out;
    };

    auto document = load(manifest["project"]);
    auto* doc = document.getDynamicObject();
    if (doc == nullptr) {
        if (error.isEmpty())
            error = "The project slice is not a JSON object";
        return std::nullopt;
    }
    if (const auto* head = manifest["head"].getDynamicObject())
        for (const auto& property : head->getProperties())
            doc->setProperty(property.name, property.value);
    if (hasProperty(manifest, "sources"))
        doc->setProperty("sources", load(manifest["sources"]));
    if (hasProperty(manifest, "masterTrack"))
        doc->setProperty("masterTrack", statesIn(load(manifest["masterTrack"])));
    if (const auto* tracks = manifest["tracks"].getArray()) {
        juce::Array<juce::var> out;
        for (const auto& hash : *tracks)
            out.add(statesIn(load(hash)));
        doc->setProperty("tracks", out);
    }

    const auto& order = manifest["order"];
    if (hasProperty(manifest, "clips")) {
        std::map<juce::String, juce::Array<juce::var>> byTrack;
        for (const auto& [key, slice] : groups(manifest["clips"]))
            if (const auto* elements = slice.getArray())
                byTrack[key] = *elements;
        const auto clips = interleave(byTrack, order["clips"], error);
        if (clips)
            doc->setProperty("clips", *clips);
    }
    if (hasProperty(manifest, "automation")) {
        std::map<juce::String, juce::Array<juce::var>> lanes, clips;
        for (const auto& [key, slice] : groups(manifest["automation"])) {
            if (const auto* elements = slice["lanes"].getArray(); elements && !elements->isEmpty())
                lanes[key] = *elements;
            if (const auto* elements = slice["clips"].getArray(); elements && !elements->isEmpty())
                clips[key] = *elements;
        }
        const auto orderedLanes = interleave(lanes, order["automationLanes"], error);
        const auto orderedClips = interleave(clips, order["automationClips"], error);
        if (orderedLanes && orderedClips) {
            auto* automation = new juce::DynamicObject();
            automation->setProperty("lanes", *orderedLanes);
            automation->setProperty("clips", *orderedClips);
            doc->setProperty("automation", juce::var(automation));
        }
    }
    if (error.isNotEmpty())
        return std::nullopt;
    return document;
}

int ProjectStore::collectGarbage(const juce::var& tip) {
    std::set<juce::String> keep;
    const auto keepObjects = [&keep](const juce::var& manifest) {
        if (const auto* objects = manifest["objects"].getArray())
            for (const auto& hash : *objects)
                keep.insert(hash.toString());
    };
    if (!isManifest(tip) || !tip["objects"].isArray())
        return 0;
    keepObjects(tip);
    for (const auto& file : manifestsDirectory().findChildFiles(juce::File::findFiles, false)) {
        if (!isVersionFile(file))
            continue;
        juce::var frozen;
        juce::String error;
        // A frozen manifest that cannot be read might name any blob: keep them all.
        if (!readCompressedJson(file, frozen, error) || !isManifest(frozen))
            return 0;
        keepObjects(frozen);
    }

    int removed = 0;
    for (const auto& file : objects_.findChildFiles(juce::File::findFiles, true)) {
        const auto hash = file.getParentDirectory().getFileName() + file.getFileName();
        if (!keep.contains(hash) && file.deleteFile())
            ++removed;
    }
    for (const auto& folder : objects_.findChildFiles(juce::File::findDirectories, false))
        if (folder.getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 0)
            folder.deleteFile();
    return removed;
}

juce::File ProjectStore::restoredFromFile() const {
    return directory().getChildFile("restoredFrom");
}

std::vector<std::pair<juce::File, juce::var>> ProjectStore::frozen() const {
    std::vector<std::pair<juce::File, juce::var>> out;
    for (const auto& file : manifestsDirectory().findChildFiles(juce::File::findFiles, false)) {
        if (!isVersionFile(file))
            continue;
        juce::var manifest;
        juce::String error;
        if (readCompressedJson(file, manifest, error) && isManifest(manifest))
            out.emplace_back(file, manifest);
    }
    std::ranges::sort(out, {}, [](const auto& entry) {
        return static_cast<int>(entry.second["version"]["number"]);
    });
    return out;
}

std::vector<ProjectVersion> ProjectStore::versions() const {
    std::vector<ProjectVersion> out;
    for (const auto& [file, manifest] : frozen()) {
        const auto& version = manifest["version"];
        out.push_back({static_cast<int>(version["number"]), version["message"].toString(),
                       juce::Time::fromISO8601(version["time"].toString()),
                       static_cast<int>(version["restoredFrom"]),
                       static_cast<int>(version["beforeRestoring"])});
    }
    return out;
}

std::optional<ProjectVersion> ProjectStore::commit(const juce::String& message, int beforeRestoring,
                                                   juce::String& error) {
    juce::var tip;
    if (!readCompressedJson(projectFile_, tip, error))
        return std::nullopt;
    if (!isManifest(tip)) {
        error = "The project file is not versioned";
        return std::nullopt;
    }
    // From the file names: a version that cannot be read right now keeps its number and its file.
    int latest = 0;
    for (const auto& file : manifestsDirectory().findChildFiles(juce::File::findFiles, false))
        if (isVersionFile(file))
            latest = std::max(latest, file.getFileName().substring(1).getIntValue());
    ProjectVersion version{latest + 1, message, juce::Time::getCurrentTime(), restoredFrom(),
                           beforeRestoring};
    auto* fields = new juce::DynamicObject();
    fields->setProperty("number", version.number);
    fields->setProperty("message", version.message);
    fields->setProperty("time", version.time.toISO8601(true));
    fields->setProperty("restoredFrom", version.restoredFrom);
    fields->setProperty("beforeRestoring", version.beforeRestoring);
    tip.getDynamicObject()->setProperty("version", juce::var(fields));

    const auto file = manifestsDirectory().getChildFile("v" + juce::String(version.number));
    if (!manifestsDirectory().createDirectory() ||
        !writeCompressedText(file, ser::toJsonText(tip), error))
        return std::nullopt;
    restoredFromFile().deleteFile();
    return version;
}

int ProjectStore::versionHoldingTip() const {
    // A manifest's content is everything but its save time and version fields.
    const auto content = [](const juce::var& manifest) {
        auto copy = manifest.clone();
        copy.getDynamicObject()->removeProperty("head");
        copy.getDynamicObject()->removeProperty("version");
        return canonical(copy);
    };
    juce::var tip;
    juce::String error;
    if (!readCompressedJson(projectFile_, tip, error) || !isManifest(tip))
        return 0;
    const auto held = content(tip);
    for (const auto& [file, manifest] : frozen())
        if (content(manifest) == held)
            return static_cast<int>(manifest["version"]["number"]);
    return 0;
}

int ProjectStore::restoredFrom() const {
    return restoredFromFile().loadFileAsString().getIntValue();
}

bool ProjectStore::restore(int number, juce::String& error) {
    for (const auto& [file, manifest] : frozen()) {
        if (static_cast<int>(manifest["version"]["number"]) != number)
            continue;
        auto tip = manifest.clone();
        tip.getDynamicObject()->removeProperty("version");
        return swapManifest(tip, error) && restoredFromFile().replaceWithText(juce::String(number));
    }
    error = "There is no version " + juce::String(number);
    return false;
}

bool readCompressedJson(const juce::File& file, juce::var& out, juce::String& error) {
    juce::FileInputStream input(file);
    if (!input.openedOk()) {
        error = "Failed to open file for reading: " + file.getFullPathName();
        return false;
    }
    juce::GZIPDecompressorInputStream gzip(input);
    if (const auto parsed = juce::JSON::parse(gzip.readEntireStreamAsString(), out);
        parsed.failed()) {
        error = "Not valid JSON: " + parsed.getErrorMessage();
        return false;
    }
    return true;
}

bool writeCompressedText(const juce::File& file, const juce::String& text, juce::String& error) {
    return writeCompressedText(
        file, [&text](juce::OutputStream& out) { out.writeText(text, false, false, nullptr); },
        error);
}

bool writeCompressedText(const juce::File& file,
                         const std::function<void(juce::OutputStream&)>& write,
                         juce::String& error) {
    juce::TemporaryFile temp(file);
    // Closed before the swap: Windows cannot replace a file through an open handle.
    {
        juce::FileOutputStream output(temp.getFile());
        if (!output.openedOk()) {
            error =
                "Failed to open temporary file for writing: " + temp.getFile().getFullPathName();
            return false;
        }
        // zlib's default level: 9 spends far longer for a file only slightly smaller (#3738).
        CheckedStream checked(output);
        juce::GZIPCompressorOutputStream gzip(checked, 6);
        write(gzip);
        gzip.flush();
        // A full disk shows only here: the text is written without a check on each part.
        if (checked.failed() || output.getStatus().failed() ||
            temp.getFile().getSize() != output.getPosition()) {
            error = "Failed to write " + temp.getFile().getFullPathName() + ": " +
                    output.getStatus().getErrorMessage();
            return false;
        }
    }
    if (!temp.overwriteTargetFileWithTemporary()) {
        error = "Failed to replace " + file.getFullPathName() + " with its temporary file";
        return false;
    }
    return true;
}

}  // namespace magda
