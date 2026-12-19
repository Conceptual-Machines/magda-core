// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceAddPopup.hpp"

#include <memory>

#include "PluginBrowserContent.hpp"
#include "PluginBrowserIcons.hpp"
#include "audio/plugins/InternalPluginRegistry.hpp"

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

namespace {

/// The device's own type decides, as TrackManager checks it, not the browser's category override.
bool postFaderAccepts(const PluginBrowserInfo& entry) {
    const bool sidechain =
        !entry.isExternal && audio::internalPluginHasTag(entry.uniqueId, "sidechain");
    return entry.category != "Instrument" && !isRackBrowserEntry(entry) && !sidechain;
}

}  // namespace

void showDeviceAddPopup(DeviceAddFilter filter, juce::Component& anchor,
                        std::function<void(const magda::DeviceInfo&)> onPick,
                        std::function<void()> onClose) {
    PluginBrowserContent::Picker picker;
    if (filter.postFader)
        picker.keep = postFaderAccepts;
    picker.onPick = std::move(onPick);
    juce::CallOutBox::launchAsynchronously(
        std::make_unique<PopupFrame>(std::move(picker), std::move(onClose)),
        anchor.getScreenBounds(), nullptr);
}

}  // namespace magda::daw::ui
