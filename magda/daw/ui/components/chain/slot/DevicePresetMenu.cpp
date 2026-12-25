// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "slot/DevicePresetMenu.hpp"

#include <algorithm>
#include <optional>

#include "core/DevicePresetList.hpp"
#include "core/PluginPresetScanner.hpp"
#include "core/PresetManager.hpp"
#include "core/TrackManager.hpp"
#include "engine/AudioEngine.hpp"
#include "engine/PluginService.hpp"
#include "media_db/PresetCategory.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"
#include "ui/components/common/PresetFileChooser.hpp"
#include "ui/components/common/TrackRoleIcon.hpp"

namespace magda::daw::ui {

namespace {

constexpr int kRevealInFinder = 1;
constexpr int kRevealPluginUserDir = 2;
constexpr int kRescanPluginPresets = 3;
constexpr int kSavePluginPreset = 4;
constexpr int kSaveDefaultPreset = 5;
constexpr int kLoadDefaultPreset = 6;
constexpr int kLoadPresetFile = 7;
constexpr int kPresetIdBase = 1000;
constexpr int kProgramIdBase = 100000;

void showPresetErrorAsync(const juce::String& title, const juce::String& message) {
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
                                     .withIconType(juce::MessageBoxIconType::WarningIcon)
                                     .withTitle(title)
                                     .withMessage(message)
                                     .withButton("OK", 0),
                                 nullptr);
}

magda::AudioEngine* getAudioEngine() {
    return magda::TrackManager::getInstance().getAudioEngine();
}

// A category level of the menu: its subcategories, then its presets.
struct MenuLevel {
    juce::String name;
    std::vector<MenuLevel> children;
    std::vector<size_t> presets;
    bool holdsCurrent = false;
};

MenuLevel menuTree(const std::vector<magda::DevicePresetChoice>& presets,
                   std::optional<size_t> current) {
    MenuLevel root;
    for (size_t i = 0; i < presets.size(); ++i) {
        auto* level = &root;
        const bool isCurrent = current == i;
        for (const auto& name : juce::StringArray::fromTokens(
                 juce::String::fromUTF8(presets[i].category.c_str()), "/", {})) {
            auto child = std::find_if(
                level->children.begin(), level->children.end(), [&](const MenuLevel& l) {
                    return magda::media::sameCategoryName(l.name.toStdString(), name.toStdString());
                });
            if (child == level->children.end())
                child =
                    level->children.insert(level->children.end(), MenuLevel{name, {}, {}, false});
            child->holdsCurrent |= isCurrent;
            level = &*child;
        }
        level->presets.push_back(i);
    }
    return root;
}

void addMenuLevel(juce::PopupMenu& menu, const MenuLevel& level,
                  const std::vector<magda::DevicePresetChoice>& presets,
                  std::optional<size_t> current) {
    for (const auto& child : level.children) {
        juce::PopupMenu submenu;
        addMenuLevel(submenu, child, presets, current);
        const auto role = magda::trackRoleForCategory(child.name.toStdString());
        menu.addSubMenu(child.name, submenu, true,
                        role ? magda::createTrackRoleDrawable(*role) : nullptr, child.holdsCurrent);
    }
    for (const auto index : level.presets)
        menu.addItem(kPresetIdBase + static_cast<int>(index), presets[index].name, true,
                     current == index);
}

juce::String cleanCategory(juce::String category) {
    while (category.startsWithChar('/'))
        category = category.substring(1);
    while (category.endsWithChar('/'))
        category = category.dropLastCharacters(1);
    return category;
}

void rememberPresetName(const magda::ChainNodePath& devicePath, const juce::String& presetName) {
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(devicePath))
        live->presetName = presetName;
}

std::optional<magda::DeviceInfo> snapshotDeviceForPreset(const magda::DeviceInfo& fallbackDevice,
                                                         const magda::ChainNodePath& nodePath) {
    auto& trackManager = magda::TrackManager::getInstance();
    magda::PluginService::getInstance().capturePluginStateAt(nodePath);

    if (auto* live = trackManager.getDeviceInChainByPath(nodePath))
        return *live;

    return fallbackDevice;
}

