// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PresetManager.hpp"

#include <juce_cryptography/juce_cryptography.h>

#include <filesystem>

#include "../audio/plugins/DeviceStateHydration.hpp"
#include "../media_db/MediaDbContext.hpp"
#include "../media_db/PresetDbIndexer.hpp"
#include "../project/serialization/ProjectSerializer.hpp"
#include "AppPaths.hpp"
#include "AutomationInfo.hpp"
#include "DeviceParamMigrations.hpp"
#include "DevicePresetEnvelope.hpp"
#include "LegacyDeviceAliases.hpp"
#include "version.hpp"

namespace magda {

namespace {
constexpr const char* kPresetExtension = ".mps";
constexpr const char* kKindChain = "chain";
constexpr const char* kKindRack = "rack";
constexpr const char* kKindDevice = "device";
constexpr const char* kKindCurve = "curve";

// Mirror a freshly-written preset file into the media DB. Best-effort —
// failures are logged but don't fail the save, since the on-disk file
// is the source of truth and the user can always re-run "Index presets"
// from Preferences to recover.
void mirrorToMediaDb(const juce::File& presetsRoot, const juce::File& presetFile) {
    auto& ctx = magda::media::MediaDbContext::getInstance();
    if (!ctx.ensureInitialized()) {
        return;
    }
    magda::media::PresetDbIndexer indexer(ctx.db());
    if (indexer.upsertOne(std::filesystem::path(presetsRoot.getFullPathName().toStdString()),
                          std::filesystem::path(presetFile.getFullPathName().toStdString()))) {
        ctx.bumpMediaRevision();
    }
}

void mirrorDeleteToMediaDb(const juce::File& presetFile) {
    auto& ctx = magda::media::MediaDbContext::getInstance();
    if (!ctx.ensureInitialized()) {
        return;
    }
    magda::media::PresetDbIndexer indexer(ctx.db());
    if (indexer.removeOne(std::filesystem::path(presetFile.getFullPathName().toStdString()))) {
        ctx.bumpMediaRevision();
    }
}

// The factory preset at a user preset's path. A user preset at the same path wins.
juce::File factoryTwin(const juce::File& userFile) {
    return magda::paths::factoryPresetsDir().getChildFile(
        userFile.getRelativePathFrom(magda::paths::presetsDir()));
}

juce::File resolvePresetFile(const juce::File& userFile) {
    if (userFile.existsAsFile())
        return userFile;
    if (auto factory = factoryTwin(userFile); factory.existsAsFile())
        return factory;
    return userFile;
}

bool isFactoryOnly(const juce::File& userFile) {
    return !userFile.existsAsFile() && factoryTwin(userFile).existsAsFile();
}

// Delete the on-disk preset file and its media DB row. Returns false
// when the file is missing or the OS delete fails.
bool deletePresetFile(const juce::File& target, juce::String& outError) {
    if (isFactoryOnly(target)) {
        outError = "Factory presets can't be deleted.";
        return false;
    }
    if (!target.existsAsFile()) {
        outError = "Preset file not found: " + target.getFullPathName();
        return false;
    }
    if (!target.deleteFile()) {
        outError = "Failed to delete preset file: " + target.getFullPathName();
        return false;
    }
    mirrorDeleteToMediaDb(target);
    return true;
}

// Move the on-disk preset file and update the media DB. Refuses to
// overwrite an existing destination so a typo in the new name doesn't
// silently clobber another preset.
bool renamePresetFile(const juce::File& presetsRoot, const juce::File& source,
                      const juce::File& dest, juce::String& outError) {
    if (isFactoryOnly(source)) {
        outError = "Factory presets can't be renamed.";
        return false;
    }
    if (!source.existsAsFile()) {
        outError = "Preset file not found: " + source.getFullPathName();
        return false;
    }
    if (dest.existsAsFile()) {
        outError = "Destination preset already exists: " + dest.getFullPathName();
        return false;
    }
    dest.getParentDirectory().createDirectory();
    if (!source.moveFileTo(dest)) {
        outError = "Failed to rename preset: " + source.getFullPathName() + " -> " +
                   dest.getFullPathName();
        return false;
    }
    mirrorDeleteToMediaDb(source);
    mirrorToMediaDb(presetsRoot, dest);
    return true;
}

// Sanitize a user-supplied preset name into something filesystem-safe.
juce::String sanitizeName(const juce::String& name) {
    auto sanitized = juce::File::createLegalFileName(name.trim());
    if (sanitized.isEmpty())
        sanitized = "Untitled";
    return sanitized;
}

// Sanitize each segment of a slash-separated relative path so the user can
// nest presets in subfolders ("Bass/Reese 808" → "Bass/Reese 808.mps").
juce::String sanitizeRelativePath(const juce::String& relativePath) {
    juce::StringArray parts;
    parts.addTokens(relativePath, "/", "");
    juce::StringArray cleaned;
    for (const auto& part : parts) {
        auto trimmed = part.trim();
        // A name never climbs out of its folder.
        if (trimmed.isEmpty() || trimmed == "." || trimmed == "..")
            continue;
        cleaned.add(juce::File::createLegalFileName(trimmed));
    }
    if (cleaned.isEmpty())
        cleaned.add("Untitled");
    return cleaned.joinIntoString("/");
}

// Walk preset directory trees together, appending forward-slash relative paths
// (no extension) for every .mps file, each path once. Directories first then
// files, alphabetical within each, so the menu order is predictable.
void collectPresetsRecursive(const juce::Array<juce::File>& roots, const juce::String& prefix,
                             juce::StringArray& out) {
    const bool ignoreCase = !juce::File::areFileNamesCaseSensitive();
    juce::StringArray subdirs, files;
    for (const auto& root : roots) {
        if (!root.isDirectory())
            continue;
        for (const auto& sub : root.findChildFiles(juce::File::findDirectories, false))
            subdirs.addIfNotAlreadyThere(sub.getFileName(), ignoreCase);
        for (const auto& f : root.findChildFiles(juce::File::findFiles, false, "*.mps"))
            files.addIfNotAlreadyThere(f.getFileNameWithoutExtension(), ignoreCase);
    }
    subdirs.sort(ignoreCase);
    files.sort(ignoreCase);
    for (const auto& sub : subdirs) {
        juce::Array<juce::File> children;
        for (const auto& root : roots)
            children.add(root.getChildFile(sub));
        collectPresetsRecursive(children, prefix + sub + "/", out);
    }
    for (const auto& f : files)
        out.add(prefix + f);
}

// The user's presets under @p userDir and the factory presets at the same place.
juce::StringArray listPresets(const juce::File& userDir) {
    juce::StringArray out;
    collectPresetsRecursive({userDir, factoryTwin(userDir)}, "", out);
    return out;
}

// Read the persisted opaque id, or derive one for a legacy envelope.
juce::String idFromPresetFile(const juce::File& file) {
    if (!file.existsAsFile())
        return {};

    if (const auto root = juce::JSON::parse(file.loadFileAsString()); root.isObject()) {
        const auto id = root.getDynamicObject()->getProperty("id").toString().trim();
        if (id.isNotEmpty())
            return id;
    }

    // Released presets predate ids. A digest gives those files a deterministic,
    // opaque address without writing into the user's library during a read.
    if (auto stream = file.createInputStream())
        return juce::SHA256(*stream).toHexString();
    return {};
}

bool writePresetText(const juce::File& target, const juce::String& text, juce::String& outError) {
    target.getParentDirectory().createDirectory();
    if (!target.replaceWithText(text)) {
        outError = "Failed to write preset file: " + target.getFullPathName();
        return false;
    }
    return true;
}

// Wrap payload in the standard envelope and write pretty JSON.
bool writePresetFile(const juce::File& target, const juce::String& kind, const juce::var& payload,
                     juce::String& outError) {
    auto* envelope = new juce::DynamicObject();
    envelope->setProperty("magdaVersion", juce::String(MAGDA_VERSION));
    envelope->setProperty("kind", kind);
    // Overwriting and renaming retain identity. A newly-created preset gets a
    // UUID which never needs to expose or encode its filesystem path.
    auto id = idFromPresetFile(target);
    if (id.isEmpty())
        id = juce::Uuid().toString();
    envelope->setProperty("id", id);
    envelope->setProperty("payload", payload);

    juce::var root(envelope);
    return writePresetText(target, juce::JSON::toString(root, /*allOnOneLine*/ false), outError);
}

// Parse a preset file, validate the envelope, and return the payload. The
// envelope's magdaVersion travels out so a load can resolve the domain of a
// pre-#2317 parameter record by the build that wrote it.
bool readPresetFile(const juce::File& source, const juce::String& expectedKind,
                    juce::var& outPayload, juce::String& outError,
                    juce::String* outVersion = nullptr) {
    if (!source.existsAsFile()) {
        outError = "Preset file not found: " + source.getFullPathName();
        return false;
    }

    auto text = source.loadFileAsString();
    auto root = juce::JSON::parse(text);
    if (!root.isObject()) {
        outError = "Preset file is not a JSON object: " + source.getFullPathName();
        return false;
    }

    auto* obj = root.getDynamicObject();
    auto kind = obj->getProperty("kind").toString();
    if (kind != expectedKind) {
        outError = "Preset kind mismatch (expected '" + expectedKind + "', got '" + kind + "')";
        return false;
    }

    outPayload = obj->getProperty("payload");
    if (outVersion != nullptr)
        *outVersion = obj->getProperty("magdaVersion").toString();
    return true;
}

}  // namespace

PresetManager& PresetManager::getInstance() {
    static PresetManager instance;
    return instance;
}

PresetManager::PresetManager() {
    // Ensure preset directories exist
    ensureDirectoryExists(getChainsDirectory());
    ensureDirectoryExists(getRacksDirectory());
    ensureDirectoryExists(getDevicesDirectory());
    ensureDirectoryExists(getCurvesDirectory());
}

// ============================================================================
// Preset Directories
// ============================================================================

juce::File PresetManager::getPresetsDirectory() {
    return magda::paths::presetsDir();
}

juce::File PresetManager::getChainsDirectory() const {
    return getPresetsDirectory().getChildFile("Chains");
}

juce::File PresetManager::getRacksDirectory() const {
    return getPresetsDirectory().getChildFile("Racks");
}

juce::File PresetManager::getDevicesDirectory() const {
    return getPresetsDirectory().getChildFile("Devices");
}

juce::File PresetManager::getCurvesDirectory() const {
    return getPresetsDirectory().getChildFile("Curves");
}

// ============================================================================
// Chain Presets
// ============================================================================

bool PresetManager::saveChainPreset(const std::vector<ChainElement>& chainElements,
                                    const juce::String& presetName) {
    juce::Array<juce::var> elementsArray;
    for (const auto& element : chainElements)
        elementsArray.add(ProjectSerializer::serializeChainElement(element));

    auto* payload = new juce::DynamicObject();
    payload->setProperty("elements", juce::var(elementsArray));

    auto target =
        getChainsDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    if (!writePresetFile(target, kKindChain, juce::var(payload), lastError_)) {
        return false;
    }
    mirrorToMediaDb(getPresetsDirectory(), target);
    return true;
}

bool PresetManager::saveChainPreset(const TrackInfo& track, const juce::String& presetName) {
    juce::Array<juce::var> elementsArray;
    for (const auto& element : track.chain.fxChainElements)
        elementsArray.add(ProjectSerializer::serializeChainElement(element));

    auto* payload = new juce::DynamicObject();
    // Keep the legacy fragment alongside the richer snapshot so older MAGDA
    // versions can still apply the main chain from a newly-saved preset.
    payload->setProperty("elements", juce::var(elementsArray));
    payload->setProperty("track", ProjectSerializer::serializeTrackInfo(track));

    auto target =
        getChainsDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    if (!writePresetFile(target, kKindChain, juce::var(payload), lastError_))
        return false;
    mirrorToMediaDb(getPresetsDirectory(), target);
    return true;
}

bool PresetManager::loadChainPreset(const juce::String& presetName,
                                    std::vector<ChainElement>& outChainElements) {
    return loadChainPresetFile(resolvePresetFile(getChainsDirectory().getChildFile(
                                   sanitizeRelativePath(presetName) + kPresetExtension)),
                               outChainElements);
}

bool PresetManager::loadChainPresetFile(const juce::File& source,
                                        std::vector<ChainElement>& outChainElements) {
    juce::var payload;
    juce::String savedVersion;
    if (!readPresetFile(source, kKindChain, payload, lastError_, &savedVersion))
        return false;

    if (!payload.isObject()) {
        lastError_ = "Chain preset payload is not an object";
        return false;
    }
    auto elementsVar = payload.getDynamicObject()->getProperty("elements");
    if (!elementsVar.isArray()) {
        lastError_ = "Chain preset 'elements' is not an array";
        return false;
    }

    outChainElements.clear();
    for (const auto& elementVar : *elementsVar.getArray()) {
        ChainElement element;
        if (!ProjectSerializer::deserializeChainElement(elementVar, element)) {
            lastError_ =
                "Failed to deserialize chain element: " + ProjectSerializer::getLastError();
            outChainElements.clear();
            return false;
        }
        outChainElements.push_back(std::move(element));
    }
    legacy_devices::migrateRetiredDevicesInChain(outChainElements);

    // A preset saved before #2427 carries the Chord Engine declared as a MIDI
    // producer, and a preset loader does not go through the project's staging
    // pass, so inserting one would put the old declaration back into a project
    // that had already been migrated.
    legacy_devices::normalizeChordEngineRoleInChain(outChainElements);
    device_param_migrations::migrateChainPreset(outChainElements);
    namespace hydration = daw::audio::device_state_hydration;
    hydration::hydrateChainElements(outChainElements,
                                    hydration::provenanceFromMagdaVersion(savedVersion));
    return true;
}

juce::StringArray PresetManager::getChainPresets() const {
    return listPresets(getChainsDirectory());
}

std::vector<PresetManager::TrackPresetMetadata> PresetManager::getTrackPresetMetadata() const {
    std::vector<TrackPresetMetadata> result;
    const auto relativeNames = getChainPresets();
    result.reserve(static_cast<std::size_t>(relativeNames.size()));

    for (const auto& relativeName : relativeNames) {
        const auto file = resolvePresetFile(
            getChainsDirectory().getChildFile(relativeName + juce::String(kPresetExtension)));
        const auto rawId = idFromPresetFile(file);
        if (rawId.isEmpty())
            continue;

        const auto slash = relativeName.lastIndexOfChar('/');
        result.push_back({"track-preset:" + rawId,
                          slash >= 0 ? relativeName.substring(slash + 1) : relativeName,
                          slash >= 0 ? relativeName.substring(0, slash) : juce::String()});
    }
    return result;
}

bool PresetManager::loadTrackPresetById(const juce::String& presetId, TrackPreset& outPreset) {
    const auto relativeNames = getChainPresets();
    for (const auto& relativeName : relativeNames) {
        const auto file = resolvePresetFile(
            getChainsDirectory().getChildFile(relativeName + juce::String(kPresetExtension)));
        if ("track-preset:" + idFromPresetFile(file) != presetId)
            continue;

        if (!loadTrackPresetFile(file, outPreset))
            return false;
        outPreset.track.chainPresetName = relativeName;
        return true;
    }

    lastError_ = "Track preset not found";
    return false;
}

bool PresetManager::loadTrackPresetFile(const juce::File& source, TrackPreset& outPreset) {
    juce::var payload;
    juce::String savedVersion;
    if (!readPresetFile(source, kKindChain, payload, lastError_, &savedVersion))
        return false;
    if (!payload.isObject()) {
        lastError_ = "Track preset payload is not an object";
        return false;
    }

    const auto ref = classifyPresetFile(source);
    const auto libraryName =
        ref && ref->kind == PresetRef::Kind::Chain ? ref->name : juce::String();

    auto* object = payload.getDynamicObject();
    const auto trackValue = object->getProperty("track");
    if (trackValue.isObject()) {
        TrackInfo track;
        if (!ProjectSerializer::deserializeTrackInfo(trackValue, track)) {
            lastError_ = "Failed to deserialize track preset: " + ProjectSerializer::getLastError();
            return false;
        }

        // Run the same whole-track migrations as project loading. The
        // empty automation collections are intentional: a track preset
        // carries links and devices, never project automation lanes.
        std::vector<TrackInfo> tracks;
        tracks.push_back(std::move(track));
        std::vector<AutomationLaneInfo> lanes;
        std::vector<AutomationClipInfo> clips;
        legacy_devices::migrateRetiredDevicesInProject(tracks, nullptr, lanes, clips);
        legacy_devices::normalizeChordEngineRoleInProject(tracks, nullptr);
        device_param_migrations::applyParamIndexMigrations(tracks, nullptr, lanes, clips);
        device_param_migrations::applyChoiceGrowths(tracks, nullptr, lanes, clips);
        daw::audio::device_state_hydration::hydrateStagedProject(tracks, nullptr, savedVersion);
        outPreset.track = std::move(tracks.front());
        outPreset.track.chainPresetName = libraryName;
        outPreset.hasTrackSettings = true;
        return true;
    }

    std::vector<ChainElement> elements;
    if (!loadChainPresetFile(source, elements))
        return false;
    outPreset.track = TrackInfo{};
    outPreset.track.type = TrackType::Media;
    outPreset.track.name = source.getFileNameWithoutExtension();
    // A legacy preset contains no track settings. Seed the same portable
    // routing defaults as a newly-created media track rather than leaving
    // the promoted track disconnected.
    outPreset.track.audioOutputDevice = "master";
    outPreset.track.midiInputDevice = "all";
    outPreset.track.chain.fxChainElements = std::move(elements);
    outPreset.track.chainPresetName = libraryName;
    outPreset.hasTrackSettings = false;
    return true;
}

bool PresetManager::deleteChainPreset(const juce::String& presetName) {
    auto target =
        getChainsDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    return deletePresetFile(target, lastError_);
}

bool PresetManager::renameChainPreset(const juce::String& oldName, const juce::String& newName) {
    auto source =
        getChainsDirectory().getChildFile(sanitizeRelativePath(oldName) + kPresetExtension);
    auto dest = getChainsDirectory().getChildFile(sanitizeRelativePath(newName) + kPresetExtension);
    return renamePresetFile(getPresetsDirectory(), source, dest, lastError_);
}

std::optional<PresetManager::PresetRef> PresetManager::classifyPresetFile(
    const juce::File& presetFile) const {
    if (!presetFile.hasFileExtension(kPresetExtension)) {
        return std::nullopt;
    }
    // A factory preset is addressed by the same name as a user preset at its path.
    const auto factory = magda::paths::factoryPresetsDir();
    const auto file =
        presetFile.isAChildOf(factory) && !presetFile.isAChildOf(getPresetsDirectory())
            ? getPresetsDirectory().getChildFile(presetFile.getRelativePathFrom(factory))
            : presetFile;

    // Relative path from a preset subtree, normalised to forward slashes with
    // the .mps extension stripped — the form the load APIs accept.
    auto relName = [&file](const juce::File& base) {
        auto rel = file.getRelativePathFrom(base).replaceCharacter('\\', '/');
        if (rel.endsWithIgnoreCase(kPresetExtension)) {
            rel = rel.dropLastCharacters(juce::String(kPresetExtension).length());
        }
        return rel;
    };

    if (file.isAChildOf(getChainsDirectory())) {
        return PresetRef{PresetRef::Kind::Chain, relName(getChainsDirectory()), {}};
    }
    if (file.isAChildOf(getRacksDirectory())) {
        return PresetRef{PresetRef::Kind::Rack, relName(getRacksDirectory()), {}};
    }
    if (file.isAChildOf(getDevicesDirectory())) {
        const auto rel = relName(getDevicesDirectory());
        const int slash = rel.indexOfChar('/');
        if (slash <= 0) {
            return std::nullopt;  // a device preset must live under a plugin folder
        }
        return PresetRef{PresetRef::Kind::Device, rel.substring(slash + 1),
                         rel.substring(0, slash)};
    }
    if (file.isAChildOf(getCurvesDirectory())) {
        return PresetRef{PresetRef::Kind::Curve, relName(getCurvesDirectory()), {}};
    }
    return std::nullopt;
}

std::optional<PresetManager::PresetFileContent> PresetManager::readPresetFileContent(
    const juce::File& file) {
    if (!file.hasFileExtension(kPresetExtension) || !file.existsAsFile())
        return std::nullopt;

    using Kind = PresetRef::Kind;
    const auto root = juce::JSON::parse(file.loadFileAsString());
    if (root["format"].toString() == "magda.preset") {
        const auto saved = root["host"]["magda"]["device"];
        return PresetFileContent{Kind::Device, saved.isObject() ? saved["pluginId"].toString()
                                                                : root["deviceType"].toString()};
    }

    const auto kind = root["kind"].toString();
    if (kind == kKindDevice)
        return PresetFileContent{Kind::Device, root["payload"]["pluginId"].toString()};
    if (kind == kKindChain)
        return PresetFileContent{Kind::Chain, {}};
    if (kind == kKindRack)
        return PresetFileContent{Kind::Rack, {}};
    if (kind == kKindCurve)
        return PresetFileContent{Kind::Curve, {}};
    return std::nullopt;
}

// ============================================================================
// Rack Presets
// ============================================================================

bool PresetManager::saveRackPreset(const RackInfo& rack, const juce::String& presetName) {
    auto payload = ProjectSerializer::serializeRackInfo(rack);
    // sanitizeRelativePath lets forward slashes in `presetName` nest the
    // preset under subdirectories (e.g. "Drums/808 Stack").
    auto target =
        getRacksDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    if (!writePresetFile(target, kKindRack, payload, lastError_)) {
        return false;
    }
    mirrorToMediaDb(getPresetsDirectory(), target);
    notifyRackPresetsChanged();
    return true;
}

bool PresetManager::loadRackPreset(const juce::String& presetName, RackInfo& outRack) {
    const auto source = resolvePresetFile(
        getRacksDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension));
    if (!loadRackPresetFile(source, outRack))
        return false;
    outRack.presetName = presetName;
    return true;
}

