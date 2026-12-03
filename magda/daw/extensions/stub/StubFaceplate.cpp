// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>

#include "StubDevice.hpp"
#include "ui/components/chain/slot/DeviceFaceplateRegistry.hpp"

namespace magda::extensions::stub {

namespace {

/** @brief Proves an extension's faceplate replaces the generic parameter UI (#3535). */
class StubFaceplate final : public daw::ui::DeviceFaceplate {
  public:
    void updateFromParameters(const std::vector<ParameterInfo>& parameters) override {
        count_ = static_cast<int>(parameters.size());
        repaint();
    }

    int preferredWidth() const override {
        return 220;
    }

    void paint(juce::Graphics& g) override {
        g.setColour(juce::Colours::grey);
        g.drawText("Extension faceplate: " + juce::String(count_) + " parameters", getLocalBounds(),
                   juce::Justification::centred);
    }

  private:
    int count_ = 0;
};

[[maybe_unused]] const bool stubFaceplateRegistered = daw::ui::registerDeviceFaceplate(
    StubDevice::xmlTypeName, [](const DeviceInfo&) -> std::unique_ptr<daw::ui::DeviceFaceplate> {
        return std::make_unique<StubFaceplate>();
    });

}  // namespace

}  // namespace magda::extensions::stub