/// Reads a MAGDA preset into its argument, or returns false with PresetManager's last error set.
using PresetReader = std::function<bool(magda::DeviceInfo& preset)>;

void loadMagdaPreset(const juce::String& errorTitle, const magda::ChainNodePath& nodePath,
                     const PresetReader& read,
                     const std::function<void(const magda::DeviceInfo& liveDevice)>& onLoaded) {
    magda::DeviceInfo preset;
    if (!read(preset)) {
        showPresetErrorAsync(errorTitle, magda::PresetManager::getInstance().getLastError());
        return;
    }

    auto& trackManager = magda::TrackManager::getInstance();
    if (!trackManager.applyDevicePreset(nodePath, preset)) {
        showPresetErrorAsync(errorTitle,
                             "Preset is for a different plugin (\"" + preset.pluginId + "\").");
        return;
    }

    if (auto* live = trackManager.getDeviceInChainByPath(nodePath); live != nullptr && onLoaded)
        onLoaded(*live);
}

void loadDefaultPreset(const juce::String& pluginFolder, const magda::ChainNodePath& nodePath,
                       const std::function<void(const magda::DeviceInfo& liveDevice)>& onLoaded) {
    loadMagdaPreset(
        "Load Default Preset Failed", nodePath,
        [&](magda::DeviceInfo& preset) {
            return magda::PresetManager::getInstance().loadDefaultDevicePreset(pluginFolder,
                                                                               preset);
        },
        onLoaded);
}

/// The preset folder of @p pluginFolder, or the one above it while nothing is saved there.
juce::File magdaPresetFolder(const juce::String& pluginFolder) {
    auto& presetManager = magda::PresetManager::getInstance();
    const auto dir = presetManager.getDevicePluginDirectory(pluginFolder);
    return dir.exists() ? dir : presetManager.getDevicesDirectory();
}

void chooseMagdaPresetFile(const juce::String& pluginFolder, const magda::ChainNodePath& nodePath,
                           std::function<void(const magda::DeviceInfo& liveDevice)> onLoaded) {
    choosePresetFile(
        "Load Device Preset", magdaPresetFolder(pluginFolder),
        [pluginFolder, nodePath, onLoaded = std::move(onLoaded)](const juce::File& file) {
            // The device can be deleted while the dialog is open.
            if (magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath) == nullptr)
                return;
            loadMagdaPresetFile(file, pluginFolder, nodePath, onLoaded);
        });
}

void saveDefaultPreset(const magda::DeviceInfo& device, const magda::ChainNodePath& nodePath) {
    auto snapshot = snapshotDeviceForPreset(device, nodePath);
    if (!snapshot.has_value())
        return;

    auto& presetManager = magda::PresetManager::getInstance();
    if (!presetManager.saveDefaultDevicePreset(*snapshot))
        showPresetErrorAsync("Save Default Preset Failed", presetManager.getLastError());
}

}  // namespace

void loadMagdaPresetFile(const juce::File& file, const juce::String& pluginFolder,
                         const magda::ChainNodePath& devicePath,
                         const std::function<void(const magda::DeviceInfo& liveDevice)>& onLoaded) {
    loadMagdaPreset(
        "Load Preset Failed", devicePath,
        [&](magda::DeviceInfo& preset) {
            return magda::PresetManager::getInstance().loadDevicePresetFile(pluginFolder, file,
                                                                            preset);
        },
        onLoaded);
}

void loadPluginPresetFile(const magda::ChainNodePath& devicePath, const juce::File& file,
                          const std::function<void()>& onLoaded) {
    auto* engine = getAudioEngine();
    if (engine == nullptr)
        return;

    if (!engine->loadPluginPresetFile(devicePath, file)) {
        showPresetErrorAsync("Load Preset Failed",
                             "Could not load \"" + file.getFileName() + "\".");
        return;
    }

    rememberPresetName(devicePath, file.getFileNameWithoutExtension());
    if (onLoaded)
        onLoaded();
}