bool PresetManager::loadRackPresetFile(const juce::File& source, RackInfo& outRack) {
    juce::var payload;
    juce::String savedVersion;
    if (!readPresetFile(source, kKindRack, payload, lastError_, &savedVersion))
        return false;

    if (!ProjectSerializer::deserializeRackInfo(payload, outRack)) {
        lastError_ = "Failed to deserialize rack: " + ProjectSerializer::getLastError();
        return false;
    }
    legacy_devices::migrateRetiredDevicesInRack(outRack);
    legacy_devices::normalizeChordEngineRoleInRack(outRack);
    device_param_migrations::migrateRackPreset(outRack);
    namespace hydration = daw::audio::device_state_hydration;
    hydration::hydrateRack(outRack, hydration::provenanceFromMagdaVersion(savedVersion));

    const auto ref = classifyPresetFile(source);
    outRack.presetName = ref && ref->kind == PresetRef::Kind::Rack ? ref->name : juce::String();
    return true;
}

juce::StringArray PresetManager::getRackPresets() const {
    return listPresets(getRacksDirectory());
}

bool PresetManager::isMultibandRackPreset(const juce::String& presetName) const {
    const auto source = resolvePresetFile(
        getRacksDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension));
    juce::var payload;
    juce::String error;
    return readPresetFile(source, kKindRack, payload, error) &&
           static_cast<bool>(payload.getProperty("multiband", false));
}

