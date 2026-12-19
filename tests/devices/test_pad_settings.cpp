// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/audio/plugins/MagdaSamplerPlugin.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/DrumGridPads.hpp"
#include "magda/daw/core/PadSettings.hpp"
#include "magda/daw/core/RackInfo.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

using namespace magda;
using Catch::Approx;
using Sampler = daw::audio::MagdaSamplerPlugin;

// The Drum Grid's pad tools (#3656).

namespace {

void resetState() {
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    SelectionManager::getInstance().clearSelection();
    UndoManager::getInstance().clearHistory();
}

DeviceInfo device(const juce::String& pluginId, bool instrument) {
    DeviceInfo info;
    info.name = pluginId;
    info.pluginId = pluginId;
    info.format = PluginFormat::Internal;
    info.isInstrument = instrument;
    info.deviceType = instrument ? DeviceType::Instrument : DeviceType::Effect;
    for (int i = 0; i < Sampler::kNumParams; ++i) {
        ParameterInfo parameter;
        parameter.paramIndex = i;
        parameter.defaultValue = 0.5f;
        parameter.currentValue = 0.5f;
        info.parameters.push_back(parameter);
    }
    return info;
}

/** @brief A grid on a track, its pads 0 and 1 holding a sampler each, pad 2 another voice. */
struct Grid {
    TrackManager& tm = TrackManager::getInstance();
    ChainNodePath path;
    std::array<ChainNodePath, 3> voices;

    Grid() {
        resetState();
        const auto trackId = tm.createTrack("Drums");
        DeviceInfo grid = device("drumgrid", true);
        grid.parameters.clear();
        path = ChainNodePath::topLevelDevice(trackId, tm.addDeviceToTrack(trackId, grid));
        for (int pad = 0; pad < 3; ++pad) {
            const auto id =
                tm.setPadDevice(path, pad, device(pad < 2 ? "magdasampler" : "othervoice", true));
            voices[static_cast<size_t>(pad)] =
                TrackManager::padChainPath(path, tm.getPad(path, pad)->id).withDevice(id);
        }
        UndoManager::getInstance().clearHistory();
    }

    const DeviceInfo& voice(int pad) const {
        const auto* found = tm.getDeviceInChainByPath(voices[static_cast<size_t>(pad)]);
        REQUIRE(found != nullptr);
        return *found;
    }
    float value(int pad, int index) const {
        return voice(pad).findParameterByIndex(index)->currentValue;
    }
    void set(int pad, int index, float value) {
        tm.setDeviceParameterValue(voices[static_cast<size_t>(pad)], index, value);
    }
    ControlTarget target(int pad, int index) const {
        return ControlTarget::pluginParam(voices[static_cast<size_t>(pad)], index);
    }
    const DeviceInfo& grid() const {
        return *tm.getDeviceInChainByPath(path);
    }
    bool gridMacroLinks(int macro, const ControlTarget& target) const {
        return grid().macros[static_cast<size_t>(macro)].getLink(target) != nullptr;
    }
};

}  // namespace

TEST_CASE("Copying a pad's settings reaches its siblings and leaves their slices",
          "[drumgrid][pads][3656]") {
    Grid g;
    REQUIRE(g.voice(0).parameters.size() == Sampler::kNumParams);
    g.set(0, Sampler::kAttack, 0.9f);
    g.set(0, Sampler::kFilterCutoff, 0.2f);
    g.set(0, Sampler::kSampleStart, 1.0f);
    g.set(1, Sampler::kSampleStart, 2.0f);
    g.set(1, Sampler::kLoopEnd, 3.0f);
    g.set(2, Sampler::kAttack, 0.1f);

    pad_settings::copySettingsToSiblings(g.path, 0);

    CHECK(g.value(1, Sampler::kAttack) == Approx(0.9f));
    CHECK(g.value(1, Sampler::kFilterCutoff) == Approx(0.2f));
    CHECK(g.value(1, Sampler::kSampleStart) == Approx(2.0f));
    CHECK(g.value(1, Sampler::kLoopEnd) == Approx(3.0f));
    // Another kind of voice is not a sibling.
    CHECK(g.value(2, Sampler::kAttack) == Approx(0.1f));

    UndoManager::getInstance().undo();
    CHECK(g.value(1, Sampler::kAttack) == Approx(0.5f));
    UndoManager::getInstance().redo();
    CHECK(g.value(1, Sampler::kAttack) == Approx(0.9f));
}