void showSaveMagdaPresetDialog(const magda::DeviceInfo& device,
                               const magda::ChainNodePath& devicePath,
                               std::function<void()> onSaved) {
    auto* alert = new magda::MagdaAlertWindow(
        "Save MAGDA Preset", "Enter a name and optional category for this device preset:",
        juce::MessageBoxIconType::NoIcon);

    auto defaultPath = device.presetName;
    if (defaultPath.isEmpty())
        defaultPath = magda::PresetManager::getInstance().getSuggestedPresetName(device.id);
    if (defaultPath.isEmpty())
        defaultPath = device.name;

    juce::String defaultCategory;
    auto defaultName = defaultPath;
    const auto slash = defaultPath.lastIndexOfChar('/');
    if (slash > 0) {
        defaultCategory = defaultPath.substring(0, slash);
        defaultName = defaultPath.substring(slash + 1);
    }

    alert->addTextEditor("name", defaultName, "Name:");
    alert->addTextEditor("category", defaultCategory, "Category (optional):");
    alert->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    alert->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    alert->enterModalState(
        true, juce::ModalCallbackFunction::create([alert, device, devicePath,
                                                   onSaved = std::move(onSaved)](int result) {
            if (result != 1) {
                delete alert;
                return;
            }

            const auto name = alert->getTextEditorContents("name").trim();
            const auto category = cleanCategory(alert->getTextEditorContents("category").trim());
            delete alert;

            if (name.isEmpty())
                return;

            const auto fullName = category.isEmpty() ? name : (category + "/" + name);
            auto doSave = [fullName, device, devicePath, onSaved]() {
                auto snapshot = snapshotDeviceForPreset(device, devicePath);
                if (!snapshot.has_value())
                    return;

                auto& presetManager = magda::PresetManager::getInstance();
                if (!presetManager.saveDevicePreset(*snapshot, fullName)) {
                    showPresetErrorAsync("Save Preset Failed", presetManager.getLastError());
                    return;
                }

                rememberPresetName(devicePath, fullName);
                if (onSaved)
                    onSaved();
            };

            if (magda::PresetManager::getInstance()
                    .getDevicePresets(device.name)
                    .contains(fullName)) {
                juce::AlertWindow::showAsync(
                    juce::MessageBoxOptions()
                        .withIconType(juce::MessageBoxIconType::QuestionIcon)
                        .withTitle("Overwrite Preset?")
                        .withMessage("\"" + fullName + "\" already exists. Overwrite?")
                        .withButton("Overwrite", 1)
                        .withButton("Cancel", 0),
                    [doSave](int choice) {
                        if (choice == 1)
                            doSave();
                    });
            } else {
                doSave();
            }
        }));
}

