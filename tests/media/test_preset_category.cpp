// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Preset categories in the media library (#3598).

#include <juce_core/juce_core.h>
#include <sqlite3.h>

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../../magda/daw/core/DevicePresetList.hpp"
#include "../../magda/daw/core/TrackRole.hpp"
#include "../../magda/daw/media_db/MediaDatabase.hpp"
#include "../../magda/daw/media_db/MediaDbIndexer.hpp"
#include "../../magda/daw/media_db/MediaDbQuery.hpp"
#include "../../magda/daw/media_db/PathRules.hpp"
#include "../../magda/daw/media_db/PresetCategory.hpp"
#include "../../magda/daw/media_db/PresetDbIndexer.hpp"

using namespace magda::media;
namespace fs = std::filesystem;

namespace {

class TempDir {
  public:
    TempDir() {
        path_ = fs::temp_directory_path() /
                ("magda_preset_category_test_" + std::to_string(std::random_device{}()));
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

void writeFile(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

template <typename T> void append(std::string& out, T value) {
    char bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    out.append(bytes, sizeof(T));
}

/// A .vstpreset with a state chunk and an Info chunk holding @p attributes.
std::string vstPreset(const std::vector<std::pair<std::string, std::string>>& attributes) {
    std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<MetaInfo>";
    for (const auto& [id, value] : attributes)
        xml += "<Attribute id=\"" + id + "\" value=\"" + value + "\" type=\"string\"/>";
    xml += "</MetaInfo>";
    const std::string state = "state-bytes";

    std::string out = "VST3";
    append<std::int32_t>(out, 1);
    out += std::string(32, 'A');
    const auto listOffset = static_cast<std::int64_t>(48 + state.size() + xml.size());
    append(out, listOffset);
    out += state + xml;
    out += "List";
    append<std::int32_t>(out, 2);
    out += "Comp";
    append<std::int64_t>(out, 48);
    append(out, static_cast<std::int64_t>(state.size()));
    out += "Info";
    append(out, static_cast<std::int64_t>(48 + state.size()));
    append(out, static_cast<std::int64_t>(xml.size()));
    return out;
}

std::string categoryOf(MediaDatabase& db, const fs::path& path) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db.handle(), "SELECT COALESCE(category, '') FROM media_file WHERE path = ?",
                       -1, &stmt, nullptr);
    const auto stored = libraryPath(path).string();
    sqlite3_bind_text(stmt, 1, stored.c_str(), -1, SQLITE_TRANSIENT);
    std::string category = "<missing>";
    if (sqlite3_step(stmt) == SQLITE_ROW)
        category = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    sqlite3_finalize(stmt);
    return category;
}

std::string devicePreset(const std::string& deviceName, const std::string& tags = "[]") {
    return R"({"magdaVersion":"1.0.0","kind":"device","tags":)" + tags + R"(,"payload":{"name":")" +
           deviceName + R"(","pluginId":"x","format":0}})";
}

std::set<std::string> names(const std::vector<QueryResult>& results) {
    std::set<std::string> out;
    for (const auto& r : results)
        out.insert(r.path.stem().string());
    return out;
}

}  // namespace

TEST_CASE("A preset's category comes from its metadata, then its folders, then its tags",
          "[media_db][presets][category]") {
    PresetCategorySources sources;
    sources.metadata = "Bass|Synth Bass";
    sources.folders = {"Leads"};
    sources.tags = {"pad"};
    REQUIRE(presetCategory(sources) == "Bass/Synth Bass");

    sources.metadata.clear();
    REQUIRE(presetCategory(sources) == "Leads");

    sources.folders.clear();
    REQUIRE(presetCategory(sources) == "Pad");

    sources.tags.clear();
    REQUIRE(presetCategory(sources).empty());
}

