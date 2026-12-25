// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <memory>

#include "StructuralRoundTrip.hpp"
#include "magda/daw/core/AppPaths.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/PluginPresetScanner.hpp"
#include "magda/daw/core/PresetDrops.hpp"
#include "magda/daw/core/PresetManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "tests/ScopedPresetEnvironment.hpp"

#if JUCE_MAC
    #include <CoreFoundation/CoreFoundation.h>
#endif

// Presets dropped on a track's chain or a device slot (#1329): rack presets
// insert a fresh rack where they land, and a plugin's own preset files load
// into the device they are dropped on, when they are that plugin's.

namespace {

using namespace magda;
using magda::structural_test::resetState;

/** @brief Points the presets folder at a fresh temporary one for the test's duration. */
struct PresetDirectoryScope {
    PresetDirectoryScope()
        : previous(Config::getInstance().getPresetsDir()),
          directory(juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getNonexistentChildFile("magda-preset-drops", {})) {
        REQUIRE(directory.createDirectory());
        Config::getInstance().setPresetsDir(directory.getFullPathName().toStdString());
        paths::resolve();
    }

    ~PresetDirectoryScope() {
        Config::getInstance().setPresetsDir(previous);
        paths::resolve();
        directory.deleteRecursively();
    }

    magda::test::ScopedPresetEnvironment environment;
    std::string previous;
    juce::File directory;
};

DeviceInfo effect(const juce::String& name) {
    DeviceInfo device;
    device.name = name;
    device.pluginId = "delay";
    device.format = PluginFormat::Internal;
    return device;
}

const RackInfo* rackAt(TrackId trackId, size_t index) {
    const auto& elements = TrackManager::getInstance().getChainElements(trackId);
    if (index >= elements.size())
        return nullptr;
    const auto* rack = std::get_if<std::unique_ptr<RackInfo>>(&elements[index]);
    return rack != nullptr ? rack->get() : nullptr;
}

/// A .vstpreset header naming @p classId: magic, version, class id, chunk-list offset.
void writeVstPreset(const juce::File& file, const juce::String& classId) {
    juce::MemoryOutputStream out;
    out.write("VST3", 4);
    out.writeInt(1);
    out.write(classId.toRawUTF8(), 32);
    out.writeInt64(48);
    REQUIRE(file.replaceWithData(out.getData(), out.getDataSize()));
}

int fourCC(const char* code) {
    return (code[0] << 24) | (code[1] << 16) | (code[2] << 8) | code[3];
}

/// An XML .aupreset naming the AU it was saved from.
void writeAuPreset(const juce::File& file, const char* subtype, const char* manufacturer) {
    const juce::String plist =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>"
        "<key>manufacturer</key><integer>" +
        juce::String(fourCC(manufacturer)) +
        "</integer><key>name</key><string>Test</string><key>subtype</key><integer>" +
        juce::String(fourCC(subtype)) + "</integer><key>type</key><integer>" +
        juce::String(fourCC("aumu")) + "</integer></dict></plist>\n";
    REQUIRE(file.replaceWithText(plist));
}

#if JUCE_MAC
/// Rewrites the XML plist at @p xml as a binary plist at @p binary.
bool convertToBinaryPlist(const juce::File& xml, const juce::File& binary) {
    juce::MemoryBlock text;
    if (!xml.loadFileAsData(text))
        return false;
    auto* in = CFDataCreate(kCFAllocatorDefault, static_cast<const UInt8*>(text.getData()),
                            static_cast<CFIndex>(text.getSize()));
    auto* plist = CFPropertyListCreateWithData(kCFAllocatorDefault, in, kCFPropertyListImmutable,
                                               nullptr, nullptr);
    CFRelease(in);
    if (plist == nullptr)
        return false;
    auto* out = CFPropertyListCreateData(kCFAllocatorDefault, plist,
                                         kCFPropertyListBinaryFormat_v1_0, 0, nullptr);
    CFRelease(plist);
    if (out == nullptr)
        return false;
    const auto written =
        binary.replaceWithData(CFDataGetBytePtr(out), static_cast<size_t>(CFDataGetLength(out)));
    CFRelease(out);
    return written;
}
#endif

DeviceInfo hosted(PluginFormat format) {
    DeviceInfo device;
    device.name = "Hosted";
    device.format = format;
    return device;
}

}  // namespace