namespace {

void showSavePluginPresetDialog(const magda::DeviceInfo& device,
                                const magda::ChainNodePath& devicePath,
                                std::function<void()> onSaved) {
    auto& scanner = magda::PluginPresetScanner::getInstance();
    const auto extension = scanner.getPresetExtension(device);
    if (extension.isEmpty())
        return;

    const auto userDir = scanner.getUserPresetDirectory(device);
    if (userDir.getFullPathName().isEmpty()) {
        showPresetErrorAsync("Save Preset Failed",
                             "No writable preset directory for this plugin format.");
        return;
    }

    auto* alert = new magda::MagdaAlertWindow(
        "Save Plugin Preset", "Enter a name for this " + extension.substring(1) + " preset:",
        juce::MessageBoxIconType::NoIcon);
    alert->addTextEditor("name",
                         device.presetName.isNotEmpty()
                             ? device.presetName.fromLastOccurrenceOf("/", false, false)
                             : device.name,
                         "Name:");
    alert->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    alert->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    alert->enterModalState(
        true, juce::ModalCallbackFunction::create([alert, device, devicePath, userDir, extension,
                                                   onSaved = std::move(onSaved)](int result) {
            if (result != 1) {
                delete alert;
                return;
            }

            const auto rawName = alert->getTextEditorContents("name").trim();
            delete alert;
            if (rawName.isEmpty())
                return;

            const auto safeName = juce::File::createLegalFileName(rawName);
            if (safeName.isEmpty())
                return;

            const auto target = userDir.getChildFile(safeName + extension);
            auto doSave = [device, devicePath, target, onSaved]() {
                auto* engine = getAudioEngine();
                if (engine == nullptr)
                    return;

                if (!engine->savePluginPresetFile(devicePath, target)) {
                    showPresetErrorAsync("Save Preset Failed",
                                         "Could not write \"" + target.getFileName() + "\".");
                    return;
                }

                magda::PluginPresetScanner::getInstance().rescan(device);
                rememberPresetName(devicePath, target.getFileNameWithoutExtension());
                if (onSaved)
                    onSaved();
            };

            if (target.existsAsFile()) {
                juce::AlertWindow::showAsync(
                    juce::MessageBoxOptions()
                        .withIconType(juce::MessageBoxIconType::QuestionIcon)
                        .withTitle("Overwrite Preset?")
                        .withMessage("\"" + target.getFileName() + "\" already exists. Overwrite?")
                        .withButton("Overwrite", 1)
                        .withButton("Cancel", 0),
                    [doSave](int choice) {
                        if (choice == 1)
                            doSave();
                    });
            } else {
                doSave();
            }
        }));
}

PluginPresetSources pluginPresetSources(const magda::DeviceInfo& device,
                                        const magda::ChainNodePath& devicePath,
                                        bool isInternalDevice) {
    PluginPresetSources sources;
    if (isInternalDevice || device.loadState != magda::DeviceLoadState::Loaded)
        return sources;

    auto& scanner = magda::PluginPresetScanner::getInstance();
    sources.extension = scanner.getPresetExtension(device);
    if (sources.extension.isNotEmpty())
        sources.files = scanner.getPresets(device).roots;

    if (auto* engine = getAudioEngine()) {
        if (const auto programs = engine->getPluginPrograms(devicePath)) {
            sources.programs = programs->names;
            sources.currentProgram = programs->current;
        }
    }
    return sources;
}

juce::String programName(const juce::StringArray& names, int index) {
    const auto name = names[index];
    return name.isNotEmpty() ? name : "Program " + juce::String(index + 1);
}

void selectProgram(const magda::ChainNodePath& devicePath, int index,
                   const std::function<void()>& onNameChanged) {
    auto* engine = getAudioEngine();
    if (engine == nullptr || !engine->setPluginCurrentProgram(devicePath, index))
        return;

    const auto programs = engine->getPluginPrograms(devicePath);
    rememberPresetName(devicePath,
                       programName(programs ? programs->names : juce::StringArray{}, index));
    if (onNameChanged)
        onNameChanged();
}

std::vector<magda::DevicePresetChoice> devicePresets(const magda::DeviceInfo& device,
                                                     const PluginPresetSources& plugin) {
    auto& presetManager = magda::PresetManager::getInstance();
    return magda::devicePresetEntries({presetManager.getDevicePluginDirectory(device.name),
                                       presetManager.getFactoryDevicePluginDirectory(device.name)},
                                      plugin.files);
}

void loadDevicePreset(const magda::DeviceInfo& device, const magda::ChainNodePath& devicePath,
                      const magda::DevicePresetChoice& preset,
                      const DevicePresetMenuCallbacks& callbacks) {
    if (preset.magdaPath.isNotEmpty()) {
        loadMagdaPreset(
            "Load Preset Failed", devicePath,
            [&](magda::DeviceInfo& loaded) {
                return magda::PresetManager::getInstance().loadDevicePreset(
                    device.name, preset.magdaPath, loaded);
            },
            callbacks.onPresetLoaded);
        return;
    }
    // Its folders tell it from a namesake in another category.
    loadPluginPresetFile(devicePath, preset.pluginFile, [devicePath, preset, callbacks]() {
        rememberPresetName(devicePath, preset.pluginPath);
        if (callbacks.onNameChanged)
            callbacks.onNameChanged();
    });
}

void revealPluginPresets(const magda::DeviceInfo& device) {
    auto dir = magda::PluginPresetScanner::getInstance().getUserPresetDirectory(device);
    if (!dir.exists())
        dir.createDirectory();
    if (dir.exists())
        dir.revealToUser();
}

}  // namespace

