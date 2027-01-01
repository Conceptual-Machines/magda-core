// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <memory>
#include <vector>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_api.hpp"
#include "magda/daw/api/remote_model_bridge.hpp"
#include "magda/daw/api/remote_proposals.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/RackDevices.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/TrackPropertyCommands.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Device-chain and mixer-routing steps replayed through their published forms (#3525).

namespace {

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

juce::String snapshot() {
    juce::StringArray out;
    for (const auto& track : TrackManager::getInstance().getTracks())
        out.add(juce::JSON::toString(ProjectSerializer::serializeTrackInfo(track)));
    for (const auto& clip : ClipManager::getInstance().getClips())
        out.add(juce::JSON::toString(ProjectSerializer::serializeClipInfo(clip)));
    return out.joinIntoString("\n");
}

juce::String firstDifference(const juce::String& expected, const juce::String& actual) {
    juce::StringArray a, b;
    a.addLines(expected);
    b.addLines(actual);
    for (int i = 0; i < std::max(a.size(), b.size()); ++i)
        if (a[i] != b[i])
            return "line " + juce::String(i + 1) + ": expected '" + a[i].trim() + "', got '" +
                   b[i].trim() + "'";
    return {};
}

class EditStreamDevicesTest final : public juce::UnitTest {
  public:
    EditStreamDevicesTest() : juce::UnitTest("Edit Stream Devices", "magda") {}