TEST_CASE("A dropped rack preset inserts a fresh rack where it lands", "[presets][drop]") {
    PresetDirectoryScope scope;
    resetState();
    auto& tm = TrackManager::getInstance();
    auto& presets = PresetManager::getInstance();

    const auto trackId = tm.createTrack("Track");
    tm.addDeviceToTrack(trackId, effect("Resident"));

    RackInfo rack;
    rack.name = "Dropped";
    ChainInfo chain;
    chain.name = "Chain 1";
    chain.elements.push_back(makeDeviceElement(effect("Inside")));
    rack.chains.push_back(std::move(chain));
    REQUIRE(presets.saveRackPreset(rack, "Dropped"));

    const auto ref = presets.classifyPresetFile(
        presets.getRacksDirectory().getChildFile("Dropped").withFileExtension(".mps"));
    REQUIRE(ref.has_value());
    REQUIRE(ref->kind == PresetManager::PresetRef::Kind::Rack);

    RackInfo loaded;
    REQUIRE(presets.loadRackPreset(ref->name, loaded));

    // Twice at the front: the same preset has to make two independent racks.
    REQUIRE(insertRackPreset(ChainNodePath::trackLevel(trackId), loaded, 0));
    REQUIRE(insertRackPreset(ChainNodePath::trackLevel(trackId), loaded, 0));
    REQUIRE(tm.getChainElements(trackId).size() == 3);

    const auto* first = rackAt(trackId, 0);
    const auto* second = rackAt(trackId, 1);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(first->name == "Dropped");
    CHECK(first->id != second->id);
    REQUIRE(first->chains.size() == 1);
    CHECK(first->chains.front().elements.size() == 1);

    // One drop is one undo step.
    REQUIRE(UndoManager::getInstance().undo());
    CHECK(tm.getChainElements(trackId).size() == 2);
}

TEST_CASE("A plugin's preset file fits only its own plugin", "[presets][drop]") {
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getNonexistentChildFile("magda-native-presets", {});
    REQUIRE(folder.createDirectory());

    SECTION("VST3, by the class id in its header") {
        const juce::String ours = "0123456789ABCDEF0123456789ABCDEF";
        const auto file = folder.getChildFile("Patch.vstpreset");
        writeVstPreset(file, ours);

        auto device = hosted(PluginFormat::VST3);
        device.vst3ClassId = ours.toLowerCase();
        CHECK(PluginPresetScanner::presetFitsDevice(file, device));

        device.vst3ClassId = "FEDCBA9876543210FEDCBA9876543210";
        CHECK_FALSE(PluginPresetScanner::presetFitsDevice(file, device));

        // Not yet reported: the plugin's own loader checks the class.
        device.vst3ClassId.clear();
        CHECK(PluginPresetScanner::presetFitsDevice(file, device));
    }

    SECTION("AU, by the subtype and manufacturer in its plist") {
        const auto file = folder.getChildFile("Patch.aupreset");
        writeAuPreset(file, "Smpl", "appl");

        auto device = hosted(PluginFormat::AU);
        device.fileOrIdentifier = "AudioUnit:Synths/aumu,Smpl,appl";
        CHECK(PluginPresetScanner::presetFitsDevice(file, device));

        device.fileOrIdentifier = "AudioUnit:Synths/aumu,Othr,appl";
        CHECK_FALSE(PluginPresetScanner::presetFitsDevice(file, device));

        // A file that names nothing readable goes to the plugin.
        const auto unreadable = folder.getChildFile("Unreadable.aupreset");
        REQUIRE(unreadable.replaceWithText("bplist00"));
        CHECK(PluginPresetScanner::presetFitsDevice(unreadable, device));

#if JUCE_MAC
        // JUCE's AU host writes binary plists, which name the plugin too (#3628).
        const auto binary = folder.getChildFile("Binary.aupreset");
        REQUIRE(convertToBinaryPlist(file, binary));
        CHECK_FALSE(PluginPresetScanner::presetFitsDevice(binary, device));
        CHECK(PluginPresetScanner::describePresetOwner(binary) == "the AU Smpl/appl");
        device.fileOrIdentifier = "AudioUnit:Synths/aumu,Smpl,appl";
        CHECK(PluginPresetScanner::presetFitsDevice(binary, device));
#endif
    }

    SECTION("only in the device's own format") {
        const auto vst = folder.getChildFile("Patch.vstpreset");
        writeVstPreset(vst, "0123456789ABCDEF0123456789ABCDEF");
        CHECK_FALSE(PluginPresetScanner::presetFitsDevice(vst, hosted(PluginFormat::AU)));
        CHECK_FALSE(PluginPresetScanner::presetFitsDevice(vst, effect("Built in")));
        CHECK_FALSE(PluginPresetScanner::presetFitsDevice(folder.getChildFile("Missing.vstpreset"),
                                                          hosted(PluginFormat::VST3)));
    }

    folder.deleteRecursively();
}