DevicePresetMenu buildDevicePresetMenu(
    const magda::DeviceInfo& device, const PluginPresetSources& plugin,
    const std::function<void(juce::PopupMenu&)>& addDeviceItems) {
    DevicePresetMenu result;
    auto& menu = result.menu;

    result.presets = devicePresets(device, plugin);
    const auto current = magda::findDevicePreset(result.presets, device.presetName);
    addMenuLevel(menu, menuTree(result.presets, current), result.presets, current);

    const bool hasProgramMenu = plugin.programs.size() > 1;
    if (result.presets.empty() && !hasProgramMenu && !addDeviceItems)
        menu.addItem(kPresetIdBase, "(no presets yet)", false);

    menu.addSeparator();
    if (hasProgramMenu) {
        juce::PopupMenu programs;
        for (int i = 0; i < plugin.programs.size(); ++i)
            programs.addItem(kProgramIdBase + i, programName(plugin.programs, i), true,
                             i == plugin.currentProgram);
        menu.addSubMenu("Built-in Programs", programs);
    }

    if (addDeviceItems)
        addDeviceItems(menu);

    menu.addSeparator();
    menu.addItem(kSaveDefaultPreset, "Save as Default Preset");
    menu.addItem(kLoadDefaultPreset, "Load Default Preset",
                 magda::PresetManager::getInstance().hasDefaultDevicePreset(device.name));

    menu.addSeparator();
    menu.addItem(kLoadPresetFile, kLoadPresetFileItem);
    const bool hasPresetFiles = plugin.extension.isNotEmpty();
    if (hasPresetFiles)
        menu.addItem(kSavePluginPreset, "Save as " + plugin.extension + "...");
    menu.addItem(kRevealInFinder, "Reveal in Finder");
    if (hasPresetFiles) {
        const auto userDir = magda::PluginPresetScanner::getUserPresetDirectory(device);
        menu.addItem(kRevealPluginUserDir, "Reveal Plugin Preset Folder",
                     !userDir.getFullPathName().isEmpty());
        menu.addItem(kRescanPluginPresets, "Rescan");
    }
    return result;
}

void showDevicePresetMenu(juce::Component* targetComponent, const magda::DeviceInfo& device,
                          const magda::ChainNodePath& devicePath, bool isInternalDevice,
                          DevicePresetMenuCallbacks callbacks) {
    auto content =
        buildDevicePresetMenu(device, pluginPresetSources(device, devicePath, isInternalDevice),
                              callbacks.addDeviceItems);

    content.menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(targetComponent),
        [device, devicePath, presets = std::move(content.presets),
         callbacks = std::move(callbacks)](int chosen) {
            if (callbacks.onDismissed)
                callbacks.onDismissed();

            if (chosen == kRevealInFinder) {
                magdaPresetFolder(device.name).revealToUser();
            } else if (chosen == kLoadPresetFile) {
                chooseMagdaPresetFile(device.name, devicePath, callbacks.onPresetLoaded);
            } else if (chosen == kRevealPluginUserDir) {
                revealPluginPresets(device);
            } else if (chosen == kRescanPluginPresets) {
                magda::PluginPresetScanner::getInstance().rescan(device);
            } else if (chosen == kSaveDefaultPreset) {
                saveDefaultPreset(device, devicePath);
            } else if (chosen == kLoadDefaultPreset) {
                loadDefaultPreset(device.name, devicePath, callbacks.onPresetLoaded);
            } else if (chosen == kSavePluginPreset) {
                showSavePluginPresetDialog(device, devicePath, callbacks.onNameChanged);
            } else if (chosen >= kProgramIdBase) {
                selectProgram(devicePath, chosen - kProgramIdBase, callbacks.onNameChanged);
            } else if (chosen >= kPresetIdBase) {
                const auto index = static_cast<size_t>(chosen - kPresetIdBase);
                if (index < presets.size())
                    loadDevicePreset(device, devicePath, presets[index], callbacks);
            }
        });
}

bool stepDevicePreset(const magda::DeviceInfo& device, const magda::ChainNodePath& devicePath,
                      bool isInternalDevice, int step, const DevicePresetMenuCallbacks& callbacks) {
    const auto presets =
        devicePresets(device, pluginPresetSources(device, devicePath, isInternalDevice));
    const auto next = magda::steppedDevicePreset(
        presets, magda::findDevicePreset(presets, device.presetName), step);
    if (!next)
        return false;
    loadDevicePreset(device, devicePath, presets[*next], callbacks);
    return true;
}

}  // namespace magda::daw::ui