TEST_CASE("Folders naming the device are left out of the category, and repeats collapse",
          "[media_db][presets][category]") {
    PresetCategorySources sources;
    sources.folders = {"Serum", "Bass", "bass", " Reese "};
    sources.deviceNames = {"serum"};
    REQUIRE(presetCategory(sources) == "Bass/Reese");

    sources.metadata = "Accordion|Accordion";
    REQUIRE(presetCategory(sources) == "Accordion");
}

TEST_CASE("A standard preset folder's vendor and plug-in folders are not categories",
          "[media_db][presets][category]") {
    REQUIRE(
        presetCategoryFolders("/Users/a/Documents/VST3 Presets/Vendor/Synth/Bass/Reese/x.vstpreset",
                              {}) == std::vector<std::string>{"Bass", "Reese"});
    REQUIRE(presetCategoryFolders("/Users/a/Library/Audio/Presets/Vendor/Synth/Pads/x.aupreset",
                                  {}) == std::vector<std::string>{"Pads"});
    REQUIRE(presetCategoryFolders("/Users/a/Music/Packs/Leads/Saw/x.fxp", "/Users/a/Music/Packs") ==
            std::vector<std::string>{"Leads", "Saw"});
    REQUIRE(presetCategoryFolders("/Users/a/Music/Packs/x.fxp", "/Users/a/Music/Packs").empty());
    REQUIRE(presetCategoryFolders("/Users/a/Music/Packs/Leads/x.fxp", {}).empty());
    REQUIRE(presetCategoryFolders("/home/a/.vst3/presets/Vendor/Synth/Bass/x.vstpreset", {}) ==
            std::vector<std::string>{"Bass"});
    // Directly in the plug-in's folder: no category, though the scan started higher up.
    REQUIRE(presetCategoryFolders("/Users/a/Library/Audio/Presets/Vendor/Synth/x.aupreset",
                                  "/Users/a/Library/Audio/Presets")
                .empty());
}

TEST_CASE("A .vstpreset's Info chunk gives its instrument category and plug-in",
          "[media_db][presets][category]") {
    TempDir dir;
    const auto file = dir.path() / "Reese.vstpreset";
    writeFile(file, vstPreset({{"MediaType", "VstPreset"},
                               {"PlugInName", "Synth"},
                               {"MusicalInstrument", "Bass|Synth Bass"}}));
    const auto info = readVstPresetInfo(file);
    REQUIRE(info.has_value());
    REQUIRE(info->category == "Bass|Synth Bass");
    REQUIRE(info->pluginName == "Synth");

    writeFile(file, vstPreset({{"MusicalCategory", "Lead"}}));
    REQUIRE(readVstPresetInfo(file)->category == "Lead");

    writeFile(file, "not a preset");
    REQUIRE_FALSE(readVstPresetInfo(file).has_value());
}

TEST_CASE("The category tree counts each node's presets and everything under it",
          "[media_db][presets][category]") {
    const auto tree = categoryTree({{"Bass/Reese", 3}, {"bass", 2}, {"Bass/Sub", 1}, {"Atmos", 4}});
    REQUIRE(tree.size() == 2);
    REQUIRE(tree[0].name == "Atmos");
    REQUIRE(tree[0].count == 4);
    REQUIRE(tree[1].name == "Bass");
    REQUIRE(tree[1].count == 6);
    REQUIRE(tree[1].children.size() == 2);
    REQUIRE(tree[1].children[0].path == "Bass/Reese");
    REQUIRE(tree[1].children[0].count == 3);
    REQUIRE(tree[1].children[1].path == "Bass/Sub");

    // SQLite's NOCASE folds ASCII only, so the tree does too.
    REQUIRE(categoryTree({{"\xC3\x89thnic", 1}, {"\xC3\xA9thnic", 1}}).size() == 2);
}

