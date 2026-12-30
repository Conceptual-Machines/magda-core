// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <utility>

#include "magda/daw/ui/panels/content/PanelContentHost.hpp"

using namespace magda::daw::ui;

namespace {

struct Content final : PanelContent {
    PanelContentType getContentType() const override {
        return PanelContentType::AIChatConsole;
    }
    PanelContentInfo getContentInfo() const override {
        return {PanelContentType::AIChatConsole, "", "", ""};
    }
};

struct Host final : PanelContentHost {
    std::unique_ptr<PanelContent> content;
    bool keeps = false;

    bool take(PanelContentType type) {
        content = takeContentFromOtherHost(type);
        return content != nullptr;
    }

  private:
    std::unique_ptr<PanelContent> releaseContent(PanelContentType type) override {
        if (keeps || content == nullptr || content->getContentType() != type)
            return nullptr;
        return std::move(content);
    }
};

/** A content moves live between hosts, so there is only ever one of it (#3835). */
class PanelContentHostTest final : public juce::UnitTest {
  public:
    PanelContentHostTest() : juce::UnitTest("Panel Content Host", "magda") {}

    void runTest() override {
        Host panel;
        Host window;
        panel.content = std::make_unique<Content>();
        const auto* live = panel.content.get();

        beginTest("A host that keeps its content gives nothing up");
        panel.keeps = true;
        expect(!window.take(PanelContentType::AIChatConsole));
        panel.keeps = false;

        beginTest("Another content is not handed over");
        expect(!window.take(PanelContentType::Inspector));
        expect(panel.content.get() == live);

        beginTest("The live content goes over and comes back");
        expect(window.take(PanelContentType::AIChatConsole));
        expect(window.content.get() == live);
        expect(panel.content == nullptr);
        expect(panel.take(PanelContentType::AIChatConsole));
        expect(panel.content.get() == live);

        beginTest("A host that has gone is not asked");
        {
            Host gone;
            gone.content = std::make_unique<Content>();
        }
        panel.content.reset();
        expect(!window.take(PanelContentType::AIChatConsole));
    }
};

PanelContentHostTest panelContentHostTest;

}  // namespace