bool PresetManager::deleteRackPreset(const juce::String& presetName) {
    auto target =
        getRacksDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    if (!deletePresetFile(target, lastError_))
        return false;
    notifyRackPresetsChanged();
    return true;
}

bool PresetManager::renameRackPreset(const juce::String& oldName, const juce::String& newName) {
    auto source =
        getRacksDirectory().getChildFile(sanitizeRelativePath(oldName) + kPresetExtension);
    auto dest = getRacksDirectory().getChildFile(sanitizeRelativePath(newName) + kPresetExtension);
    if (!renamePresetFile(getPresetsDirectory(), source, dest, lastError_))
        return false;
    notifyRackPresetsChanged();
    return true;
}

void PresetManager::notifyRackPresetsChanged() {
    listeners_.call([](Listener& listener) { listener.rackPresetsChanged(); });
}

// ============================================================================
// Device Presets
// ============================================================================

juce::File PresetManager::getDevicePluginDirectory(const juce::String& pluginFolder) const {
    return getDevicesDirectory().getChildFile(sanitizeName(pluginFolder));
}

juce::File PresetManager::getFactoryDevicePluginDirectory(const juce::String& pluginFolder) const {
    return factoryTwin(getDevicePluginDirectory(pluginFolder));
}

bool PresetManager::saveDevicePreset(const DeviceInfo& device, const juce::String& presetName) {
    auto pluginDir = getDevicePluginDirectory(device.name);
    auto target = pluginDir.getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    if (!writeDevicePresetFile(device, target))
        return false;
    mirrorToMediaDb(getPresetsDirectory(), target);
    return true;
}

