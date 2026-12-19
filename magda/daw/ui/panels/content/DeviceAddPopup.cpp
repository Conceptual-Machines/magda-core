// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceAddPopup.hpp"

#include <memory>

#include "PluginBrowserContent.hpp"
#include "PluginBrowserOrder.hpp"

namespace magda::daw::ui {

namespace {

/** @brief Holds the picker at the popup's size and reports the popup closing. */
class PopupFrame : public juce::Component {
  public:
    PopupFrame(PluginBrowserContent::Picker picker, std::function<void()> onClose)
        : browser_(std::move(picker)), onClose_(std::move(onClose)) {
        addAndMakeVisible(browser_);
        setSize(300, 372);
    }

    ~PopupFrame() override {
        if (onClose_)
            onClose_();
    }

    void resized() override {
        browser_.setBounds(getLocalBounds());
    }

  private:
    PluginBrowserContent browser_;
    std::function<void()> onClose_;
};

}  // namespace

void showDeviceAddPopup(DeviceAddFilter filter, juce::Component& anchor,
                        std::function<void(const magda::DeviceInfo&)> onPick,
                        std::function<void()> onClose) {
    PluginBrowserContent::Picker picker{.keep =
                                            [filter](const PluginBrowserInfo& entry) {
                                                const auto folder = categoryFolderFor(entry);
                                                return (filter.instruments ||
                                                        folder != "Instrument") &&
                                                       (filter.racks || folder != "Tools");
                                            },
                                        .onPick = std::move(onPick)};
    juce::CallOutBox::launchAsynchronously(
        std::make_unique<PopupFrame>(std::move(picker), std::move(onClose)),
        anchor.getScreenBounds(), nullptr);
}

}  // namespace magda::daw::ui