TEST_CASE("Copying a pad's settings carries its modulation and the grid's links into it",
          "[drumgrid][pads][3656]") {
    Grid g;
    g.tm.addMod(g.voices[0], 0, ModType::LFO);
    g.tm.setModLinkAmount(g.voices[0], 0, g.target(0, Sampler::kPitch), 0.4f);
    g.tm.setMacroLinkAmount(g.path, 0, g.target(0, Sampler::kAttack), 1.0f);
    g.tm.setMacroLinkAmount(g.path, 0, g.target(1, Sampler::kDecay), 1.0f);
    g.tm.setMacroLinkAmount(g.path, 1, g.target(1, Sampler::kSampleStart), 0.5f);

    pad_settings::copySettingsToSiblings(g.path, 0);

    REQUIRE(g.voice(1).mods.size() == 1);
    const auto* modLink = g.voice(1).mods[0].getLink(g.target(1, Sampler::kPitch));
    REQUIRE(modLink != nullptr);
    CHECK(modLink->amount == Approx(0.4f));
    CHECK(g.voice(1).mods[0].links.size() == 1);

    CHECK(g.gridMacroLinks(0, g.target(0, Sampler::kAttack)));
    CHECK(g.gridMacroLinks(0, g.target(1, Sampler::kAttack)));
    CHECK_FALSE(g.gridMacroLinks(0, g.target(1, Sampler::kDecay)));
    CHECK(g.gridMacroLinks(1, g.target(1, Sampler::kSampleStart)));

    // One step takes back the pads and the grid's links together.
    UndoManager::getInstance().undo();
    CHECK(g.voice(1).mods.empty());
    CHECK_FALSE(g.gridMacroLinks(0, g.target(1, Sampler::kAttack)));
    CHECK(g.gridMacroLinks(0, g.target(1, Sampler::kDecay)));
}

TEST_CASE("Resetting a pad's settings keeps its slice and drops its modulation",
          "[drumgrid][pads][3656]") {
    Grid g;
    g.set(0, Sampler::kAttack, 0.9f);
    g.set(0, Sampler::kSampleEnd, 1.5f);
    g.tm.addMod(g.voices[0], 0, ModType::LFO);
    g.tm.setModLinkAmount(g.voices[0], 0, g.target(0, Sampler::kPitch), 0.4f);
    g.tm.setMacroLinkAmount(g.path, 0, g.target(0, Sampler::kAttack), 1.0f);
    g.tm.setMacroLinkAmount(g.path, 1, g.target(0, Sampler::kSampleEnd), 1.0f);

    pad_settings::resetPadSettings(g.path, 0);

    CHECK(g.value(0, Sampler::kAttack) == Approx(0.5f));
    CHECK(g.value(0, Sampler::kSampleEnd) == Approx(1.5f));
    CHECK(g.voice(0).mods.empty());
    CHECK_FALSE(g.gridMacroLinks(0, g.target(0, Sampler::kAttack)));
    CHECK(g.gridMacroLinks(1, g.target(0, Sampler::kSampleEnd)));

    UndoManager::getInstance().undo();
    CHECK(g.value(0, Sampler::kAttack) == Approx(0.9f));
    CHECK(g.gridMacroLinks(0, g.target(0, Sampler::kAttack)));
}