namespace {

DeviceInfo drumGrid() {
    DeviceInfo device;
    device.name = "Drum Grid";
    device.pluginId = "drumgrid";
    device.format = PluginFormat::Internal;
    device.isInstrument = true;
    device.deviceType = DeviceType::Instrument;
    return device;
}

PresetManager::PresetRef savedRackPreset(const juce::String& name) {
    RackInfo rack;
    rack.name = name;
    ChainInfo chain;
    chain.elements.push_back(makeDeviceElement(effect("Inside")));
    rack.chains.push_back(std::move(chain));
    REQUIRE(PresetManager::getInstance().saveRackPreset(rack, name));
    return {PresetManager::PresetRef::Kind::Rack, name, {}};
}

}  // namespace

TEST_CASE("A preset dropped on a pad's chain lands in that chain, one pad edit each",
          "[presets][drop][drumgrid]") {
    PresetDirectoryScope scope;
    resetState();
    auto& tm = TrackManager::getInstance();
    auto& presets = PresetManager::getInstance();
    const auto trackId = tm.createTrack("Drums");
    const auto gridPath =
        ChainNodePath::topLevelDevice(trackId, tm.addDeviceToTrack(trackId, drumGrid()));
    tm.setPadDevice(gridPath, 0, effect("Voice"));
    const auto* pad = tm.getPad(gridPath, 0);
    REQUIRE(pad != nullptr);
    const auto padPath = TrackManager::padChainPath(gridPath, pad->id);

    std::vector<ChainElement> pair;
    pair.push_back(makeDeviceElement(effect("First")));
    pair.push_back(makeDeviceElement(effect("Second")));
    REQUIRE(presets.saveChainPreset(pair, "Pair"));
    const PresetManager::PresetRef chainRef{PresetManager::PresetRef::Kind::Chain, "Pair", {}};

    const auto rack = dropPresetIntoChain(savedRackPreset("Layer"), padPath, 100);
    CHECK(rack.applied);
    CHECK(rack.elementsInserted == 1);
    const auto chain = dropPresetIntoChain(chainRef, padPath, 100);
    CHECK(chain.applied);
    CHECK(chain.elementsInserted == 2);

    pad = tm.getPad(gridPath, 0);
    REQUIRE(pad != nullptr);
    REQUIRE(pad->elements.size() == 4);
    CHECK(isRack(pad->elements[1]));
    // The track's own chain holds only the grid.
    CHECK(tm.getChainElements(trackId).size() == 1);

    REQUIRE(UndoManager::getInstance().undo());
    pad = tm.getPad(gridPath, 0);
    REQUIRE(pad != nullptr);
    CHECK(pad->elements.size() == 2);
}

TEST_CASE("A rack preset dropped on a rack's chain lands in that chain", "[presets][drop]") {
    PresetDirectoryScope scope;
    resetState();
    auto& tm = TrackManager::getInstance();
    const auto trackId = tm.createTrack("Track");
    const auto outerId = tm.addRackToTrack(trackId);
    const auto chainPath =
        ChainNodePath::chain(trackId, outerId, tm.getRack(trackId, outerId)->chains.front().id);

    const auto result = dropPresetIntoChain(savedRackPreset("Nested"), chainPath, 0);
    CHECK(result.applied);
    const auto* chain = tm.getChainByPath(chainPath);
    REQUIRE(chain != nullptr);
    REQUIRE(chain->elements.size() == 1);
    CHECK(isRack(chain->elements.front()));

    REQUIRE(UndoManager::getInstance().undo());
    CHECK(tm.getChainByPath(chainPath)->elements.empty());
}

