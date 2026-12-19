// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TransportExtensions.hpp"

#include <algorithm>

namespace magda {

TransportExtensions& TransportExtensions::getInstance() {
    static TransportExtensions instance;
    return instance;
}

void TransportExtensions::addButton(const juce::String& id, TransportButton button) {
    auto it = std::find_if(buttons_.begin(), buttons_.end(),
                           [&](const Source& source) { return source.id == id; });
    if (it != buttons_.end())
        it->button = std::move(button);
    else
        buttons_.push_back({id, std::move(button)});
    sendChangeMessage();
}

void TransportExtensions::setStatus(const juce::String& id, std::optional<ColourRole> status) {
    for (auto& source : buttons_)
        if (source.id == id && source.button.status != status) {
            source.button.status = status;
            sendChangeMessage();
        }
}

void TransportExtensions::removeButton(const juce::String& id) {
    const auto removed = std::erase_if(buttons_, [&](const Source& s) { return s.id == id; });
    if (removed > 0)
        sendChangeMessage();
}

const TransportButton* TransportExtensions::find(const juce::String& id) const {
    for (const auto& source : buttons_)
        if (source.id == id)
            return &source.button;
    return nullptr;
}

}  // namespace magda
