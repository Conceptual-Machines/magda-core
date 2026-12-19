// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// The devices a preset loads, as the media library indexes them (#3467).

#include <juce_core/juce_core.h>
#include <sqlite3.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "../../magda/daw/core/DevicePresetEnvelope.hpp"
#include "../../magda/daw/core/RackInfo.hpp"
#include "../../magda/daw/core/TrackInfo.hpp"
#include "../../magda/daw/media_db/MediaDatabase.hpp"
#include "../../magda/daw/media_db/PathRules.hpp"
#include "../../magda/daw/media_db/PresetDbIndexer.hpp"
#include "../../magda/daw/project/serialization/ProjectSerializer.hpp"

using magda::media::MediaDatabase;
using magda::media::PresetDbIndexer;
using magda::media::PresetDevice;
using magda::media::readPresetDevices;
namespace fs = std::filesystem;

namespace {

class TempDir {
  public:
    TempDir() {
        path_ = fs::temp_directory_path() /
                ("magda_preset_indexer_test_" + std::to_string(std::random_device{}()));
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] const fs::path& path() const {
        return path_;
    }

  private:
    fs::path path_;
};

magda::DeviceInfo device(const juce::String& name, magda::PluginFormat format, bool instrument) {
    magda::DeviceInfo d;
    d.name = name;
    d.pluginId = name.toLowerCase().removeCharacters(" ");
    d.format = format;
    d.isInstrument = instrument;
    d.deviceType = instrument ? magda::DeviceType::Instrument : magda::DeviceType::Effect;
    return d;
}

/// The legacy envelope PresetManager writes for chains, racks and some devices.
std::string legacyPreset(const juce::String& kind, const juce::var& payload) {
    auto* envelope = new juce::DynamicObject();
    envelope->setProperty("magdaVersion", "1.0.0");
    envelope->setProperty("kind", kind);
    envelope->setProperty("payload", payload);
    return juce::JSON::toString(juce::var(envelope)).toStdString();
}

magda::RackInfo synthRack() {
    magda::RackInfo rack;
    rack.name = "Layer";
    magda::ChainInfo first;
    first.elements.emplace_back(device("Diva", magda::PluginFormat::VST3, true));
    first.elements.emplace_back(device("Reverb", magda::PluginFormat::Internal, false));
    magda::ChainInfo second;
    second.elements.emplace_back(device("Pro-Q 3", magda::PluginFormat::AU, false));
    auto nested = std::make_unique<magda::RackInfo>();
    magda::ChainInfo inner;
    inner.elements.emplace_back(device("Diva", magda::PluginFormat::VST3, true));
    nested->chains.push_back(std::move(inner));
    second.elements.emplace_back(std::move(nested));
    rack.chains.push_back(std::move(first));
    rack.chains.push_back(std::move(second));
    return rack;
}

void writeFile(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

using DeviceRow = std::tuple<std::string, std::string, std::string>;

std::set<DeviceRow> deviceRows(sqlite3* db, const fs::path& presetPath) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db,
                       "SELECT d.name, COALESCE(d.format, ''), COALESCE(d.role, '') "
                       "FROM media_preset_device d JOIN media_file f ON f.id = d.file_id "
                       "WHERE f.path = ?",
                       -1, &stmt, nullptr);
    const auto path = magda::media::libraryPath(presetPath).string();
    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);
    std::set<DeviceRow> rows;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        rows.emplace(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)),
                     reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
                     reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)));
    }
    sqlite3_finalize(stmt);
    return rows;
}

std::set<std::string> searchNames(sqlite3* db, const std::string& match) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db,
                       "SELECT f.display_name FROM media_fts JOIN media_file f "
                       "ON f.id = media_fts.rowid WHERE media_fts MATCH ?",
                       -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, match.c_str(), -1, SQLITE_TRANSIENT);
    std::set<std::string> names;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        names.insert(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
    sqlite3_finalize(stmt);
    return names;
}

}  // namespace

TEST_CASE("A device preset names its device, format and role", "[media_db][presets]") {
    const auto text =
        legacyPreset("device", magda::ProjectSerializer::serializeDeviceInfo(
                                   device("Poly Synth", magda::PluginFormat::Internal, true)));
    REQUIRE(readPresetDevices(text) ==
            std::vector<PresetDevice>{{"Poly Synth", "MAGDA", "instrument"}});
}

TEST_CASE("A portable device preset names its plug-in", "[media_db][presets]") {
    const auto plugin = device("Pro-C 2", magda::PluginFormat::VST3, false);
    const auto text = magda::device_preset::writeEnvelope(
        plugin, juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("p.mps"),
        {"id-1", "Glue", {}, {}, {}});
    REQUIRE(text.has_value());
    REQUIRE(readPresetDevices(text->toStdString()) ==
            std::vector<PresetDevice>{{"Pro-C 2", "VST3", "effect"}});
}

TEST_CASE("A rack preset lists every device it holds, each once", "[media_db][presets]") {
    const auto text =
        legacyPreset("rack", magda::ProjectSerializer::serializeRackInfo(synthRack()));
    const auto devices = readPresetDevices(text);
    // Diva sits in two chains.
    REQUIRE(devices.size() == 3);
    REQUIRE(std::find(devices.begin(), devices.end(), PresetDevice{"Diva", "VST3", "instrument"}) !=
            devices.end());
    REQUIRE(std::find(devices.begin(), devices.end(), PresetDevice{"Reverb", "MAGDA", "effect"}) !=
            devices.end());
    REQUIRE(std::find(devices.begin(), devices.end(), PresetDevice{"Pro-Q 3", "AU", "effect"}) !=
            devices.end());
}

