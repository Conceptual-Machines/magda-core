// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compiled/MidiKeyKeyboardPanel.hpp"

#include <array>

#include "audio/plugins/MidiKeyPlugin.hpp"
#include "music/Scales.hpp"
#include "ui/themes/ActiveTheme.hpp"

namespace magda::daw::ui {

namespace {
using Key = daw::audio::MidiKeyPlugin;

constexpr int kInset = 10;
constexpr std::array<int, 7> kWhitePitches{0, 2, 4, 5, 7, 9, 11};
/// Each black key's pitch class and the white key it sits after.
constexpr std::array<std::pair<int, int>, 5> kBlackKeys{{{1, 0}, {3, 1}, {6, 3}, {8, 4}, {10, 5}}};

int choiceOf(const magda::DeviceInfo& device, int slot, int fallback) {
    const auto* param = device.findParameterByIndex(slot);
    return param != nullptr ? juce::roundToInt(param->currentValue) : fallback;
}

bool has(std::uint16_t classes, int pitchClass) {
    return (classes >> pitchClass) & 1u;
}
}  // namespace

std::uint16_t MidiKeyKeyboardPanel::scalePitchClasses(int root, int scaleIndex) {
    const auto& scales = music::scaleIntervals;
    if (scaleIndex < 0 || scaleIndex >= static_cast<int>(scales.size()))
        return 0;
    std::uint16_t classes = 0;
    for (const int interval : scales[static_cast<std::size_t>(scaleIndex)].notes)
        classes |= static_cast<std::uint16_t>(1u << ((root + interval) % 12));
    return classes;
}

void MidiKeyKeyboardPanel::updateFromDevice(const magda::DeviceInfo& device) {
    const int root = choiceOf(device, Key::kRoot, 0);
    const auto scale = scalePitchClasses(root, choiceOf(device, Key::kScale, 0));
    if (root == root_ && scale == scale_)
        return;
    root_ = root;
    scale_ = scale;
    repaint();
}

void MidiKeyKeyboardPanel::bindDevice(std::shared_ptr<daw::audio::MagdaDevice> device) {
    const auto* key = dynamic_cast<const Key*>(device.get());
    const std::uint16_t sounding = key != nullptr ? key->soundingPitchClasses() : 0;
    if (sounding == sounding_)
        return;
    sounding_ = sounding;
    repaint();
}

void MidiKeyKeyboardPanel::paint(juce::Graphics& g) {
    const auto area = getLocalBounds().reduced(kInset).toFloat();
    const float whiteWidth = area.getWidth() / static_cast<float>(kWhitePitches.size());
    const float blackWidth = whiteWidth * 0.6f;
    const float blackHeight = area.getHeight() * 0.62f;

    const auto blue = ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE);
    const auto sounding = ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE);
    const auto edge = ActiveTheme::getColour(ActiveTheme::BACKGROUND);
    const auto fillFor = [&](int pitchClass, juce::Colour outOfScale, juce::Colour inScale) {
        if (has(sounding_, pitchClass))
            return sounding;
        return has(scale_, pitchClass) ? inScale : outOfScale;
    };
    const auto drawKey = [&](juce::Rectangle<float> key, juce::Colour fill) {
        g.setColour(fill);
        g.fillRoundedRectangle(key, 2.0f);
        g.setColour(edge);
        g.drawRoundedRectangle(key, 2.0f, 1.0f);
    };

    std::array<juce::Rectangle<float>, 12> keys{};
    for (std::size_t i = 0; i < kWhitePitches.size(); ++i) {
        const auto key = juce::Rectangle<float>(area.getX() + whiteWidth * static_cast<float>(i),
                                                area.getY(), whiteWidth, area.getHeight());
        keys[static_cast<std::size_t>(kWhitePitches[i])] = key;
        drawKey(key,
                fillFor(kWhitePitches[i],
                        ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER).brighter(0.3f), blue));
    }
    for (const auto& [pitchClass, after] : kBlackKeys) {
        const float x = area.getX() + whiteWidth * static_cast<float>(after + 1) - blackWidth / 2;
        const auto key = juce::Rectangle<float>(x, area.getY(), blackWidth, blackHeight);
        keys[static_cast<std::size_t>(pitchClass)] = key;
        drawKey(key, fillFor(pitchClass, ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND),
                             blue.darker(0.6f)));
    }

    const auto root = keys[static_cast<std::size_t>(juce::jlimit(0, 11, root_))];
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    g.fillEllipse(juce::Rectangle<float>(8.0f, 8.0f)
                      .withCentre({root.getCentreX(), root.getBottom() - 12.0f}));
}

const CompiledPresentationSpec& getMidiKeyPresentation() {
    static constexpr int kKnobSlots[] = {Key::kRoot,  Key::kScale,     Key::kOutOfScale,
                                         Key::kSteps, Key::kSemitones, Key::kOctaves};
    static constexpr std::pair<int, const char*> kKnobLabels[] = {{Key::kOutOfScale, "Out"},
                                                                  {Key::kSemitones, "Semis"}};
    static const CompiledPresentationSpec kSpec{
        .pluginId = Key::xmlTypeName,
        .layoutCellCount = Key::kNumParams,
        .layoutCellsPerRow = 3,
        .createPanel = [](juce::String) -> std::unique_ptr<CompiledDevicePanel> {
            return std::make_unique<MidiKeyKeyboardPanel>();
        },
        .knobSlots = kKnobSlots,
        .knobLabels = kKnobLabels,
        .knobColumns = 3,
        .faceplateWidth = 230,
        .keepsSlotsInGrid = true,
    };
    return kSpec;
}

}  // namespace magda::daw::ui
