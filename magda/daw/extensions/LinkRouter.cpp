// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "extensions/LinkRouter.hpp"

#include "core/LaunchCommand.hpp"

namespace magda::extensions {

LinkRouter& LinkRouter::getInstance() {
    static LinkRouter instance;
    return instance;
}

bool LinkRouter::addHandler(const juce::String& path, LinkHandler handler) {
    if (path.isEmpty() || path.containsAnyOf("/?#") || handler == nullptr)
        return false;
    return handlers_.try_emplace(path.toLowerCase(), std::move(handler)).second;
}

void LinkRouter::removeHandler(const juce::String& path) {
    handlers_.erase(path.toLowerCase());
}

void LinkRouter::open(const juce::String& link) {
    pending_.push_back(link);
    if (started_)
        deliverPending();
}

void LinkRouter::start() {
    started_ = true;
    deliverPending();
}

void LinkRouter::reset() {
    started_ = false;
    pending_.clear();
    handlers_.clear();
}

void LinkRouter::deliverPending() {
    while (started_ && !pending_.empty()) {
        const auto link = pending_.front();
        pending_.pop_front();
        deliver(link);
    }
}

void LinkRouter::deliver(const juce::String& link) const {
    const auto path = link.fromFirstOccurrenceOf("://", false, false)
                          .initialSectionNotContaining("/?#")
                          .toLowerCase();
    const auto found = handlers_.find(path);
    if (found == handlers_.end()) {
        juce::Logger::writeToLog("[links] No handler for " + linkForLog(link));
        return;
    }
    // A copy, since the handler may remove itself.
    const auto handler = found->second;
    handler(juce::URL(link));
}

}  // namespace magda::extensions