bool PresetManager::writeDevicePresetFile(const DeviceInfo& device, const juce::File& target) {
    // Identity, authorship and creation time survive an overwrite; a device the envelope cannot
    // hold exactly keeps the legacy payload.
    device_preset::Metadata metadata;
    if (auto existing = device_preset::readMetadata(target))
        metadata = *existing;
    if (metadata.id.isEmpty())
        metadata.id = idFromPresetFile(target);
    if (metadata.id.isEmpty())
        metadata.id = juce::Uuid().toDashedString();
    metadata.name = target.getFileNameWithoutExtension();

    if (auto text = device_preset::writeEnvelope(device, target, metadata)) {
        if (!writePresetText(target, *text, lastError_))
            return false;
    } else if (!writePresetFile(target, kKindDevice, ProjectSerializer::serializeDeviceInfo(device),
                                lastError_)) {
        return false;
    }
    return true;
}

bool PresetManager::loadDevicePreset(const juce::String& pluginFolder,
                                     const juce::String& presetRelativePath,
                                     DeviceInfo& outDevice) {
    auto source = resolvePresetFile(
        getDevicePluginDirectory(pluginFolder)
            .getChildFile(sanitizeRelativePath(presetRelativePath) + kPresetExtension));
    if (!readDevicePresetFile(source, outDevice))
        return false;
    outDevice.presetName = presetRelativePath;
    return true;
}