TEST_CASE("A rack preset file outside the library loads into a rack", "[presets][rack_file]") {
    PresetDirectoryScope scope;
    resetState();
    auto& tm = TrackManager::getInstance();
    auto& presets = PresetManager::getInstance();
    const auto trackId = tm.createTrack("Track");
    const auto rackPath = ChainNodePath::rack(trackId, tm.addRackToTrack(trackId));

    savedRackPreset("Group/Shared");
    const auto inLibrary = presets.getRacksDirectory().getChildFile("Group/Shared.mps");
    // Outside Racks/, as a file downloaded from another user is.
    const auto outside = scope.directory.getChildFile("Downloads/Shared.mps");
    REQUIRE(outside.getParentDirectory().createDirectory());

    SECTION("with no preset name, so a save can't overwrite a library namesake") {
        // Its payload carries the sender's own preset name.
        RackInfo sent;
        REQUIRE(presets.loadRackPreset("Group/Shared", sent));
        REQUIRE(sent.presetName == "Group/Shared");
        REQUIRE(presets.saveRackPreset(sent, "Sent"));
        REQUIRE(presets.getRacksDirectory().getChildFile("Sent.mps").moveFileTo(outside));

        RackInfo loaded;
        REQUIRE(presets.loadRackPresetFile(outside, loaded));
        CHECK(loaded.presetName.isEmpty());

        REQUIRE(tm.applyRackPreset(rackPath, loaded));
        const auto* live = tm.getRackByPath(rackPath);
        REQUIRE(live != nullptr);
        CHECK(live->name == "Group/Shared");
        CHECK(live->presetName.isEmpty());
        REQUIRE(live->chains.size() == 1);
        REQUIRE(live->chains.front().elements.size() == 1);
        CHECK(getDevice(live->chains.front().elements.front()).name == "Inside");
    }

    SECTION("a library file picked by hand keeps its library name") {
        RackInfo loaded;
        REQUIRE(presets.loadRackPresetFile(inLibrary, loaded));
        CHECK(loaded.presetName == "Group/Shared");
    }

    SECTION("another kind of preset is refused") {
        REQUIRE(presets.writeDevicePresetFile(effect("Not a rack"), outside));
        RackInfo loaded;
        CHECK_FALSE(presets.loadRackPresetFile(outside, loaded));
        CHECK(presets.getLastError().isNotEmpty());
    }
}

TEST_CASE("A device preset file outside the library loads into its device",
          "[presets][device_file]") {
    PresetDirectoryScope scope;
    resetState();
    auto& tm = TrackManager::getInstance();
    auto& presets = PresetManager::getInstance();
    const auto trackId = tm.createTrack("Track");
    auto echo = effect("Echo");
    echo.pluginId = "preset-file-echo";  // an id no migration rewrites on load
    const auto path = ChainNodePath::topLevelDevice(trackId, tm.addDeviceToTrack(trackId, echo));

    // The payload carries the sender's own preset name.
    auto sent = echo;
    sent.presetName = "Group/Shared";
    sent.gainDb = -6.0f;
    const auto outside = scope.directory.getChildFile("Downloads/Shared.mps");
    REQUIRE(outside.getParentDirectory().createDirectory());

    DeviceInfo loaded;

    SECTION("with no preset name") {
        REQUIRE(presets.writeDevicePresetFile(sent, outside));
        REQUIRE(presets.loadDevicePresetFile("Echo", outside, loaded));
        CHECK(loaded.presetName.isEmpty());

        tm.getDeviceInChainByPath(path)->presetName = "Earlier";
        REQUIRE(tm.applyDevicePreset(path, loaded));
        const auto* live = tm.getDeviceInChainByPath(path);
        CHECK(live->gainDb == -6.0f);
        CHECK(live->presetName.isEmpty());
    }

    SECTION("a file from the device's own library folder keeps its library name") {
        REQUIRE(presets.saveDevicePreset(sent, "Group/Shared"));
        const auto inLibrary =
            presets.getDevicePluginDirectory("Echo").getChildFile("Group/Shared.mps");
        REQUIRE(presets.loadDevicePresetFile("Echo", inLibrary, loaded));
        CHECK(loaded.presetName == "Group/Shared");

        // The name would address a file in the other device's folder.
        REQUIRE(presets.loadDevicePresetFile("Other", inLibrary, loaded));
        CHECK(loaded.presetName.isEmpty());
    }

    SECTION("another device's preset leaves the device alone") {
        auto other = sent;
        other.pluginId = "reverb";
        REQUIRE(presets.writeDevicePresetFile(other, outside));
        REQUIRE(presets.loadDevicePresetFile("Echo", outside, loaded));
        CHECK_FALSE(tm.applyDevicePreset(path, loaded));
        CHECK(tm.getDeviceInChainByPath(path)->gainDb == 0.0f);
    }

    SECTION("another kind of preset is refused") {
        savedRackPreset("Rack");
        CHECK_FALSE(presets.loadDevicePresetFile(
            "Echo", presets.getRacksDirectory().getChildFile("Rack.mps"), loaded));
        CHECK(presets.getLastError().isNotEmpty());
    }
}

