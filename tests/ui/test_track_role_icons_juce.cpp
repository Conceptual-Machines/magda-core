// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Every track role draws an icon (#3504). Set MAGDA_ICON_SNAPSHOT_DIR to also write each as a PNG.

#include <juce_gui_basics/juce_gui_basics.h>

#include "magda/daw/core/TrackRole.hpp"
#include "magda/daw/ui/components/common/TrackRoleIcon.hpp"

class TrackRoleIconsTest final : public juce::UnitTest {
  public:
    TrackRoleIconsTest() : juce::UnitTest("Track Role Icons", "magda") {}

    void runTest() override {
        beginTest("Every role but none has an icon that draws");
        expect(magda::createTrackRoleDrawable(magda::TrackRole::None) == nullptr);
        for (int i = 1; i < magda::kTrackRoleCount; ++i) {
            const auto role = static_cast<magda::TrackRole>(i);
            const auto id = magda::trackRoleId(role);
            const juce::String name(id.data(), id.size());
            auto drawable = magda::createTrackRoleDrawable(role);
            expect(drawable != nullptr, "no icon for " + name);
            if (drawable == nullptr)
                continue;

            juce::Image image(juce::Image::ARGB, 48, 48, true);
            {
                juce::Graphics g(image);
                drawable->drawWithin(g, image.getBounds().toFloat(),
                                     juce::RectanglePlacement::centred, 1.0f);
            }
            int drawn = 0;
            for (int y = 0; y < image.getHeight(); ++y)
                for (int x = 0; x < image.getWidth(); ++x)
                    drawn += image.getPixelAt(x, y).getAlpha() > 128 ? 1 : 0;
            expect(drawn > 40, name + " draws nothing");

            if (const char* dir = std::getenv("MAGDA_ICON_SNAPSHOT_DIR")) {
                juce::FileOutputStream out(juce::File(dir).getChildFile("role_" + name + ".png"));
                if (out.openedOk()) {
                    out.setPosition(0);
                    out.truncate();
                    juce::PNGImageFormat().writeImageToStream(image, out);
                }
            }
        }
    }
};

static TrackRoleIconsTest trackRoleIconsTest;