TEST_CASE("MAGDA presets take their category from the folders under the device's",
          "[media_db][presets][category]") {
    TempDir root;
    const auto reese = root.path() / "Devices" / "Poly Synth" / "Bass" / "Reese" / "Wide.mps";
    const auto plain = root.path() / "Devices" / "Poly Synth" / "Init.mps";
    const auto tagged = root.path() / "Racks" / "Layer.mps";
    writeFile(reese, devicePreset("Poly Synth"));
    writeFile(plain, devicePreset("Poly Synth"));
    writeFile(tagged, devicePreset("Poly Synth", R"(["pads"])"));

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    REQUIRE(indexer.indexAll(root.path()).inserted == 3);
    REQUIRE(categoryOf(db, reese) == "Bass/Reese");
    REQUIRE(categoryOf(db, plain).empty());
    REQUIRE(categoryOf(db, tagged) == "Pads");
}

TEST_CASE("Plug-in presets in a library folder get a category, and a filter finds the subtree",
          "[media_db][presets][category]") {
    TempDir dir;
    const auto metadata = dir.path() / "Synth" / "Leads" / "Tagged.vstpreset";
    const auto reese = dir.path() / "Synth" / "Bass" / "Reese" / "Wide.fxp";
    const auto sub = dir.path() / "Synth" / "Bass" / "Deep.fxp";
    const auto loose = dir.path() / "Loose.fxp";
    writeFile(metadata, vstPreset({{"MusicalInstrument", "Bass|Synth Bass"}}));
    writeFile(reese, "fxp");
    writeFile(sub, "fxp");
    writeFile(loose, "fxp");

    MediaDatabase db(":memory:");
    MediaDbIndexer indexer(db, nullptr);
    REQUIRE(indexer.indexDirectory(dir.path()).inserted == 4);
    REQUIRE(categoryOf(db, metadata) == "Bass/Synth Bass");
    REQUIRE(categoryOf(db, reese) == "Synth/Bass/Reese");
    REQUIRE(categoryOf(db, sub) == "Synth/Bass");
    REQUIRE(categoryOf(db, loose).empty());

    // Re-indexing one file without its root keeps the category.
    REQUIRE(indexer.indexFile(reese).updated == 1);
    REQUIRE(categoryOf(db, reese) == "Synth/Bass/Reese");

    MediaDbQuery query(db, nullptr, nullptr);
    QueryFilters filters;
    filters.kind = "preset";
    filters.category = "synth/bass";
    REQUIRE(names(query.search(std::nullopt, filters, 50)) ==
            std::set<std::string>{"Wide", "Deep"});
    REQUIRE(query.countMatching(filters) == 2);
    filters.category = "";
    REQUIRE(names(query.search(std::nullopt, filters, 50)) == std::set<std::string>{"Loose"});
    filters.category = "synth/bass";

    const auto tree = categoryTree(query.categoryCounts(filters));
    REQUIRE(tree.size() == 2);
    REQUIRE(tree[0].name == "Bass");
    REQUIRE(tree[1].name == "Synth");
    REQUIRE(tree[1].count == 2);
    REQUIRE(query.search(std::nullopt, filters, 1).front().category.rfind("Synth/Bass", 0) == 0);
}

TEST_CASE("Presets indexed before categories get one on the next scan",
          "[media_db][presets][category][migration]") {
    TempDir root;
    const auto reese = root.path() / "Devices" / "Poly Synth" / "Bass" / "Reese.mps";
    writeFile(reese, devicePreset("Poly Synth"));

    MediaDatabase db(":memory:");
    PresetDbIndexer indexer(db);
    REQUIRE(indexer.indexAll(root.path()).inserted == 1);
    db.execute("UPDATE media_file SET category = NULL");
    REQUIRE(indexer.indexAll(root.path()).skipped == 1);

    migrateMediaDatabase(db.handle(), 12);
    REQUIRE(indexer.indexAll(root.path()).updated == 1);
    REQUIRE(categoryOf(db, reese) == "Bass");
}

