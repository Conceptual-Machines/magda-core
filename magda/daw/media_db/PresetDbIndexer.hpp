// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// PresetDbIndexer — walks MAGDA's on-disk presets folder and mirrors
// each .mps file into the media DB as a kind='preset' row. Used both
// for the "Index presets" Preferences action (indexAll) and for
// per-save hooks in PresetManager (upsertOne / removeOne).
//
// No audio decoding, no CLAP, no embeddings. Presets are small JSON
// files; the indexer writes path/mtime/size, the devices the preset loads
// (media_preset_device, #3467) and an FTS row of the path and device names.

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace magda::media {

class MediaDatabase;

/** @brief A device a preset loads, as the media library stores it. */
struct PresetDevice {
    std::string name;
    /// "MAGDA" for a built-in device, else the plug-in format ("VST3", "AU", "LV2", ...).
    std::string format;
    /// "instrument" or "effect"; empty when the file does not say.
    std::string role;

    bool operator==(const PresetDevice&) const = default;
};

/**
 * @brief The devices an .mps file loads: the one device of a device preset, or every device
 * inside a rack or chain preset, each once.
 */
std::vector<PresetDevice> readPresetDevices(const std::string& text);

/** @brief The tags an .mps file carries; none for a file without them. */
std::vector<std::string> readPresetTags(const std::string& text);

class PresetDbIndexer {
  public:
    struct Stats {
        int inserted = 0;
        int updated = 0;
        int skipped = 0;
        int failed = 0;
        int removed = 0;

        Stats& operator+=(const Stats& other);
    };

    explicit PresetDbIndexer(MediaDatabase& db);

    // Walk `presetsRoot/{Chains,Racks,Devices}` and upsert every .mps
    // file into media_file. Existing rows whose (mtime_ns, size_bytes)
    // already match the on-disk file are skipped; rows under the root whose
    // file is gone are removed.
    Stats indexAll(const std::filesystem::path& presetsRoot);

    /** @brief Remove every .mps row under @p root; returns how many went. */
    int removeUnder(const std::filesystem::path& root);

    // Upsert a single .mps file. The preset_kind is derived from the
    // path's first segment under `presetsRoot` (Chains/Racks/Devices),
    // so this only needs the absolute file path. Returns true if the
    // row was written or skipped-unchanged, false on I/O / SQL error.
    bool upsertOne(const std::filesystem::path& presetsRoot, const std::filesystem::path& path);

    // Remove the media_file row (and FTS entry) for the given path.
    // No-op if no such row exists. Returns true on success.
    bool removeOne(const std::filesystem::path& path);

  private:
    MediaDatabase& db_;
};

}  // namespace magda::media