TEST_CASE("Presets dropped from outside the library load by their content (#3795)",
          "[presets][drop][outside]") {
    PresetDirectoryScope scope;
    resetState();
    auto& tm = TrackManager::getInstance();
    auto& presets = PresetManager::getInstance();
    const auto trackId = tm.createTrack("Track");
    const auto trackPath = ChainNodePath::trackLevel(trackId);
    tm.addDeviceToTrack(trackId, effect("Resident"));

    const auto downloads = scope.directory.getChildFile("Downloads");
    REQUIRE(downloads.createDirectory());
    using Kind = PresetManager::PresetRef::Kind;

    // Saves a rack, then moves the file out as if another user had sent it.
    const auto sentRack = [&] {
        savedRackPreset("Sent");
        const auto file = downloads.getChildFile("Sent.mps");
        REQUIRE(presets.getRacksDirectory().getChildFile("Sent.mps").moveFileTo(file));
        return file;
    };
    const auto sentTrack = [&] {
        TrackInfo source;
        source.name = "Sender";
        source.chainPresetName = "Sender's own";
        source.chain.fxChainElements.push_back(makeDeviceElement(effect("First")));
        source.chain.fxChainElements.push_back(makeDeviceElement(effect("Second")));
        REQUIRE(presets.saveChainPreset(source, "Pair"));
        const auto file = downloads.getChildFile("Pair.mps");
        REQUIRE(presets.getChainsDirectory().getChildFile("Pair.mps").moveFileTo(file));
        return file;
    };

    SECTION("a rack goes in where it lands") {
        const auto ref = chainDropPreset(sentRack());
        REQUIRE(ref.has_value());
        CHECK(ref->kind == Kind::Rack);
        REQUIRE(dropPresetIntoChain(*ref, trackPath, 0).applied);
        const auto* rack = rackAt(trackId, 0);
        REQUIRE(rack != nullptr);
        CHECK(rack->name == "Sent");
        CHECK(rack->presetName.isEmpty());
        CHECK(tm.getChainElements(trackId).size() == 2);
    }

    SECTION("a track preset replaces the chain and clears the preset name") {
        tm.getTrack(trackId)->chainPresetName = "Earlier";
        const auto ref = chainDropPreset(sentTrack());
        REQUIRE(ref.has_value());
        CHECK(ref->kind == Kind::Chain);
        REQUIRE(dropPresetIntoChain(*ref, trackPath, 0).applied);
        REQUIRE(tm.getChainElements(trackId).size() == 2);
        CHECK(getDevice(tm.getChainElements(trackId)[0]).name == "First");
        CHECK(tm.getTrack(trackId)->chainPresetName.isEmpty());
    }

    SECTION("a device preset goes in where it lands, and fits only its own device") {
        const auto file = downloads.getChildFile("Echo.mps");
        auto echo = effect("Echo");
        echo.presetName = "Sender's own";
        REQUIRE(presets.writeDevicePresetFile(echo, file));
        CHECK(magdaPresetFitsDevice(file, effect("Resident")));
        auto other = effect("Other");
        other.pluginId = "reverb";
        CHECK_FALSE(magdaPresetFitsDevice(file, other));

        const auto ref = chainDropPreset(file);
        REQUIRE(ref.has_value());
        CHECK(ref->kind == Kind::Device);
        REQUIRE(dropPresetIntoChain(*ref, trackPath, 0).applied);
        REQUIRE(tm.getChainElements(trackId).size() == 2);
        const auto& added = getDevice(tm.getChainElements(trackId)[0]);
        CHECK(added.name == "Echo");
        CHECK(added.presetName.isEmpty());
    }

    SECTION("each makes a track of its own, and a broken one makes none") {
        const auto broken = downloads.getChildFile("Broken.mps");
        REQUIRE(broken.replaceWithText(R"({"kind": "rack", "payload": 3})"));
        const auto refs =
            chainDropPresets({sentRack().getFullPathName(), sentTrack().getFullPathName(),
                              broken.getFullPathName()});
        REQUIRE(refs.size() == 3);
        const auto before = tm.getTracks().size();
        const auto failures = createTracksFromPresets(refs);
        REQUIRE(failures.size() == 1);
        CHECK(failures.front().error.isNotEmpty());

        const auto& tracks = tm.getTracks();
        REQUIRE(tracks.size() == before + 2);
        CHECK(tracks[before].name == "Sent");
        CHECK(rackAt(tracks[before].id, 0) != nullptr);
        CHECK(tracks[before + 1].name == "Pair");
        CHECK(tracks[before + 1].chain.fxChainElements.size() == 2);
        CHECK(tracks[before + 1].chainPresetName.isEmpty());

        REQUIRE(UndoManager::getInstance().undo());
        CHECK(tm.getTracks().size() == before);
    }

    SECTION("a chain-only preset's track gets the colour a new track would") {
        std::vector<ChainElement> elements;
        elements.push_back(makeDeviceElement(effect("Only")));
        REQUIRE(presets.saveChainPreset(elements, "Bare"));
        const auto file = downloads.getChildFile("Bare.mps");
        REQUIRE(presets.getChainsDirectory().getChildFile("Bare.mps").moveFileTo(file));

        const auto plain = tm.createTrack("Plain");
        const auto expected = tm.getTrack(plain)->colour;
        tm.deleteTrack(plain);

        REQUIRE(createTracksFromPresets(chainDropPresets({file.getFullPathName()})).empty());
        CHECK(tm.getTracks().back().name == "Bare");
        CHECK(tm.getTracks().back().colour == expected);
        CHECK(tm.getTracks().back().colour.isOpaque());
    }

    SECTION("a file that holds no chain preset is left alone") {
        const auto text = downloads.getChildFile("Notes.mps");
        REQUIRE(text.replaceWithText("not a preset"));
        CHECK_FALSE(chainDropPreset(text).has_value());

        REQUIRE(presets.saveCurvePreset({}, "Curve"));
        const auto curve = downloads.getChildFile("Curve.mps");
        REQUIRE(presets.getCurvesDirectory().getChildFile("Curve.mps").moveFileTo(curve));
        CHECK_FALSE(chainDropPreset(curve).has_value());

        const auto renamed = downloads.getChildFile("Sent.json");
        REQUIRE(sentRack().moveFileTo(renamed));
        CHECK_FALSE(chainDropPreset(renamed).has_value());
    }

    SECTION("a file replaced between drags is read again") {
        const auto file = sentRack();
        REQUIRE(chainDropPreset(file)->kind == Kind::Rack);
        REQUIRE(presets.writeDevicePresetFile(effect("Echo"), file));
        CHECK(chainDropPreset(file)->kind == Kind::Device);
    }
}

TEST_CASE("Preset folders merge into one tree, the first folder's file winning", "[presets]") {
    const auto base = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("magda-preset-roots", {});
    const auto user = base.getChildFile("user");
    const auto older = base.getChildFile("older");
    for (const auto& file :
         {user.getChildFile("Lead.vstpreset"), user.getChildFile("Bass/Sub.vstpreset"),
          older.getChildFile("Lead.vstpreset"), older.getChildFile("Bass/Reese.vstpreset"),
          older.getChildFile("Pad.vstpreset")}) {
        REQUIRE(file.getParentDirectory().createDirectory());
        REQUIRE(file.replaceWithText("x"));
    }

    const auto tree = PluginPresetScanner::scanDirectories({user, older}, ".vstpreset");

    REQUIRE(tree.roots.size() == 3);
    CHECK(tree.roots[0].isFolder);
    CHECK(tree.roots[0].name == "Bass");
    CHECK(tree.roots[0].children.size() == 2);
    CHECK(tree.roots[1].name == "Lead");
    CHECK(tree.roots[1].file == user.getChildFile("Lead.vstpreset"));
    CHECK(tree.roots[2].name == "Pad");

    base.deleteRecursively();
}
