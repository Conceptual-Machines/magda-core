// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceAddPopup.hpp"

#include <memory>

#include "PluginBrowserContent.hpp"
#include "PluginBrowserIcons.hpp"
#include "audio/plugins/InternalPluginRegistry.hpp"
#include "core/TrackManager.hpp"
#include "ui/components/chain/PluginDrop.hpp"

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
bool postFaderAccepts(const magda::ChainNodePath& chainPath, const PluginBrowserInfo& entry) {
    const bool sidechain =
        !entry.isExternal && audio::internalPluginHasTag(entry.uniqueId, "sidechain");
    const auto masterOutput = magda::TrackManager::getInstance().checkMasterOutputDevice(
        chainPath, entry.isExternal ? juce::String() : entry.uniqueId);
    return entry.category != "Instrument" && !isRackBrowserEntry(entry) && !sidechain &&
           masterOutput == magda::PlacementRefusal::Allowed;
}

bool chainAccepts(const magda::ChainNodePath& chainPath, const PluginBrowserInfo& entry) {
    if (chainPath.isPostFx())
        return postFaderAccepts(chainPath, entry);
    // Judging a rack preset would load its file, for every preset on every refresh.
    return isRackBrowserEntry(entry) ||
           magda::TrackManager::getInstance().checkNewDevice(chainPath, deviceForPlugin(entry)) ==
               magda::PlacementRefusal::Allowed;
}

}  // namespace

void showDeviceAddPopup(const magda::ChainNodePath& chainPath, juce::Component& anchor,
                        std::function<void(const magda::DeviceInfo&)> onPick,
                        std::function<void()> onClose) {
    PluginBrowserContent::Picker picker;
    picker.keep = [chainPath](const PluginBrowserInfo& entry) {
        return chainAccepts(chainPath, entry);
    };
    picker.onPick = [chainPath, onPick = std::move(onPick)](const magda::DeviceInfo& device) {
        if (!warnIfDeviceRefused(chainPath, device))
            onPick(device);
    };
    juce::CallOutBox::launchAsynchronously(
        std::make_unique<PopupFrame>(std::move(picker), std::move(onClose)),
        anchor.getScreenBounds(), nullptr);
}

}  // namespace magda::daw::ui