TEST_CASE("Copying a pad's effects replaces those on every other pad", "[drumgrid][pads][3656]") {
    Grid g;
    const auto chainOf = [&](int pad) {
        return TrackManager::padChainPath(g.path, g.tm.getPad(g.path, pad)->id);
    };
    std::vector<ChainElement> eq;
    eq.emplace_back(device("eq", false));
    g.tm.insertChainElementsByPath(chainOf(0), std::move(eq), 1);
    std::vector<ChainElement> reverb;
    reverb.emplace_back(device("reverb", false));
    g.tm.insertChainElementsByPath(chainOf(1), std::move(reverb), 1);
    UndoManager::getInstance().clearHistory();

    const auto names = [&](int pad) {
        std::vector<juce::String> out;
        for (const auto* d : g.tm.getPad(g.path, pad)->getDevices())
            out.push_back(d->pluginId);
        return out;
    };

    REQUIRE(pad_settings::copyEffectsToSiblings(g.path, 0));
    CHECK(names(0) == std::vector<juce::String>{"magdasampler", "eq"});
    CHECK(names(1) == std::vector<juce::String>{"magdasampler", "eq"});
    CHECK(names(2) == std::vector<juce::String>{"othervoice", "eq"});
    CHECK(g.tm.getPad(g.path, 1)->getDevices()[1]->id !=
          g.tm.getPad(g.path, 0)->getDevices()[1]->id);

    UndoManager::getInstance().undo();
    CHECK(names(1) == std::vector<juce::String>{"magdasampler", "reverb"});
    CHECK(names(2) == std::vector<juce::String>{"othervoice"});

    // A pad with nothing after its voice has no effects to copy.
    CHECK_FALSE(pad_settings::copyEffectsToSiblings(g.path, 2));
}

TEST_CASE("A sibling's modulator on its slice stays when the source has none",
          "[drumgrid][pads][3656]") {
    Grid g;
    g.tm.addMod(g.voices[1], 0, ModType::LFO);
    g.tm.setModLinkAmount(g.voices[1], 0, g.target(1, Sampler::kSampleStart), 0.3f);
    g.tm.setModLinkAmount(g.voices[1], 0, g.target(1, Sampler::kAttack), 0.3f);

    pad_settings::copySettingsToSiblings(g.path, 0);

    REQUIRE(g.voice(1).mods.size() == 1);
    CHECK(g.voice(1).mods[0].getLink(g.target(1, Sampler::kSampleStart)) != nullptr);
    CHECK(g.voice(1).mods[0].getLink(g.target(1, Sampler::kAttack)) == nullptr);

    pad_settings::resetPadSettings(g.path, 1);
    REQUIRE(g.voice(1).mods.size() == 1);
    CHECK(g.voice(1).mods[0].links.size() == 1);
}

TEST_CASE("A copied effect's links name the pad it lands on", "[drumgrid][pads][3656]") {
    Grid g;
    const auto chainOf = [&](int pad) {
        return TrackManager::padChainPath(g.path, g.tm.getPad(g.path, pad)->id);
    };
    std::vector<ChainElement> eq;
    eq.emplace_back(device("eq", false));
    g.tm.insertChainElementsByPath(chainOf(0), std::move(eq), 1);
    const auto eqPath = chainOf(0).withDevice(g.tm.getPad(g.path, 0)->getDevices()[1]->id);
    g.tm.addMod(eqPath, 0, ModType::LFO);
    g.tm.setModLinkAmount(eqPath, 0, ControlTarget::pluginParam(eqPath, 2), 0.5f);

    const auto selfLinked = [&](int pad) {
        const auto* copy = g.tm.getPad(g.path, pad)->getDevices()[1];
        const auto path = chainOf(pad).withDevice(copy->id);
        return copy->mods.size() == 1 &&
               copy->mods[0].getLink(ControlTarget::pluginParam(path, 2)) != nullptr;
    };

    SECTION("copying the effects") {
        REQUIRE(pad_settings::copyEffectsToSiblings(g.path, 0));
        CHECK(selfLinked(1));
    }
    SECTION("copying the whole pad") {
        REQUIRE(g.tm.copyPad(g.path, 0, 5));
        CHECK(selfLinked(5));
    }
}