    void runTest() override {
        beginTest("Device-chain and routing steps replay exactly on a copy (#3525)");
        {
            Fixture fixture;
            auto& tm = TrackManager::getInstance();
            const auto a = tm.createTrack("A", TrackType::Media);
            const auto b = tm.createTrack("B", TrackType::Media);
            const auto addCompressor = [&] {
                const auto added = fixture.run(
                    "devices.add", object({{"trackId", a}, {"catalogId", "magda_compressor"}}));
                expect(added.ok);
                return getDevice(tm.getTrack(a)->chain.fxChainElements.back()).id;
            };
            const auto comp1 = ChainNodePath::topLevelDevice(a, addCompressor());
            const auto comp2Id = addCompressor();
            const auto comp2 = ChainNodePath::topLevelDevice(a, comp2Id);
            expect(fixture
                       .run("mods.create", object({{"devicePath", toJson(makeDevicePathDto(comp1))},
                                                   {"type", "lfo"}}))
                       .ok);
            tm.getDeviceInChainByPath(comp1)->deltaSolo = true;
            // A send's first use makes its destination a bus, which undo does not hand back.
            tm.addSend(a, b);
            tm.removeSend(a, tm.getTrack(a)->sends.front().busIndex);

            std::vector<juce::String> states{snapshot()};
            const auto mark = static_cast<juce::int64>(fixture.service.currentRevision());
            const auto record = [&] {
                fixture.service.edits().settle();
                states.push_back(snapshot());
            };
            const auto exec = [&](std::unique_ptr<UndoableCommand> command) {
                UndoManager::getInstance().executeCommand(std::move(command));
                record();
            };

            exec(std::make_unique<SetDeviceBypassedCommand>(comp1, true));
            exec(std::make_unique<SetModNameCommand>(comp1, 0, "Wobble"));
            const auto& lfo = tm.getDeviceInChainByPath(comp1)->mods[0];
            exec(std::make_unique<SetModCurveCommand>(
                comp1, 0, lfo.curvePreset, lfo.curvePoints, CurvePreset::RampUp,
                std::vector<CurvePointData>{{0.0f, 0.0f, 1.0f}, {0.5f, 1.0f, 0.0f}}, "Curve"));
            SidechainConfig sidechain;
            sidechain.type = SidechainConfig::Type::Audio;
            sidechain.sourceTrackId = b;
            exec(std::make_unique<SetSidechainConfigCommand>(comp2, sidechain));

            auto addRack =
                std::make_unique<AddRackByPathCommand>(ChainNodePath::trackLevel(a), "Rack");
            auto* rackCommand = addRack.get();
            exec(std::move(addRack));
            const auto rack = ChainNodePath::rack(a, rackCommand->getCreatedRackId());
            auto addChain = std::make_unique<AddChainByPathCommand>(rack, "Extra");
            auto* chainCommand = addChain.get();
            exec(std::move(addChain));
            const auto chain = rack.withChain(chainCommand->getCreatedChainId());
            exec(std::make_unique<SetMacroNameCommand>(rack, 0, "Drive"));
            RackPropertyPatch rackPatch;
            rackPatch.bypassed = true;
            rackPatch.volumeDb = -3.0f;
            exec(std::make_unique<SetRackPropertiesByPathCommand>(rack, rackPatch));
            RackPropertyPatch hitPatch;
            hitPatch.variationOrder = VariationOrder::Backward;
            hitPatch.cutRepeats = true;
            hitPatch.variationKeys = true;
            hitPatch.variationKey = 24;
            exec(std::make_unique<SetRackPropertiesByPathCommand>(rack, hitPatch));
            ChainPropertyPatch chainPatch;
            chainPatch.name = "Wet";
            chainPatch.variation = 2;
            chainPatch.muted = true;
            chainPatch.pan = -0.25f;
            ChainNoteDelay delay;
            delay.mode = ChainNoteDelay::Mode::Synced;
            delay.noteValue = 6;
            chainPatch.noteDelay = delay;
            exec(std::make_unique<SetChainPropertiesByPathCommand>(chain, chainPatch));

            exec(std::make_unique<MoveChainElementsCommand>(std::vector{comp2}, chain, 0));
            const auto moved = chain.withDevice(comp2Id);
            expect(tm.getDeviceInChainByPath(moved) != nullptr);
            std::vector<ChainElement> copies;
            copies.emplace_back(*tm.getDeviceInChainByPath(comp1));
            exec(std::make_unique<PasteChainElementsCommand>(ChainNodePath::trackLevel(a),
                                                             std::move(copies), 0));
            auto preset = *tm.getDeviceInChainByPath(comp1);
            expect(!preset.parameters.empty());
            preset.parameters[0].currentValue = 0.125f;
            exec(std::make_unique<ApplyDevicePresetCommand>(comp1, preset));
            exec(std::make_unique<WrapChainElementsInRackCommand>(std::vector{comp1}, "Wrapped"));

            exec(std::make_unique<AddSendCommand>(a, b));
            expect(tm.getTrack(a)->sends.size() == 1);
            const auto bus = tm.getTrack(a)->sends.front().busIndex;
            exec(std::make_unique<SetSendLevelCommand>(a, bus, 0.5f));
            exec(std::make_unique<RemoveSendCommand>(a, bus));
            const auto routingBefore = tm.getTrack(a)->routingState();
            auto routingAfter = routingBefore;
            routingAfter.midiInputChannel = 3;
            exec(std::make_unique<SetTrackRoutingCommand>(std::vector{routingBefore},
                                                          std::vector{routingAfter}));

            expect(fixture
                       .run("devices.replace",
                            object({{"devicePath", toJson(makeDevicePathDto(moved))},
                                    {"catalogId", "magda_eq"}}))
                       .ok);
            record();

            DeviceInfo multiband;
            multiband.pluginId = kMultibandRackDeviceId;
            multiband.name = "Bands";
            exec(std::make_unique<AddDeviceToTrackCommand>(b, multiband));
            const auto& bands = tm.getTrack(b)->chain.fxChainElements;
            expect(!bands.empty() && isRack(bands.back()));
            const auto bandRack = ChainNodePath::rack(b, getRack(bands.back()).id);
            exec(std::make_unique<SplitRackBandCommand>(bandRack, 0));

            exec(std::make_unique<RemoveChainByPathCommand>(chain));
            exec(std::make_unique<RemoveRackByPathCommand>(rack));

            const auto edits = fixture.run("history.edits", object({{"sinceRevision", mark}}));
            const auto* steps = edits.result["steps"].getArray();
            const auto count = static_cast<int>(states.size()) - 1;
            expect(steps != nullptr && steps->size() == count,
                   "steps: " + juce::String(steps == nullptr ? -1 : steps->size()));
            if (steps == nullptr || steps->size() != count)
                return;
            for (const auto& step : *steps)
                expect(static_cast<bool>(step["reproducible"]),
                       step["name"].toString() + " is not reproducible");

            const auto apply = [&](const juce::var& step, const char* list) {
                const auto response =
                    fixture.run("history.applyStep",
                                object({{"name", step["name"]}, {"operations", step[list]}}));
                auto why = response.error.message;
                for (const auto& issue : response.error.issues)
                    why << " [" << issue.path << " " << issue.message << "]";
                why << " " << juce::JSON::toString(response.error.details, true);
                expect(response.ok, step["name"].toString() + " " + list + ": " + why);
            };
            // This project is a copy in the state after every step: the inverses walk it back.
            for (int i = count - 1; i >= 0; --i) {
                const auto& step = steps->getReference(i);
                apply(step, "inverse");
                const auto diff = firstDifference(states[static_cast<size_t>(i)], snapshot());
                expect(diff.isEmpty(), "undoing " + step["name"].toString() + ", " + diff);
            }
            for (int i = 0; i < count; ++i) {
                const auto& step = steps->getReference(i);
                apply(step, "operations");
                const auto diff = firstDifference(states[static_cast<size_t>(i) + 1], snapshot());
                expect(diff.isEmpty(), "redoing " + step["name"].toString() + ", " + diff);
            }
        }
    }

  private:
    struct Fixture {
        MagdaApiLive api;
        RemoteApiService service{api};
        std::unique_ptr<ModelChangeBridge> bridge;

        Fixture() {
            reset();
            bridge = std::make_unique<ModelChangeBridge>(service);
        }

        ~Fixture() {
            bridge.reset();
            reset();
        }

        Fixture(const Fixture&) = delete;
        Fixture& operator=(const Fixture&) = delete;

        static void reset() {
            AutomationManager::getInstance().clearAll();
            ClipManager::getInstance().clearAllClips();
            TrackManager::getInstance().clearAllTracks();
            UndoManager::getInstance().clearHistory();
            SelectionManager::getInstance().clearSelection();
            ProposalBoard::getInstance().clear();
        }

        Response run(const juce::String& name, const juce::var& input) {
            Response captured;
            service.dispatch(name, input, fullyGrantedContext(),
                             [&captured](Response response) { captured = std::move(response); });
            return captured;
        }
    };
};

EditStreamDevicesTest editStreamDevicesTest;

}  // namespace
