// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PresetDbIndexer.hpp"

#include <juce_core/juce_core.h>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../core/DeviceInfo.hpp"
#include "MediaDatabase.hpp"
#include "PathRules.hpp"
#include "PresetCategory.hpp"

namespace magda::media {

namespace {

constexpr const char* kPresetExtension = ".mps";

// Derive preset_kind from the first folder segment under presetsRoot.
// Returns empty string when the path doesn't sit under a recognized
// preset subtree, which the caller treats as "skip".
std::string presetKindFromPath(const std::filesystem::path& presetsRoot,
                               const std::filesystem::path& file) {
    std::error_code ec;
    const auto rel = std::filesystem::relative(file, presetsRoot, ec);
    if (ec || rel.empty()) {
        return {};
    }
    const auto first = rel.begin();
    if (first == rel.end()) {
        return {};
    }
    const auto seg = first->string();
    if (seg == "Chains") {
        return "chain";
    }
    if (seg == "Racks") {
        return "rack";
    }
    if (seg == "Devices") {
        return "device";
    }
    if (seg == "Curves") {
        return "curve";
    }
    return {};
}

std::string formatName(const juce::var& format) {
    if (!format.isInt() && !format.isInt64() && !format.isDouble())
        return {};
    switch (static_cast<PluginFormat>(static_cast<int>(format))) {
        case PluginFormat::VST3:
            return "VST3";
        case PluginFormat::AU:
            return "AU";
        case PluginFormat::LV2:
            return "LV2";
        case PluginFormat::Internal:
            return "MAGDA";
    }
    return {};
}

std::string roleOf(const juce::DynamicObject& device) {
    const bool instrument = static_cast<bool>(device.getProperty("isInstrument")) ||
                            static_cast<int>(device.getProperty("deviceType")) ==
                                static_cast<int>(DeviceType::Instrument);
    return instrument ? "instrument" : "effect";
}

/// A serialized DeviceInfo, the one object that carries a pluginId.
std::optional<PresetDevice> deviceFrom(const juce::var& value) {
    const auto* object = value.getDynamicObject();
    if (object == nullptr || !object->hasProperty("pluginId"))
        return std::nullopt;
    auto name = object->getProperty("name").toString().trim();
    if (name.isEmpty())
        name = object->getProperty("pluginId").toString().trim();
    if (name.isEmpty())
        return std::nullopt;
    return PresetDevice{name.toStdString(), formatName(object->getProperty("format")),
                        roleOf(*object)};
}

void addOnce(std::vector<PresetDevice>& out, PresetDevice device) {
    if (std::find(out.begin(), out.end(), device) == out.end())
        out.push_back(std::move(device));
}

// A chain preset carries its devices twice ("elements" and "track"), so addOnce dedupes.
void collectDevices(const juce::var& value, std::vector<PresetDevice>& out) {
    if (const auto* array = value.getArray()) {
        for (const auto& item : *array)
            collectDevices(item, out);
        return;
    }
    const auto* object = value.getDynamicObject();
    if (object == nullptr)
        return;
    if (auto device = deviceFrom(value))
        addOnce(out, std::move(*device));
    for (const auto& property : object->getProperties())
        collectDevices(property.value, out);
}

// A magda.preset document (docs/preset.md); host.magda.device is MAGDA's own DeviceInfo record.
PresetDevice envelopeDevice(const juce::var& root) {
    const auto device = root["device"];
    const auto saved = root["host"]["magda"]["device"];
    PresetDevice out;
    if (auto record = deviceFrom(saved))
        out = std::move(*record);
    else
        out.name = root["deviceType"].toString().toStdString();
    out.format = device["kind"].toString() == "magda" ? std::string("MAGDA")
                                                      : device["format"].toString().toStdString();
    return out;
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeDevices(sqlite3* db, std::int64_t fileId, const std::vector<PresetDevice>& devices) {
    sqlite3_stmt* del = nullptr;
    sqlite3_prepare_v2(db, "DELETE FROM media_preset_device WHERE file_id = ?", -1, &del, nullptr);
    sqlite3_bind_int64(del, 1, fileId);
    sqlite3_step(del);
    sqlite3_finalize(del);

    sqlite3_stmt* ins = nullptr;
    sqlite3_prepare_v2(db,
                       "INSERT INTO media_preset_device (file_id, name, format, role) "
                       "VALUES (?, ?, ?, ?)",
                       -1, &ins, nullptr);
    for (const auto& device : devices) {
        sqlite3_bind_int64(ins, 1, fileId);
        sqlite3_bind_text(ins, 2, device.name.c_str(), -1, SQLITE_TRANSIENT);
        if (device.format.empty())
            sqlite3_bind_null(ins, 3);
        else
            sqlite3_bind_text(ins, 3, device.format.c_str(), -1, SQLITE_TRANSIENT);
        if (device.role.empty())
            sqlite3_bind_null(ins, 4);
        else
            sqlite3_bind_text(ins, 4, device.role.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(ins);
        sqlite3_reset(ins);
    }
    sqlite3_finalize(ins);
}

struct FileMeta {
    std::int64_t sizeBytes = 0;
    std::int64_t mtimeNs = 0;
};

std::optional<FileMeta> statFile(const std::filesystem::path& path) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto fileTime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return std::nullopt;
    }
    // Only relative changes matter for skip-if-unchanged checks, so use the
    // file clock's own epoch directly. This avoids the non-portable
    // file_clock -> system_clock conversion (MSVC's file clock has no to_sys).
    FileMeta m;
    m.sizeBytes = static_cast<std::int64_t>(sz);
    m.mtimeNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(fileTime.time_since_epoch()).count();
    return m;
}

struct ExistingRow {
    std::int64_t id = -1;
    std::int64_t mtimeNs = 0;
    std::int64_t sizeBytes = 0;
};

std::optional<ExistingRow> lookupExisting(sqlite3* db, const std::string& path) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT id, mtime_ns, size_bytes FROM media_file WHERE path = ?", -1,
                           &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);
    std::optional<ExistingRow> out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        ExistingRow r;
        r.id = sqlite3_column_int64(stmt, 0);
        r.mtimeNs = sqlite3_column_int64(stmt, 1);
        r.sizeBytes = sqlite3_column_int64(stmt, 2);
        out = r;
    }
    sqlite3_finalize(stmt);
    return out;
}