bool PresetManager::loadDevicePresetFile(const juce::String& pluginFolder, const juce::File& source,
                                         DeviceInfo& outDevice) {
    if (!readDevicePresetFile(source, outDevice))
        return false;
    const auto ref = classifyPresetFile(source);
    const bool inLibrary = ref && ref->kind == PresetRef::Kind::Device &&
                           ref->pluginFolder == sanitizeName(pluginFolder);
    outDevice.presetName = inLibrary ? ref->name : juce::String();
    return true;
}

bool PresetManager::readDevicePresetFile(const juce::File& source, DeviceInfo& outDevice) {
    if (source.existsAsFile()) {
        const auto envelope =
            device_preset::readEnvelope(source.loadFileAsString(), source, outDevice);
        switch (envelope.status) {
            case device_preset::ReadStatus::Loaded:
                for (const auto& warning : envelope.warnings)
                    DBG("Device preset " << source.getFullPathName() << ": " << warning);
                return true;
            case device_preset::ReadStatus::FromNewerVersion:
                lastError_ = "Preset was written by a newer version: " + envelope.error;
                return false;
            case device_preset::ReadStatus::Invalid:
                lastError_ = "Invalid preset " + source.getFullPathName() + ": " + envelope.error;
                return false;
            case device_preset::ReadStatus::NotAnEnvelope:
                break;
        }
    }

    juce::var payload;
    juce::String savedVersion;
    if (!readPresetFile(source, kKindDevice, payload, lastError_, &savedVersion))
        return false;

    if (!ProjectSerializer::deserializeDeviceInfo(payload, outDevice)) {
        lastError_ = "Failed to deserialize device: " + ProjectSerializer::getLastError();
        return false;
    }
    legacy_devices::migrateRetiredDevice(outDevice);
    device_param_migrations::migrateDevicePreset(outDevice);
    namespace hydration = daw::audio::device_state_hydration;
    hydration::completeDeviceParameters(outDevice,
                                        hydration::provenanceFromMagdaVersion(savedVersion));
    return true;
}

