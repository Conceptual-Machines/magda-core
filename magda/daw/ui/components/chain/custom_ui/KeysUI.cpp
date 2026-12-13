// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <memory>

#include "compiled/CompiledPluginPresentation.hpp"
#include "devices/keys/KeysModel.hpp"
#include "devices/keys/KeysTelemetry.hpp"
#include "plugins/MagdaDevice.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {

using namespace devices::keys;

constexpr int kLowest = 21, kHighest = 108;  // A0 to C8

using ColourId = std::remove_const_t<decltype(ActiveTheme::DEVICE_TEXT)>;

juce::Colour colour(ColourId id) {
    return ActiveTheme::getColour(id);
}

bool isBlack(int note) {
    const int pc = note % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

/**
 * @brief Keys' faceplate: its 88 keys, lit while held and fading as they ring, and the sustain
 * pedal.
 */
class KeysKeyboard final : public juce::Component, public juce::TooltipClient, private juce::Timer {
  public:
    KeysKeyboard() {
        startTimerHz(30);
    }

    void bind(std::shared_ptr<daw::audio::MagdaDevice> device) {
        device_ = std::move(device);
    }

    juce::String getTooltip() override {
        return "Keys light while held and fade as they ring; the pedal lights while sustain is "
               "down.";
    }

    void resized() override {
        // Keys of a set height, centred, with the pedal under them.
        auto area = getLocalBounds().reduced(8, 8).toFloat();
        const float height = std::min(64.0f, area.getHeight() - 26.0f);
        auto column = area.withSizeKeepingCentre(area.getWidth(), height + 26.0f);
        keys_ = column.removeFromTop(height);
        column.removeFromTop(6.0f);
        pedal_ = column.removeFromLeft(46.0f);
    }

    void paint(juce::Graphics& g) override {
        g.setColour(colour(ActiveTheme::DEVICE_GRAPH_BG));
        g.fillRect(getLocalBounds());

        int whites = 0;
        for (int n = kLowest; n <= kHighest; ++n)
            whites += isBlack(n) ? 0 : 1;
        const float w = keys_.getWidth() / static_cast<float>(whites);
        const auto lit = colour(ActiveTheme::DEVICE_AMBER);
        const auto shade = [&](int n, juce::Colour base) {
            const float level = levels_[static_cast<size_t>(n)];
            if (down_[static_cast<size_t>(n)])
                return lit;
            return level > 0.0f ? base.interpolatedWith(lit, 0.25f + 0.75f * level) : base;
        };

        // White keys, then the black ones over them.
        float x = keys_.getX();
        const auto whiteBase = colour(ActiveTheme::DEVICE_SLIDER_TRACK).brighter(0.6f);
        for (int n = kLowest; n <= kHighest; ++n) {
            if (isBlack(n))
                continue;
            const juce::Rectangle<float> key(x, keys_.getY(), w, keys_.getHeight());
            g.setColour(shade(n, whiteBase));
            g.fillRect(key.reduced(0.5f, 0.0f));
            x += w;
        }
        x = keys_.getX();
        const auto blackBase = colour(ActiveTheme::DEVICE_GRAPH_BG);
        for (int n = kLowest; n <= kHighest; ++n) {
            if (!isBlack(n)) {
                x += w;
                continue;
            }
            const juce::Rectangle<float> key(x - w * 0.32f, keys_.getY(), w * 0.64f,
                                             keys_.getHeight() * 0.62f);
            g.setColour(shade(n, blackBase));
            g.fillRect(key);
        }

        g.setColour(sustain_ ? lit : colour(ActiveTheme::DEVICE_SLIDER_TRACK));
        g.fillRoundedRectangle(pedal_, 4.0f);
        g.setColour(sustain_ ? colour(ActiveTheme::DEVICE_GRAPH_BG)
                             : colour(ActiveTheme::DEVICE_DIM2));
        g.setFont(FontManager::getInstance().getMonoFont(9.0f));
        g.drawText("PEDAL", pedal_, juce::Justification::centred, false);
    }

  private:
    void timerCallback() override {
        const auto* t =
            device_ != nullptr
                ? dynamic_cast<const KeysTelemetry*>(device_->telemetry(KeysTelemetry::kKey))
                : nullptr;
        if (t == nullptr)
            return;
        // Compared against what was last painted, so a slow fade still reaches the screen.
        bool changed = t->sustain() != sustain_;
        for (int n = kLowest; n <= kHighest && !changed; ++n) {
            const auto i = static_cast<size_t>(n);
            const float level = t->level(n);
            changed = std::abs(level - levels_[i]) > 0.01f ||
                      (level == 0.0f) != (levels_[i] == 0.0f) || t->down(n) != down_[i];
        }
        if (!changed)
            return;
        sustain_ = t->sustain();
        for (int n = kLowest; n <= kHighest; ++n) {
            levels_[static_cast<size_t>(n)] = t->level(n);
            down_[static_cast<size_t>(n)] = t->down(n);
        }
        repaint();
    }

    std::shared_ptr<daw::audio::MagdaDevice> device_;
    std::array<float, 128> levels_{};
    std::array<bool, 128> down_{};
    bool sustain_ = false;
    juce::Rectangle<float> keys_, pedal_;
};

class KeysPanel final : public juce::Component, public CompiledDevicePanel {
  public:
    KeysPanel() {
        addAndMakeVisible(keyboard_);
    }
    juce::Component& component() override {
        return *this;
    }
    void updateFromDevice(const DeviceInfo&) override {}
    void bindDevice(std::shared_ptr<daw::audio::MagdaDevice> device) override {
        keyboard_.bind(std::move(device));
    }
    void setOnParameterChanged(std::function<void(int, float)>) override {}
    int preferredHeight() const override {
        return 90;
    }
    void resized() override {
        keyboard_.setBounds(getLocalBounds());
    }

  private:
    KeysKeyboard keyboard_;
};

bool enabled(const DeviceInfo& device, int slot) {
    if (slot != Voicing)
        return true;
    for (const auto& p : device.parameters)
        if (p.paramIndex == Model)
            return p.currentValue < 0.5f;
    return true;
}

// A tab per part of the instrument: the strike, the pickup, the ring, then tuning and level.
constexpr int kKnobSlots[] = {
    Hammer, Bell,     Velocity,   //
    Bark,   Voicing,  Variation,  //
    Decay,  Release,  -1,         //
    Tune,   OutputDb, -1,
};
constexpr const char* kKnobPages[] = {"Strike", "Pickup", "Ring", "Tune"};
constexpr int kFaceplateSlots[] = {Model};

}  // namespace

const CompiledPresentationSpec& getKeysPresentation() {
    static const CompiledPresentationSpec kSpec{
        .pluginId = kPluginId,
        .layoutCellCount = NumParams,
        .layoutCellsPerRow = 3,
        .createPanel = [](juce::String) -> std::unique_ptr<CompiledDevicePanel> {
            return std::make_unique<KeysPanel>();
        },
        .isParameterEnabled = enabled,
        .knobSlots = kKnobSlots,
        .knobColumns = 3,
        .knobPageNames = kKnobPages,
        .faceplateWidth = 460,
        .faceplateSlots = kFaceplateSlots,
    };
    return kSpec;
}

}  // namespace magda::daw::ui
