// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RackViewExtensions.hpp"

namespace magda {

RackViewExtensions& RackViewExtensions::getInstance() {
    static RackViewExtensions instance;
    return instance;
}

void RackViewExtensions::add(const juce::String& id, RackView view) {
    views_[id] = {id, nextSerial_++, std::move(view)};
    sendChangeMessage();
}

void RackViewExtensions::remove(const juce::String& id) {
    if (views_.erase(id) > 0)
        sendChangeMessage();
}

std::vector<RackViewExtensions::Source> RackViewExtensions::sources() const {
    std::vector<Source> sources;
    for (const auto& [id, source] : views_)
        if (source.view.create)
            sources.push_back(source);
    return sources;
}

RackViewHost::RackViewHost(const ChainNodePath& rackPath, std::function<void()> viewsChanged)
    : rackPath_(rackPath), viewsChanged_(std::move(viewsChanged)) {
    TrackManager::getInstance().addListener(this);
    RackViewExtensions::getInstance().addChangeListener(this);
    sync();
}

RackViewHost::~RackViewHost() {
    cancelPendingUpdate();
    RackViewExtensions::getInstance().removeChangeListener(this);
    TrackManager::getInstance().removeListener(this);
}

void RackViewHost::setShown(const juce::String& id, bool shown) {
    for (auto& placed : views_)
        if (placed.id == id && placed.shown != shown) {
            placed.shown = shown;
            if (shown)
                hidden_.erase(id);
            else
                hidden_.insert(id);
            if (viewsChanged_)
                viewsChanged_();
        }
}

int RackViewHost::shownWidth() const {
    int width = 0;
    for (const auto& placed : views_)
        if (placed.shown)
            width += juce::jmax(0, placed.view.width);
    return width;
}

void RackViewHost::sync() {
    const auto* rack = TrackManager::getInstance().getRackByPath(rackPath_);
    const auto sources = RackViewExtensions::getInstance().sources();
    bool changed = false;

    std::erase_if(views_, [&](Placed& placed) {
        const auto kept = rack != nullptr && std::ranges::any_of(sources, [&](const auto& source) {
                              return source.id == placed.id && source.serial == placed.serial;
                          });
        if (!kept) {
            if (rack == nullptr)
                placed.component->rackRemoved();
            changed = true;
        }
        return !kept;
    });

    if (rack != nullptr) {
        last_ = snapshotOf(*rack);
        for (const auto& source : sources) {
            if (std::ranges::any_of(views_, [&](const Placed& p) { return p.id == source.id; }))
                continue;
            auto component = source.view.create(rackPath_, *last_);
            if (component == nullptr)
                continue;
            views_.push_back({source.id, source.serial, source.view, !hidden_.contains(source.id),
                              std::move(component)});
            changed = true;
        }
        std::ranges::sort(views_, {}, &Placed::id);
    } else {
        last_.reset();
    }

    if (changed && viewsChanged_)
        viewsChanged_();
}

void RackViewHost::watch(TrackId trackId) {
    if (trackId != rackPath_.trackId)
        return;
    pending_ = true;
    triggerAsyncUpdate();
}

void RackViewHost::tracksChanged() {
    watch(rackPath_.trackId);
}

void RackViewHost::flush() {
    cancelPendingUpdate();
    deliver();
}

void RackViewHost::trackPropertyChanged(int trackId) {
    watch(trackId);
}

void RackViewHost::trackDevicesChanged(TrackId trackId) {
    watch(trackId);
}

void RackViewHost::devicePropertyChanged(const ChainNodePath& devicePath) {
    watch(devicePath.trackId);
}

void RackViewHost::deviceAdded(const ChainNodePath& devicePath, const DeviceInfo&) {
    watch(devicePath.trackId);
}

void RackViewHost::deviceParameterChanged(const ChainNodePath& devicePath, int, float) {
    watch(devicePath.trackId);
}

void RackViewHost::changeListenerCallback(juce::ChangeBroadcaster*) {
    sync();
}

void RackViewHost::handleAsyncUpdate() {
    deliver();
}

void RackViewHost::deliver() {
    if (!pending_)
        return;
    pending_ = false;
    const auto* rack = TrackManager::getInstance().getRackByPath(rackPath_);
    if (rack == nullptr) {
        sync();
        return;
    }
    auto now = snapshotOf(*rack);
    if (last_ && *last_ == now)
        return;
    last_ = std::move(now);
    for (auto& placed : views_)
        placed.component->rackChanged(*last_);
}

}  // namespace magda
