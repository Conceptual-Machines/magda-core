// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginBrowserIcons.hpp"

#include <BinaryData.h>

#include "../../themes/ActiveTheme.hpp"

namespace magda::daw::ui {

std::unique_ptr<juce::Drawable> loadBrowserIcon(BrowserIcon icon) {
    const auto load = [](const char* data, int size) {
        auto drawable = juce::Drawable::createFromImageData(data, size);
        if (drawable) {
            drawable->replaceColour(juce::Colour(0xFFB3B3B3),
                                    ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
            ActiveTheme::applyToSvgIcon(*drawable);
        }
        return drawable;
    };
    switch (icon) {
        case BrowserIcon::Instrument:
            return load(BinaryData::instrumentdevice_svg, BinaryData::instrumentdevice_svgSize);
        case BrowserIcon::AudioFx:
            return load(BinaryData::audiodevice_svg, BinaryData::audiodevice_svgSize);
        case BrowserIcon::Midi:
            return load(BinaryData::mididevice_svg, BinaryData::mididevice_svgSize);
        case BrowserIcon::Rack:
            return load(BinaryData::iconracksboldm_svg, BinaryData::iconracksboldm_svgSize);
        case BrowserIcon::MultibandRack:
            return load(BinaryData::multibandrack_svg, BinaryData::multibandrack_svgSize);
    }
    return nullptr;
}

}  // namespace magda::daw::ui
