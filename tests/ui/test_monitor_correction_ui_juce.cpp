// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/ui/components/chain/custom_ui/MonitorCorrectionUI.hpp"
#include "magda/daw/ui/components/mixer/MonitorCorrectionButton.hpp"

/** The mixer's Monitor Correction bypass follows the device, and its faceplate says why a file
 *  was refused (#3831). */

using namespace magda;

namespace {

class MonitorCorrectionUITest final : public juce::UnitTest {
  public:
    MonitorCorrectionUITest() : juce::UnitTest("Monitor Correction UI Tests", "magda") {}

    void runTest() override {
        test::runWithCleanJuceState([this] { testButtonFollowsTheDevice(); });
        test::runWithCleanJuceState([this] { testFaceplateReportsRefusedFiles(); });
    }

  private:
    void testButtonFollowsTheDevice() {
        beginTest("The mixer's icon is there with the device and is its bypass, both ways");

        auto& tracks = TrackManager::getInstance();
        MonitorCorrectionButton button;
        int layouts = 0;
        button.onShownChanged = [&layouts] { ++layouts; };
        expect(!button.isVisible(), "no device, no icon");

        DeviceInfo device;
        device.name = "Monitor Correction";
        device.pluginId = daw::ui::MonitorCorrectionUI::kPluginId;
        device.format = PluginFormat::Internal;
        const auto id = tracks.addDeviceToPostFx(MASTER_TRACK_ID, device);
        const auto path = ChainNodePath::postFxDevice(MASTER_TRACK_ID, id);
        const auto bypassed = [&] { return tracks.getDeviceInChainByPath(path)->bypassed; };
        expect(button.isVisible(), "the device brings the icon");
        expect(button.isActive(), "lit while correcting");

        button.onClick();
        expect(bypassed(), "the icon bypasses the device");
        expect(!button.isActive());
        button.onClick();
        expect(!bypassed());
        expect(button.isActive());

        // As the device's own power button does it.
        tracks.setDeviceInChainBypassedByPath(path, true);
        expect(!button.isActive(), "the slot's power button shows on the icon");
        tracks.setDeviceInChainBypassedByPath(path, false);
        expect(button.isActive());

        // As an agent or a remote client does it.
        auto& undo = UndoManager::getInstance();
        undo.executeCommand(std::make_unique<SetDeviceBypassedCommand>(path, true));
        expect(!button.isActive(), "the device's bypass shows on the icon");
        expect(undo.undo());
        expect(button.isActive(), "and so does undoing it");

        tracks.removeDeviceFromChainByPath(path);
        expect(!button.isVisible(), "the icon goes with the device");
        expectEquals(layouts, 2, "the strip lays out once for each");
    }

    void testFaceplateReportsRefusedFiles() {
        beginTest("The faceplate keeps the correction and says why a file was refused");

        namespace monitor = daw::audio::monitor;
        monitor::CorrectionProfiles profiles;
        profiles.setCurrentOutput({"Interface", {0, 1}});
        daw::ui::MonitorCorrectionUI ui(profiles);
        ui.setBounds(0, 0, ui.preferredWidth(), 200);

        const juce::TemporaryFile good(".txt");
        good.getFile().replaceWithText("Filter 1: ON PK Fc 63 Hz Gain -9.0 dB Q 4.0\n");
        const juce::TemporaryFile bad(".txt");
        bad.getFile().replaceWithText("Filter 1: ON HSQ Fc 63 Hz Gain -9.0 dB Q 4.0\n");

        ui.load(bad.getFile(), monitor::ImportTarget::Both);
        expect(ui.errorText().contains("HSQ"), ui.errorText());
        expect(profiles.current() == nullptr);

        ui.load(good.getFile(), monitor::ImportTarget::Both);
        expect(ui.errorText().isEmpty(), ui.errorText());
        const auto kept = profiles.current();
        expect(kept != nullptr);

        ui.load(bad.getFile(), monitor::ImportTarget::Left);
        expect(ui.errorText().isNotEmpty());
        expect(profiles.current() == kept, "a refused file leaves the correction in place");

        juce::Image image(juce::Image::ARGB, ui.getWidth(), ui.getHeight(), true);
        juce::Graphics graphics(image);
        ui.paintEntireComponent(graphics, false);
    }
};

MonitorCorrectionUITest monitorCorrectionUITest;

}  // namespace
