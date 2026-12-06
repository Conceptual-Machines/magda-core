// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_edit_scope.hpp"

#include <set>

#include "../core/AutomationManager.hpp"
#include "../core/ClipManager.hpp"

namespace magda::remote {

namespace {

/// Methods that change state no single track owns. Routing between tracks counts as such.
bool isProjectWide(const juce::String& method) {
    for (const auto* prefix : {"project.", "markers.", "routing.", "sends.", "sidechains."})
        if (method.startsWith(prefix))
            return true;
    return method == "master.update" || method == "tracks.setLayout" ||
           method == "session.setScenes" || method == "grooves.upsert";
}

/// Pooling media changes no track; the clips that use it name theirs.
bool isNeutral(const juce::String& method) {
    return method == "sources.restore";
}

const juce::Array<juce::var>& itemsOf(const juce::var& list) {
    static const juce::Array<juce::var> none;
    const auto* items = list.getArray();
    return items != nullptr ? *items : none;
}

class Collector {
  public:
    void add(const EditOperation& operation) {
        if (isNeutral(operation.method))
            return;
        if (isProjectWide(operation.method)) {
            projectWide_ = true;
            return;
        }
        named_ = false;
        read(operation.method, operation.params);
        if (!named_)
            projectWide_ = true;
    }

    EditScope scope() const {
        return {{tracks_.begin(), tracks_.end()}, projectWide_};
    }

  private:
    void read(const juce::String& method, const juce::var& params) {
        const auto has = [&params](const char* key) {
            return params.getDynamicObject() != nullptr &&
                   params.getDynamicObject()->hasProperty(key);
        };
        if (has("trackId"))
            track(params["trackId"]);
        for (const auto* key :
             {"devicePath", "rackPath", "chainPath", "elementPath", "ownerPath", "replacementPath"})
            if (has(key))
                path(params[key]);
        for (const auto& element : itemsOf(params["elementPaths"]))
            path(element);
        for (const auto& link : itemsOf(params["links"]))
            path(link["ownerPath"]);
        for (const auto* key : {"clipId", "sourceClipId"})
            if (has(key))
                clip(params[key]);
        if (has("laneId"))
            lane(params["laneId"]);
        for (const auto& channel : itemsOf(params["channels"]))
            track(channel["trackId"]);

        if (method == "clips.applyStates") {
            named_ = true;
            for (const auto& state : itemsOf(params["states"]))
                track(state["trackId"]);
            for (const auto& id : itemsOf(params["remove"]))
                clip(id);
        } else if (method == "automation.applyStates") {
            named_ = true;
            for (const auto& entry : itemsOf(params["lanes"]))
                track(entry["lane"]["target"]["trackId"]);
            for (const auto& id : itemsOf(params["remove"]))
                lane(id);
        } else if (method == "tracks.restore") {
            for (const auto& entry : itemsOf(params["tracks"]))
                track(entry["track"]["id"]);
            const auto& routing = params["routing"];
            if (!itemsOf(routing["tracks"]).isEmpty() || !itemsOf(routing["sidechains"]).isEmpty())
                projectWide_ = true;
        }
    }

    /// The master and edit-scoped targets (tempo) carry no track of their own.
    void track(const juce::var& id) {
        if (!id.isInt() && !id.isInt64() && !id.isDouble())
            return;
        named_ = true;
        const auto trackId = static_cast<TrackId>(static_cast<int>(id));
        if (trackId >= 0)
            tracks_.insert(trackId);
        else
            projectWide_ = true;
    }

    void path(const juce::var& value) {
        if (value.isObject())
            track(value["trackId"]);
    }

    /// A clip gone from the project adds nothing; the step's other side carries its state.
    void clip(const juce::var& id) {
        named_ = true;
        if (const auto* info = ClipManager::getInstance().getClip(static_cast<int>(id)))
            track(info->trackId);
    }

    void lane(const juce::var& id) {
        named_ = true;
        if (const auto* info = AutomationManager::getInstance().getLane(static_cast<int>(id)))
            track(info->target.devicePath.trackId);
    }

    std::set<TrackId> tracks_;
    bool projectWide_ = false;
    bool named_ = false;
};

}  // namespace

EditScope editScope(const std::vector<EditOperation>& operations,
                    const std::vector<EditOperation>& inverse) {
    Collector collector;
    for (const auto* list : {&operations, &inverse})
        for (const auto& operation : *list)
            collector.add(operation);
    return collector.scope();
}

}  // namespace magda::remote