// Same tokenisation MediaDbIndexer uses for path_text — lowercase, replace
// common separators with spaces. Gives FTS5's unicode61 tokenizer clean
// tokens to index.
std::string buildPathText(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        const bool isSep = c == '_' || c == '/' || c == '\\' || c == '-' || c == '.' || c == ',' ||
                           c == '(' || c == ')';
        out += isSep ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// Device names join the path so a search for a device finds the racks and chains using it.
std::string buildSearchText(const std::filesystem::path& path,
                            const std::vector<PresetDevice>& devices) {
    std::string out = buildPathText(path.string());
    for (const auto& device : devices)
        out += ' ' + buildPathText(device.name);
    return out;
}

bool deleteFts(sqlite3* db, std::int64_t fileId) {
    sqlite3_stmt* del = nullptr;
    if (sqlite3_prepare_v2(db, "DELETE FROM media_fts WHERE rowid = ?", -1, &del, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_int64(del, 1, fileId);
    const int rc = sqlite3_step(del);
    sqlite3_finalize(del);
    return rc == SQLITE_DONE;
}

bool upsertFts(sqlite3* db, std::int64_t fileId, const std::string& pathText) {
    if (!deleteFts(db, fileId))
        return false;

    sqlite3_stmt* ins = nullptr;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO media_fts (rowid, path_text, tag_text) VALUES (?, ?, ?)",
                           -1, &ins, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(ins, 1, fileId);
    sqlite3_bind_text(ins, 2, pathText.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, 3, "", -1, SQLITE_STATIC);
    const int rc = sqlite3_step(ins);
    sqlite3_finalize(ins);
    return rc == SQLITE_DONE;
}

// Insert or update a preset row. Returns the row id, or -1 on failure.
std::int64_t upsertPresetRow(sqlite3* db, const std::filesystem::path& path,
                             const std::string& presetKind, const std::string& category,
                             const FileMeta& meta) {
    static constexpr const char* kSql = R"SQL(
        INSERT INTO media_file (
            path, kind, format, size_bytes, mtime_ns, indexed_at,
            display_name, preset_kind, category
        ) VALUES (
            :path, 'preset', 'mps', :size, :mtime, :indexed,
            :display_name, :preset_kind, :category
        )
        ON CONFLICT(path) DO UPDATE SET
            kind = excluded.kind,
            format = excluded.format,
            size_bytes = excluded.size_bytes,
            mtime_ns = excluded.mtime_ns,
            indexed_at = excluded.indexed_at,
            display_name = excluded.display_name,
            preset_kind = excluded.preset_kind,
            category = excluded.category
        RETURNING id
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, kSql, -1, &stmt, nullptr) != SQLITE_OK) {
        return -1;
    }
    const std::string pathStr = path.string();
    const std::string displayName = path.stem().string();
    const auto now = static_cast<std::int64_t>(std::time(nullptr));

    auto p = [&](const char* name) { return sqlite3_bind_parameter_index(stmt, name); };

    sqlite3_bind_text(stmt, p(":path"), pathStr.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, p(":size"), meta.sizeBytes);
    sqlite3_bind_int64(stmt, p(":mtime"), meta.mtimeNs);
    sqlite3_bind_int64(stmt, p(":indexed"), now);
    sqlite3_bind_text(stmt, p(":display_name"), displayName.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, p(":preset_kind"), presetKind.c_str(), -1, SQLITE_TRANSIENT);
    if (category.empty())
        sqlite3_bind_null(stmt, p(":category"));
    else
        sqlite3_bind_text(stmt, p(":category"), category.c_str(), -1, SQLITE_TRANSIENT);

    std::int64_t id = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        id = sqlite3_column_int64(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return id;
}

// Folders under Chains/, Racks/ or Devices/<device>/.
std::vector<std::string> categoryFolders(const std::filesystem::path& presetsRoot,
                                         const std::filesystem::path& path,
                                         const std::string& presetKind) {
    std::error_code ec;
    const auto rel = std::filesystem::relative(path.parent_path(), presetsRoot, ec);
    std::vector<std::string> folders;
    for (const auto& part : rel)
        if (!part.empty() && part != ".")
            folders.push_back(part.string());
    const size_t skip = presetKind == "device" ? 2 : 1;
    if (ec || folders.size() <= skip)
        return {};
    return {folders.begin() + static_cast<std::ptrdiff_t>(skip), folders.end()};
}

// Writes the row, its devices and its FTS entry. Returns false on failure.
bool writePreset(sqlite3* db, const std::filesystem::path& presetsRoot,
                 const std::filesystem::path& path, const std::string& presetKind,
                 const FileMeta& meta) {
    const auto text = readText(path);
    const auto devices = readPresetDevices(text);
    PresetCategorySources sources;
    sources.folders = categoryFolders(presetsRoot, path, presetKind);
    for (const auto& device : devices)
        sources.deviceNames.push_back(device.name);
    sources.tags = readPresetTags(text);
    const auto id = upsertPresetRow(db, path, presetKind, presetCategory(sources), meta);
    if (id < 0)
        return false;
    writeDevices(db, id, devices);
    return upsertFts(db, id, buildSearchText(path, devices));
}

}  // namespace

std::vector<PresetDevice> readPresetDevices(const std::string& text) {
    const auto root =
        juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())));
    if (!root.isObject())
        return {};
    if (root["format"].toString() == "magda.preset") {
        auto device = envelopeDevice(root);
        if (device.name.empty())
            return {};
        return {std::move(device)};
    }
    const auto payload = root["payload"];
    if (root["kind"].toString() == "device") {
        if (auto device = deviceFrom(payload))
            return {std::move(*device)};
        return {};
    }
    std::vector<PresetDevice> out;
    collectDevices(payload, out);
    return out;
}