TEST_CASE("A category that names a role shows its icon", "[media_db][presets][category][roles]") {
    using magda::TrackRole;
    using magda::trackRoleForCategory;
    REQUIRE(trackRoleForCategory("Pads") == TrackRole::Pad);
    REQUIRE(trackRoleForCategory("Hi Hat") == TrackRole::HiHat);
    REQUIRE(trackRoleForCategory("Bass") == TrackRole::ElectricBass);
    REQUIRE(trackRoleForCategory("Synth Lead") == TrackRole::Lead);
    REQUIRE(trackRoleForCategory("Reese") == TrackRole::Reese);
    REQUIRE(trackRoleForCategory("Backing Vocals") == TrackRole::BackingVocals);
    REQUIRE_FALSE(trackRoleForCategory("Factory").has_value());
    REQUIRE_FALSE(trackRoleForCategory("None").has_value());
}

TEST_CASE("A device's presets step within their category, wrapping", "[presets][category]") {
    TempDir dir;
    writeFile(dir.path() / "Bass" / "Reese.mps", "{}");
    writeFile(dir.path() / "Bass" / "Sub.mps", "{}");
    writeFile(dir.path() / "Init.mps", "{}");
    writeFile(dir.path() / "Wobble.mps", R"({"tags":["bass"]})");

    magda::PluginPresetScanner::Entry growl{
        "Growl", juce::File("/presets/Bass/Growl.fxp"), false, {}};
    magda::PluginPresetScanner::Entry saw{"Saw", juce::File("/presets/Leads/Saw.fxp"), false, {}};
    magda::PluginPresetScanner::Entry leadGrowl{
        "Growl", juce::File("/presets/Leads/Growl.fxp"), false, {}};
    magda::PluginPresetScanner::Entry bass{"bass", {}, true, {growl}};
    magda::PluginPresetScanner::Entry leads{"Leads", {}, true, {saw, leadGrowl}};

    const auto presets =
        magda::devicePresetEntries({juce::File(juce::String(dir.path().string()))}, {bass, leads});
    std::vector<std::string> order;
    for (const auto& preset : presets)
        order.push_back(preset.name.toStdString());
    REQUIRE(order ==
            std::vector<std::string>{"Growl", "Reese", "Sub", "Wobble", "Growl", "Saw", "Init"});
    REQUIRE(presets[1].magdaPath == "Bass/Reese");
    REQUIRE(presets[3].category == "Bass");
    // Two Growls: the folders say which one is loaded.
    REQUIRE(magda::findDevicePreset(presets, "Leads/Growl") == 4u);
    REQUIRE(magda::findDevicePreset(presets, "bass/Growl") == 0u);

    const auto reese = magda::findDevicePreset(presets, "Bass/Reese");
    REQUIRE(reese == 1u);
    REQUIRE(magda::steppedDevicePreset(presets, reese, 1) == 2u);
    REQUIRE(magda::steppedDevicePreset(presets, 3u, 1) == 0u);
    REQUIRE(magda::steppedDevicePreset(presets, 0u, -1) == 3u);
    REQUIRE(magda::steppedDevicePreset(presets, magda::findDevicePreset(presets, "Saw"), 1) == 4u);
    REQUIRE(magda::steppedDevicePreset(presets, std::nullopt, -1) == 6u);
    REQUIRE_FALSE(magda::steppedDevicePreset({}, std::nullopt, 1).has_value());
}

TEST_CASE("A device's presets join the user's and the factory's, each path once",
          "[presets][category][factory]") {
    TempDir user;
    TempDir factory;
    writeFile(user.path() / "Bass" / "Reese.mps", "{}");
    writeFile(factory.path() / "Bass" / "Reese.mps", "{}");
    writeFile(factory.path() / "Bass" / "Sub.mps", "{}");

    const auto presets =
        magda::devicePresetEntries({juce::File(juce::String(user.path().string())),
                                    juce::File(juce::String(factory.path().string()))},
                                   {});
    std::vector<std::string> paths;
    for (const auto& preset : presets)
        paths.push_back(preset.magdaPath.toStdString());
    REQUIRE(paths == std::vector<std::string>{"Bass/Reese", "Bass/Sub"});
}