juce::File PresetManager::getDefaultDevicePresetFile(const juce::String& pluginFolder) const {
    return getPresetsDirectory()
        .getChildFile("Defaults")
        .getChildFile(sanitizeName(pluginFolder) + kPresetExtension);
}

bool PresetManager::hasDefaultDevicePreset(const juce::String& pluginFolder) const {
    return getDefaultDevicePresetFile(pluginFolder).existsAsFile();
}

bool PresetManager::saveDefaultDevicePreset(const DeviceInfo& device) {
    auto unnamed = device;
    unnamed.presetName.clear();
    return writeDevicePresetFile(unnamed, getDefaultDevicePresetFile(device.name));
}

bool PresetManager::loadDefaultDevicePreset(const juce::String& pluginFolder,
                                            DeviceInfo& outDevice) {
    if (!readDevicePresetFile(getDefaultDevicePresetFile(pluginFolder), outDevice))
        return false;
    outDevice.presetName.clear();
    return true;
}

juce::StringArray PresetManager::getDevicePresets(const juce::String& pluginFolder) const {
    return listPresets(getDevicePluginDirectory(pluginFolder));
}

std::vector<PresetManager::DevicePresetMetadata> PresetManager::getDevicePresetMetadata(
    const juce::String& pluginFolder) const {
    std::vector<DevicePresetMetadata> result;
    const auto relativeNames = getDevicePresets(pluginFolder);
    result.reserve(static_cast<std::size_t>(relativeNames.size()));

    for (const auto& relativeName : relativeNames)
        if (auto metadata = findDevicePresetMetadata(pluginFolder, relativeName))
            result.push_back(std::move(*metadata));
    return result;
}