std::vector<std::string> readPresetTags(const std::string& text) {
    const auto root =
        juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())));
    std::vector<std::string> tags;
    if (const auto* array = root["tags"].getArray())
        for (const auto& tag : *array)
            tags.push_back(tag.toString().toStdString());
    return tags;
}

namespace {

// Drops a row and its FTS entry. The FTS5 table is contentless and doesn't follow FKs, so the
// media_file CASCADE doesn't reach it.
bool deleteRow(sqlite3* db, std::int64_t id) {
    if (!deleteFts(db, id))
        return false;

    sqlite3_stmt* delRow = nullptr;
    sqlite3_prepare_v2(db, "DELETE FROM media_file WHERE id = ?", -1, &delRow, nullptr);
    sqlite3_bind_int64(delRow, 1, id);
    const int rc = sqlite3_step(delRow);
    sqlite3_finalize(delRow);
    return rc == SQLITE_DONE;
}

// The .mps rows whose path lies under @p root.
std::vector<std::pair<std::int64_t, std::filesystem::path>> rowsUnder(
    sqlite3* db, const std::filesystem::path& root) {
    const auto prefix = (libraryPath(root) / "").string();
    std::vector<std::pair<std::int64_t, std::filesystem::path>> rows;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            db, "SELECT id, path FROM media_file WHERE kind = 'preset' AND format = 'mps'", -1,
            &stmt, nullptr) != SQLITE_OK)
        return rows;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        if (text != nullptr && std::string_view(text).starts_with(prefix))
            rows.emplace_back(sqlite3_column_int64(stmt, 0), std::filesystem::path(text));
    }
    sqlite3_finalize(stmt);
    return rows;
}

}  // namespace