TEST_CASE("Indexing presets stores their devices and finds racks by device name",
          "[media_db][presets]") {
    TempDir root;
    const auto devicePreset = root.path() / "Devices" / "Poly Synth" / "Bass.mps";
    const auto rackPreset = root.path() / "Racks" / "Layer.mps";
    writeFile(devicePreset,
              legacyPreset("device", magda::ProjectSerializer::serializeDeviceInfo(device(
                                         "Poly Synth", magda::PluginFormat::Internal, true))));
    writeFile(rackPreset,
              legacyPreset("rack", magda::ProjectSerializer::serializeRackInfo(synthRack())));

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    REQUIRE(indexer.indexAll(root.path()).inserted == 2);

    REQUIRE(deviceRows(db.handle(), devicePreset) ==
            std::set<DeviceRow>{{"Poly Synth", "MAGDA", "instrument"}});
    REQUIRE(deviceRows(db.handle(), rackPreset).size() == 3);
    REQUIRE(searchNames(db.handle(), "diva") == std::set<std::string>{"Layer"});

    REQUIRE(indexer.removeOne(rackPreset));
    REQUIRE(deviceRows(db.handle(), rackPreset).empty());
    REQUIRE(searchNames(db.handle(), "diva").empty());
}

TEST_CASE("A chain preset lists its devices once though it saves them twice",
          "[media_db][presets]") {
    magda::TrackInfo track;
    track.chain.fxChainElements.emplace_back(device("Echo", magda::PluginFormat::Internal, false));
    juce::Array<juce::var> elements;
    for (const auto& element : track.chain.fxChainElements)
        elements.add(magda::ProjectSerializer::serializeChainElement(element));
    auto* payload = new juce::DynamicObject();
    payload->setProperty("elements", juce::var(elements));
    payload->setProperty("track", magda::ProjectSerializer::serializeTrackInfo(track));

    REQUIRE(readPresetDevices(legacyPreset("chain", juce::var(payload))) ==
            std::vector<PresetDevice>{{"Echo", "MAGDA", "effect"}});
}

TEST_CASE("Presets indexed before the device columns get them on the next scan",
          "[media_db][presets][migration]") {
    TempDir root;
    const auto rackPreset = root.path() / "Racks" / "Layer.mps";
    writeFile(rackPreset,
              legacyPreset("rack", magda::ProjectSerializer::serializeRackInfo(synthRack())));

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    REQUIRE(indexer.indexAll(root.path()).inserted == 1);
    // A v11 library: the row is there but nothing recorded its devices.
    db.execute("DELETE FROM media_preset_device");
    REQUIRE(indexer.indexAll(root.path()).skipped == 1);

    magda::media::migrateMediaDatabase(db.handle(), 11);
    const auto stats = indexer.indexAll(root.path());
    REQUIRE(stats.updated == 1);
    REQUIRE(deviceRows(db.handle(), rackPreset).size() == 3);
}

namespace {

std::set<std::string> indexedNames(sqlite3* db) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "SELECT display_name FROM media_file WHERE kind = 'preset'", -1, &stmt,
                       nullptr);
    std::set<std::string> names;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        names.insert(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
    sqlite3_finalize(stmt);
    return names;
}

std::string synthPreset() {
    return legacyPreset("device", magda::ProjectSerializer::serializeDeviceInfo(
                                      device("Poly Synth", magda::PluginFormat::Internal, true)));
}

}  // namespace

TEST_CASE("Indexing drops presets deleted outside MAGDA", "[media_db][presets][3240]") {
    TempDir root;
    const auto gone = root.path() / "Devices" / "Poly Synth" / "Lead.mps";
    writeFile(root.path() / "Devices" / "Poly Synth" / "Bass.mps", synthPreset());
    writeFile(gone, synthPreset());

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    REQUIRE(indexer.indexAll(root.path()).inserted == 2);

    fs::remove(gone);
    CHECK(indexer.indexAll(root.path()).removed == 1);
    CHECK(indexedNames(db.handle()) == std::set<std::string>{"Bass"});
}

TEST_CASE("Removing a folder's presets leaves other folders' rows", "[media_db][presets]") {
    TempDir user;
    TempDir factory;
    writeFile(user.path() / "Devices" / "Poly Synth" / "Mine.mps", synthPreset());
    writeFile(factory.path() / "Devices" / "Poly Synth" / "Shipped.mps", synthPreset());

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    indexer.indexAll(user.path());
    indexer.indexAll(factory.path());
    REQUIRE(indexedNames(db.handle()).size() == 2);

    CHECK(indexer.removeUnder(factory.path()) == 1);
    CHECK(indexedNames(db.handle()) == std::set<std::string>{"Mine"});
}

TEST_CASE("A deleted preset's search terms don't find the row that reuses its id",
          "[media_db][presets][fts]") {
    TempDir root;
    const auto reese = root.path() / "Devices" / "Poly Synth" / "Reese.mps";
    const auto wobble = root.path() / "Devices" / "Poly Synth" / "Wobble.mps";
    const auto pluck = root.path() / "Devices" / "Poly Synth" / "Pluck.mps";
    for (const auto& file : {reese, wobble, pluck})
        writeFile(file, synthPreset());

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    REQUIRE(indexer.upsertOne(root.path(), reese));
    REQUIRE(indexer.upsertOne(root.path(), wobble));
    const auto wobbleId = sqlite3_last_insert_rowid(db.handle());
    REQUIRE(indexer.removeOne(wobble));

    REQUIRE(indexer.upsertOne(root.path(), pluck));
    REQUIRE(sqlite3_last_insert_rowid(db.handle()) == wobbleId);
    CHECK(searchNames(db.handle(), "wobble").empty());
    CHECK(searchNames(db.handle(), "pluck") == std::set<std::string>{"Pluck"});
}