std::optional<PresetManager::DevicePresetMetadata> PresetManager::findDevicePresetMetadata(
    const juce::String& pluginFolder, const juce::String& presetRelativePath) const {
    const auto relativeName = sanitizeRelativePath(presetRelativePath);
    const auto file = resolvePresetFile(
        getDevicePluginDirectory(pluginFolder).getChildFile(relativeName + kPresetExtension));
    if (!file.existsAsFile())
        return std::nullopt;
    const auto rawId = idFromPresetFile(file);
    if (rawId.isEmpty())
        return std::nullopt;

    const auto slash = relativeName.lastIndexOfChar('/');
    return DevicePresetMetadata{"device-preset:" + rawId,
                                slash >= 0 ? relativeName.substring(slash + 1) : relativeName,
                                slash >= 0 ? relativeName.substring(0, slash) : juce::String()};
}

bool PresetManager::loadDevicePresetById(const juce::String& pluginFolder,
                                         const juce::String& presetId, DeviceInfo& outDevice) {
    for (const auto& relativeName : getDevicePresets(pluginFolder)) {
        const auto file = resolvePresetFile(
            getDevicePluginDirectory(pluginFolder).getChildFile(relativeName + kPresetExtension));
        if ("device-preset:" + idFromPresetFile(file) == presetId)
            return loadDevicePreset(pluginFolder, relativeName, outDevice);
    }

    lastError_ = "Device preset id was not found";
    return false;
}