PresetDbIndexer::Stats& PresetDbIndexer::Stats::operator+=(const Stats& other) {
    inserted += other.inserted;
    updated += other.updated;
    skipped += other.skipped;
    failed += other.failed;
    removed += other.removed;
    return *this;
}

PresetDbIndexer::PresetDbIndexer(MediaDatabase& db) : db_(db) {}

PresetDbIndexer::Stats PresetDbIndexer::indexAll(const std::filesystem::path& presetsRoot) {
    Stats stats;
    std::error_code ec;
    if (!std::filesystem::is_directory(presetsRoot, ec)) {
        return stats;
    }

    // One transaction around the whole scan so a partial run doesn't
    // leave the DB in a half-written state, matching MediaDbIndexer.
    MediaDatabase::Transaction tx(db_);
    sqlite3* handle = db_.handle();

    // Only a file confirmed gone loses its row; one that can't be read keeps it.
    for (const auto& [id, path] : rowsUnder(handle, presetsRoot)) {
        std::error_code existsError;
        if (std::filesystem::exists(path, existsError) || existsError)
            continue;
        MediaDatabase::Transaction one(db_);
        if (deleteRow(handle, id)) {
            one.commit();
            ++stats.removed;
        }
    }

    for (const auto& subdir : {"Chains", "Racks", "Devices"}) {
        const auto root = presetsRoot / subdir;
        if (!std::filesystem::is_directory(root, ec)) {
            continue;
        }
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 root, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (!entry.is_regular_file(ec)) {
                continue;
            }
            if (entry.path().extension() != kPresetExtension) {
                continue;
            }

            const auto path = libraryPath(entry.path());
            const auto meta = statFile(path);
            if (!meta) {
                ++stats.failed;
                continue;
            }
            const auto presetKind = presetKindFromPath(presetsRoot, path);
            if (presetKind.empty()) {
                continue;  // outside the recognized subtree
            }

            const std::string pathStr = path.string();
            const auto existing = lookupExisting(handle, pathStr);
            const bool unchanged = existing && existing->mtimeNs == meta->mtimeNs &&
                                   existing->sizeBytes == meta->sizeBytes;
            if (unchanged) {
                ++stats.skipped;
                continue;
            }

            // A preset that fails leaves none of its rows half written.
            MediaDatabase::Transaction one(db_);
            if (!writePreset(handle, presetsRoot, path, presetKind, *meta)) {
                ++stats.failed;
                continue;
            }
            one.commit();
            if (existing) {
                ++stats.updated;
            } else {
                ++stats.inserted;
            }
        }
    }

    tx.commit();
    return stats;
}

bool PresetDbIndexer::upsertOne(const std::filesystem::path& presetsRoot,
                                const std::filesystem::path& presetPath) {
    const auto path = libraryPath(presetPath);
    const auto meta = statFile(path);
    if (!meta) {
        return false;
    }
    const auto presetKind = presetKindFromPath(presetsRoot, path);
    if (presetKind.empty()) {
        return false;
    }

    MediaDatabase::Transaction tx(db_);
    sqlite3* handle = db_.handle();
    if (!writePreset(handle, presetsRoot, path, presetKind, *meta)) {
        return false;
    }
    tx.commit();
    return true;
}

bool PresetDbIndexer::removeOne(const std::filesystem::path& path) {
    sqlite3* handle = db_.handle();
    const std::string pathStr = libraryPath(path).string();

    // Look up id so we can drop the FTS row too — the FTS5 table is
    // contentless and doesn't follow FKs, so the media_file CASCADE
    // doesn't help here.
    sqlite3_stmt* sel = nullptr;
    if (sqlite3_prepare_v2(handle, "SELECT id FROM media_file WHERE path = ?", -1, &sel, nullptr) !=
        SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(sel, 1, pathStr.c_str(), -1, SQLITE_TRANSIENT);
    std::int64_t id = -1;
    if (sqlite3_step(sel) == SQLITE_ROW) {
        id = sqlite3_column_int64(sel, 0);
    }
    sqlite3_finalize(sel);
    if (id < 0) {
        return true;  // already absent
    }

    MediaDatabase::Transaction tx(db_);
    if (!deleteRow(handle, id)) {
        return false;
    }
    tx.commit();
    return true;
}

int PresetDbIndexer::removeUnder(const std::filesystem::path& root) {
    MediaDatabase::Transaction tx(db_);
    int removed = 0;
    for (const auto& row : rowsUnder(db_.handle(), root)) {
        MediaDatabase::Transaction one(db_);
        if (deleteRow(db_.handle(), row.first)) {
            one.commit();
            ++removed;
        }
    }
    tx.commit();
    return removed;
}

}  // namespace magda::media