bool PresetManager::deleteDevicePreset(const juce::String& pluginFolder,
                                       const juce::String& presetRelativePath) {
    auto target = getDevicePluginDirectory(pluginFolder)
                      .getChildFile(sanitizeRelativePath(presetRelativePath) + kPresetExtension);
    return deletePresetFile(target, lastError_);
}

bool PresetManager::renameDevicePreset(const juce::String& pluginFolder,
                                       const juce::String& oldRelativePath,
                                       const juce::String& newRelativePath) {
    auto pluginDir = getDevicePluginDirectory(pluginFolder);
    auto source = pluginDir.getChildFile(sanitizeRelativePath(oldRelativePath) + kPresetExtension);
    auto dest = pluginDir.getChildFile(sanitizeRelativePath(newRelativePath) + kPresetExtension);

    // Asset paths are relative to the file, so they are re-based when it changes folder.
    juce::String rebased;
    if (source.getParentDirectory() != dest.getParentDirectory() && source.existsAsFile() &&
        !dest.existsAsFile()) {
        if (const auto text = device_preset::rebaseAssets(source.loadFileAsString(), source, dest))
            rebased = *text;
    }

    if (!renamePresetFile(getPresetsDirectory(), source, dest, lastError_))
        return false;
    return rebased.isEmpty() || writePresetText(dest, rebased, lastError_);
}

// ============================================================================
// Curve Presets
// ============================================================================

bool PresetManager::saveCurvePreset(const std::vector<CurvePointData>& points,
                                    const juce::String& presetName) {
    juce::Array<juce::var> pointsArray;
    for (const auto& point : points)
        pointsArray.add(ProjectSerializer::serializeCurvePointData(point));

    auto* payload = new juce::DynamicObject();
    payload->setProperty("points", juce::var(pointsArray));

    auto target =
        getCurvesDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension);
    if (!writePresetFile(target, kKindCurve, juce::var(payload), lastError_))
        return false;

    mirrorToMediaDb(getPresetsDirectory(), target);
    return true;
}

bool PresetManager::loadCurvePreset(const juce::String& presetName,
                                    std::vector<CurvePointData>& outPoints) {
    auto source = resolvePresetFile(
        getCurvesDirectory().getChildFile(sanitizeRelativePath(presetName) + kPresetExtension));
    juce::var payload;
    if (!readPresetFile(source, kKindCurve, payload, lastError_))
        return false;

    if (!payload.isObject()) {
        lastError_ = "Curve preset payload is not an object";
        return false;
    }

    auto pointsVar = payload.getDynamicObject()->getProperty("points");
    if (!pointsVar.isArray()) {
        lastError_ = "Curve preset 'points' is not an array";
        return false;
    }

    outPoints.clear();
    for (const auto& pointVar : *pointsVar.getArray()) {
        CurvePointData point;
        if (!ProjectSerializer::deserializeCurvePointData(pointVar, point)) {
            lastError_ = "Failed to deserialize curve point: " + ProjectSerializer::getLastError();
            outPoints.clear();
            return false;
        }
        outPoints.push_back(point);
    }
    return true;
}

juce::StringArray PresetManager::getCurvePresets() const {
    return listPresets(getCurvesDirectory());
}

// ============================================================================
// Private Helpers
// ============================================================================

bool PresetManager::ensureDirectoryExists(const juce::File& directory) {
    if (!directory.exists()) {
        auto result = directory.createDirectory();
        if (!result.wasOk()) {
            lastError_ = "Failed to create preset directory: " + directory.getFullPathName();
            DBG("Failed to create preset directory: " << directory.getFullPathName());
            return false;
        }
    }
    return true;
}

juce::StringArray PresetManager::getPresetList(const juce::File& directory) {
    juce::StringArray presets;

    if (!directory.exists())
        return presets;

    auto files = directory.findChildFiles(juce::File::findFiles, false,
                                          juce::String("*") + kPresetExtension);

    for (const auto& file : files)
        presets.add(file.getFileNameWithoutExtension());

    presets.sort(true);  // Case-insensitive alphabetical sort
    return presets;
}

void PresetManager::setSuggestedPresetName(DeviceId deviceId, const juce::String& name) {
    if (name.isEmpty())
        suggestedNames_.erase(deviceId);
    else
        suggestedNames_[deviceId] = name;
}

juce::String PresetManager::getSuggestedPresetName(DeviceId deviceId) const {
    auto it = suggestedNames_.find(deviceId);
    return it != suggestedNames_.end() ? it->second : juce::String();
}

void PresetManager::clearSuggestedPresetName(DeviceId deviceId) {
    suggestedNames_.erase(deviceId);
}

}  // namespace magda
