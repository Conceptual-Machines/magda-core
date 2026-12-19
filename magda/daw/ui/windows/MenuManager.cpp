// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MenuManager.hpp"

#include <algorithm>

#include "CommandIDs.hpp"
#include "Config.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "unreleased_features.hpp"

namespace magda {

MenuManager& MenuManager::getInstance() {
    static MenuManager instance;
    return instance;
}

juce::String MenuManager::keyHint(juce::CommandID commandID) const {
    if (commandManager_ == nullptr)
        return {};
    const auto keys = commandManager_->getKeyMappings()->getKeyPressesAssignedToCommand(commandID);
    if (keys.isEmpty())
        return {};
    // "\t" right-aligns the hint; getTextDescriptionWithIcons() renders the
    // platform-correct glyphs (Cmd/Shift symbols on macOS, "Ctrl+" elsewhere).
    return "\t" + keys.getReference(0).getTextDescriptionWithIcons();
}

MenuManager::MenuManager() {
    // Register as UndoManager listener to refresh menu when undo state changes
    UndoManager::getInstance().addListener(this);
}

MenuManager::~MenuManager() {
    UndoManager::getInstance().removeListener(this);
}

void MenuManager::initialize(const MenuCallbacks& callbacks) {
    callbacks_ = callbacks;
}

bool MenuManager::invokeApplicationCommand(juce::CommandID commandID) {
    std::function<void()>* callback = nullptr;

    switch (commandID) {
        case CommandIDs::newProject:
            callback = &callbacks_.onNewProject;
            break;
        case CommandIDs::openProject:
            callback = &callbacks_.onOpenProject;
            break;
        case CommandIDs::saveProject:
            callback = &callbacks_.onSaveProject;
            break;
        case CommandIDs::saveProjectAs:
            callback = &callbacks_.onSaveProjectAs;
            break;
        case CommandIDs::commitVersion:
            callback = &callbacks_.onCommitVersion;
            break;
        case CommandIDs::exportAudio:
            callback = &callbacks_.onExportAudio;
            break;
        case CommandIDs::closeProject:
            callback = &callbacks_.onCloseProject;
            break;
        case CommandIDs::projectSettings:
            callback = &callbacks_.onProjectSettings;
            break;
        case CommandIDs::collectFiles:
            callback = &callbacks_.onCollectFiles;
            break;
        case CommandIDs::exportMidi:
            callback = &callbacks_.onExportMidi;
            break;
        case CommandIDs::importDawProject:
            callback = &callbacks_.onImportDawProject;
            break;
        case CommandIDs::exportDawProject:
            callback = &callbacks_.onExportDawProject;
            break;
        case CommandIDs::deleteTrack:
            callback = &callbacks_.onDeleteTrack;
            break;
        case CommandIDs::toggleArrangeSession:
            callback = &callbacks_.onToggleArrangeSession;
            break;
        case CommandIDs::about:
            callback = &callbacks_.onAbout;
            break;
        case CommandIDs::openPreferences:
            callback = &callbacks_.onPreferences;
            break;
        case CommandIDs::openAudioSettings:
            callback = &callbacks_.onAudioSettings;
            break;
        default:
            return false;
    }

    if (!*callback) {
        jassertfalse;
        return false;
    }

    (*callback)();
    return true;
}

void MenuManager::updateMenuStates(bool canUndo, bool canRedo, bool hasSelection,
                                   bool hasEditCursor, bool leftPanelVisible,
                                   bool rightPanelVisible, bool bottomPanelVisible, bool isPlaying,
                                   bool isRecording, bool isLooping) {
    canUndo_ = canUndo;
    canRedo_ = canRedo;
    hasSelection_ = hasSelection;
    hasEditCursor_ = hasEditCursor;
    leftPanelVisible_ = leftPanelVisible;
    rightPanelVisible_ = rightPanelVisible;
    bottomPanelVisible_ = bottomPanelVisible;
    isPlaying_ = isPlaying;
    isRecording_ = isRecording;
    isLooping_ = isLooping;

    // Trigger menu update
    menuItemsChanged();
}

juce::String MenuManager::settingsItemText() const {
    return trEllipsis("settings.title") + keyHint(CommandIDs::openPreferences);
}

namespace {

// Contributed items take ids above every built-in one: a range per menu, and one for the app menu.
constexpr int kContributedBase = 100000;
constexpr int kSlotIds = 1000;
constexpr int kAppleMenuSlot = 99;
constexpr int kBuiltInMenus = 7;

int firstIdOfSlot(int slot) {
    return kContributedBase + slot * kSlotIds;
}

}  // namespace

void MenuItems::addItem(const juce::String& text, std::function<void()> action, bool enabled,
                        bool ticked) {
    if (nextId_ >= endId_) {
        jassertfalse;  // more items than one menu's id range holds
        return;
    }
    const int id = nextId_++;
    owner_.contributedActions_[id] = std::move(action);
    menu_.addItem(id, text, enabled, ticked);
}

void MenuItems::addCommandItem(juce::CommandID commandID) {
    if (auto* commands = owner_.getCommandManager())
        menu_.addCommandItem(commands, commandID);
}

void MenuItems::addSeparator() {
    menu_.addSeparator();
}

juce::PopupMenu MenuManager::getAppleMenuItems() {
    juce::PopupMenu menu;
    menu.addItem(Preferences, settingsItemText(), true, false);

    const int firstId = firstIdOfSlot(kAppleMenuSlot);
    const int endId = firstId + kSlotIds;
    clearContributedActions(firstId, endId);
    int nextId = firstId;
    juce::PopupMenu contributed;
    for (const auto& contribution : contributions_)
        if (contribution.kind == Contribution::Kind::AppleMenu)
            buildContribution(contribution, contributed, nextId, endId);
    if (contributed.getNumItems() > 0) {
        menu.addSeparator();
        for (juce::PopupMenu::MenuItemIterator it(contributed); it.next();)
            menu.addItem(it.getItem());
    }
    return menu;
}

MenuManager::ContributionId MenuManager::addTopLevelMenu(const juce::String& title, int position,
                                                         MenuBuilder build) {
    return addContribution({.kind = Contribution::Kind::TopLevel,
                            .title = title,
                            .position = position,
                            .build = std::move(build)});
}

MenuManager::ContributionId MenuManager::addItems(Menu menu, MenuSection section,
                                                  MenuBuilder build) {
    return addContribution({.kind = Contribution::Kind::Items,
                            .menu = menu,
                            .section = section,
                            .build = std::move(build)});
}

MenuManager::ContributionId MenuManager::addAppleMenuItems(MenuBuilder build) {
    return addContribution({.kind = Contribution::Kind::AppleMenu, .build = std::move(build)});
}

MenuManager::ContributionId MenuManager::addContribution(Contribution contribution) {
    contribution.id = nextContributionId_++;
    const auto id = contribution.id;
    contributions_.push_back(std::move(contribution));
    refresh();
    return id;
}

void MenuManager::removeContribution(ContributionId id) {
    std::erase_if(contributions_, [id](const Contribution& c) { return c.id == id; });
    refresh();
}

void MenuManager::addCommandTarget(juce::ApplicationCommandTarget* target) {
    contributedCommands_.add(target);
    if (std::ranges::find(commandTargets_, target) == commandTargets_.end())
        commandTargets_.push_back(target);
    if (commandManager_ != nullptr)
        registerContributedCommands();
}

void MenuManager::removeCommandTarget(juce::ApplicationCommandTarget* target) {
    // JUCE's removeCommand drops a command's keys, and the shortcut store would save that.
    contributedCommands_.remove(target);
    std::erase(commandTargets_, target);
}

void MenuManager::registerContributedCommands() {
    for (auto* target : commandTargets_)
        commandManager_->registerAllCommandsForTarget(target);
    // The saved remaps loaded before these commands existed, so they load again.
    if (reloadKeyMappings_)
        reloadKeyMappings_();
}

void MenuManager::refresh() {
    menuItemsChanged();
#if JUCE_MAC
    // The app menu's items are copied when the bar is set, so a change sets it again.
    if (juce::MenuBarModel::getMacMainMenu() == this) {
        const auto appleMenu = getAppleMenuItems();
        juce::MenuBarModel::setMacMainMenu(this, &appleMenu);
    }
#endif
}

std::vector<MenuManager::BarSlot> MenuManager::barLayout() const {
    std::vector<BarSlot> layout;
    for (int builtIn = 0; builtIn < kBuiltInMenus; ++builtIn)
        layout.push_back({.builtIn = builtIn});
    for (const auto& contribution : contributions_) {
        if (contribution.kind != Contribution::Kind::TopLevel)
            continue;
        const auto at = std::clamp(contribution.position, 0, static_cast<int>(layout.size()));
        layout.insert(layout.begin() + at, {.contributed = &contribution});
    }
    return layout;
}

void MenuManager::clearContributedActions(int firstId, int endId) {
    contributedActions_.erase(contributedActions_.lower_bound(firstId),
                              contributedActions_.lower_bound(endId));
}

void MenuManager::buildContribution(const Contribution& contribution, juce::PopupMenu& menu,
                                    int& nextId, int endId) {
    MenuItems items(*this, menu, nextId, endId);
    if (contribution.build)
        contribution.build(items);
    nextId = items.nextId_;
}

void MenuManager::addContributedItems(juce::PopupMenu& menu, Menu builtIn, MenuSection section,
                                      int& nextId, int endId) {
    juce::PopupMenu contributed;
    for (const auto& contribution : contributions_)
        if (contribution.kind == Contribution::Kind::Items && contribution.menu == builtIn &&
            contribution.section == section)
            buildContribution(contribution, contributed, nextId, endId);
    if (contributed.getNumItems() == 0)
        return;

    if (section == MenuSection::End)
        menu.addSeparator();
    for (juce::PopupMenu::MenuItemIterator it(contributed); it.next();)
        menu.addItem(it.getItem());
    if (section == MenuSection::Start)
        menu.addSeparator();
}

juce::StringArray MenuManager::getMenuBarNames() {
    const juce::StringArray builtIn{tr("menu.file"),      tr("menu.edit"),  tr("menu.view"),
                                    tr("menu.transport"), tr("menu.track"), tr("menu.window"),
                                    tr("menu.help")};
    juce::StringArray names;
    for (const auto& slot : barLayout())
        names.add(slot.contributed != nullptr ? slot.contributed->title : builtIn[slot.builtIn]);
    return names;
}

juce::PopupMenu MenuManager::getMenuForIndex(int topLevelMenuIndex,
                                             const juce::String& /*menuName*/) {
    juce::PopupMenu menu;
    const auto layout = barLayout();
    if (!juce::isPositiveAndBelow(topLevelMenuIndex, static_cast<int>(layout.size())))
        return menu;

    const int firstId = firstIdOfSlot(topLevelMenuIndex);
    const int endId = firstId + kSlotIds;
    clearContributedActions(firstId, endId);
    int nextId = firstId;

    const auto& slot = layout[static_cast<size_t>(topLevelMenuIndex)];
    if (slot.contributed != nullptr) {
        buildContribution(*slot.contributed, menu, nextId, endId);
        return menu;
    }

    const auto builtIn = static_cast<Menu>(slot.builtIn);
    addContributedItems(menu, builtIn, MenuSection::Start, nextId, endId);
    addBuiltInItems(menu, slot.builtIn);
    addContributedItems(menu, builtIn, MenuSection::End, nextId, endId);
    return menu;
}

void MenuManager::addBuiltInItems(juce::PopupMenu& menu, int builtIn) {
    switch (builtIn) {
        case 0:  // File
        {
            menu.addItem(NewProject, tr("menu.file.new_project") + keyHint(CommandIDs::newProject),
                         true, false);
            menu.addSeparator();
            menu.addItem(OpenProject,
                         trEllipsis("menu.file.open_project") + keyHint(CommandIDs::openProject),
                         true, false);

            // Open Recent submenu
            {
                juce::PopupMenu recentMenu;
                auto recentPaths = Config::getInstance().getRecentProjects();
                if (recentPaths.empty()) {
                    // Section header, not addItem(0, ...). JUCE asserts on
                    // itemID 0 at juce_PopupMenu.cpp:1866 — it's reserved
                    // for "user dismissed". Section headers are the
                    // sanctioned non-clickable label form.
                    recentMenu.addSectionHeader(tr("menu.file.no_recent"));
                } else {
                    int idx = 0;
                    for (const auto& path : recentPaths) {
                        if (idx >= 10)
                            break;
                        auto name = juce::File(juce::String(path)).getFileNameWithoutExtension();
                        recentMenu.addItem(RecentProjectBase + idx, name, true, false);
                        ++idx;
                    }
                    recentMenu.addSeparator();
                    recentMenu.addItem(RecentProjectBase + 10, tr("menu.file.clear_recent"), true,
                                       false);
                }
                menu.addSubMenu(tr("menu.file.open_recent"), recentMenu);
            }

            menu.addItem(RecoverProject, trEllipsis("menu.file.recover_project"));
            menu.addItem(CloseProject,
                         tr("menu.file.close_project") + keyHint(CommandIDs::closeProject), true,
                         false);
            menu.addSeparator();
            menu.addItem(SaveProject,
                         tr("menu.file.save_project") + keyHint(CommandIDs::saveProject), true,
                         false);
            menu.addItem(SaveProjectAs,
                         trEllipsis("menu.file.save_project_as") +
                             keyHint(CommandIDs::saveProjectAs),
                         true, false);
            if (kUnreleasedFeatures)
                menu.addItem(CommitVersion,
                             trEllipsis("menu.file.commit_version") +
                                 keyHint(CommandIDs::commitVersion),
                             true, false);
            menu.addSeparator();
            menu.addItem(ProjectSettings,
                         trEllipsis("menu.file.project_settings") +
                             keyHint(CommandIDs::projectSettings),
                         true, false);
            menu.addItem(CollectFiles,
                         trEllipsis("menu.file.collect_files") + keyHint(CommandIDs::collectFiles),
                         true, false);
            menu.addSeparator();
            menu.addItem(ExportAudio,
                         trEllipsis("menu.file.export_audio") + keyHint(CommandIDs::exportAudio),
                         true, false);
            menu.addItem(
                ExportMidi,
                trEllipsis("action.export")
                        .replace("{0}", magda::technicalText(magda::TechnicalTextToken::Midi)) +
                    keyHint(CommandIDs::exportMidi),
                true, false);
            menu.addSeparator();
            menu.addItem(ImportDawProject,
                         trEllipsis("action.import")
                                 .replace("{0}", magda::technicalText(
                                                     magda::TechnicalTextToken::DawProject)) +
                             keyHint(CommandIDs::importDawProject),
                         true, false);
            menu.addItem(ExportDawProject,
                         trEllipsis("action.export")
                                 .replace("{0}", magda::technicalText(
                                                     magda::TechnicalTextToken::DawProject)) +
                             keyHint(CommandIDs::exportDawProject),
                         true, false);

#if !JUCE_MAC
            menu.addSeparator();
            menu.addItem(Quit, tr("menu.file.quit"), true, false);
#endif
            break;
        }

        case 1:  // Edit
        {
            // Get undo/redo state directly from UndoManager for accurate descriptions
            auto& undoManager = UndoManager::getInstance();
            bool canUndo = undoManager.canUndo();
            bool canRedo = undoManager.canRedo();

            // Build undo menu item with description
            juce::String undoText = tr("menu.edit.undo");
            if (canUndo) {
                juce::String desc = undoManager.getUndoDescription();
                if (desc.isNotEmpty()) {
                    undoText = tr("menu.edit.undo") + " " + desc;
                }
            }

            // Build redo menu item with description
            juce::String redoText = tr("menu.edit.redo");
            if (canRedo) {
                juce::String desc = undoManager.getRedoDescription();
                if (desc.isNotEmpty()) {
                    redoText = tr("menu.edit.redo") + " " + desc;
                }
            }

            // Shortcut hints come from the command manager (#1352), so they
            // track user remaps (#20) and render platform-correct on every OS.
            menu.addItem(Undo, undoText + keyHint(CommandIDs::undo), canUndo, false);
            menu.addItem(Redo, redoText + keyHint(CommandIDs::redo), canRedo, false);
            menu.addSeparator();
            menu.addItem(Cut, tr("menu.edit.cut") + keyHint(CommandIDs::cut), hasSelection_, false);
            menu.addItem(Copy, tr("menu.edit.copy") + keyHint(CommandIDs::copy), hasSelection_,
                         false);
            menu.addItem(Paste, tr("menu.edit.paste") + keyHint(CommandIDs::paste), true, false);
            menu.addItem(Duplicate, tr("menu.edit.duplicate") + keyHint(CommandIDs::duplicate),
                         hasSelection_, false);
            menu.addItem(DuplicateClipWithAutomation, "Duplicate Clip With Automation",
                         hasSelection_, false);
            menu.addItem(DuplicateClipWithoutAutomation, "Duplicate Clip Without Automation",
                         hasSelection_, false);
            menu.addItem(DuplicateClipAsGhost, "Duplicate Clip as Ghost", hasSelection_, false);
            menu.addItem(MakeClipUnique, "Make Clip Unique", hasSelection_, false);
            menu.addItem(Delete, tr("menu.edit.delete") + keyHint(CommandIDs::deleteCmd),
                         hasSelection_, false);
            menu.addSeparator();
            menu.addItem(SplitOrTrim, tr("menu.edit.split_trim") + keyHint(CommandIDs::splitOrTrim),
                         true, false);
            menu.addItem(SplitAllTracksAtCursor,
                         tr("menu.edit.split_all_tracks") +
                             keyHint(CommandIDs::splitAllTracksAtCursor),
                         true, false);
            menu.addItem(JoinClips, tr("menu.edit.join_clips") + keyHint(CommandIDs::joinClips),
                         hasSelection_, false);
            menu.addSeparator();
            menu.addItem(RenderClip, tr("menu.edit.render_clip") + keyHint(CommandIDs::renderClip),
                         hasSelection_, false);
            menu.addItem(RenderTimeSelection,
                         tr("menu.edit.render_time_selection") +
                             keyHint(CommandIDs::renderTimeSelection),
                         true, false);
            menu.addSeparator();
            menu.addItem(InsertTime, tr("menu.edit.insert_time") + keyHint(CommandIDs::insertTime),
                         true, false);
            menu.addItem(DuplicateTimeRange,
                         tr("menu.edit.duplicate_time_range") +
                             keyHint(CommandIDs::duplicateTimeRange),
                         true, false);
            menu.addItem(DuplicateLoopRange,
                         tr("menu.edit.duplicate_loop_range") +
                             keyHint(CommandIDs::duplicateLoopRange),
                         true, false);

            juce::PopupMenu rangeMenu;
            rangeMenu.addItem(CopyTimeRange,
                              tr("menu.edit.copy_time_range") + keyHint(CommandIDs::copyTimeRange),
                              true, false);
            rangeMenu.addItem(CutTimeRange,
                              tr("menu.edit.cut_time_range") + keyHint(CommandIDs::cutTimeRange),
                              true, false);
            rangeMenu.addItem(DeleteTimeRange,
                              tr("menu.edit.delete_time_range") +
                                  keyHint(CommandIDs::deleteTimeRange),
                              true, false);
            rangeMenu.addSeparator();
            rangeMenu.addItem(CopyLoopRange,
                              tr("menu.edit.copy_loop_range") + keyHint(CommandIDs::copyLoopRange),
                              true, false);
            rangeMenu.addItem(CutLoopRange,
                              tr("menu.edit.cut_loop_range") + keyHint(CommandIDs::cutLoopRange),
                              true, false);
            rangeMenu.addItem(DeleteLoopRange,
                              tr("menu.edit.delete_loop_range") +
                                  keyHint(CommandIDs::deleteLoopRange),
                              true, false);
            rangeMenu.addSeparator();
            rangeMenu.addItem(PasteRipple,
                              tr("menu.edit.paste_ripple") + keyHint(CommandIDs::pasteRipple), true,
                              false);
            menu.addSubMenu(tr("menu.edit.range_editing"), rangeMenu);

            menu.addSeparator();
            menu.addItem(SelectAll, tr("menu.edit.select_all") + keyHint(CommandIDs::selectAll),
                         true, false);
#if !JUCE_MAC
            menu.addSeparator();
            menu.addItem(Preferences, settingsItemText(), true, false);
#endif
            break;
        }

        case 2:  // View
        {
            menu.addItem(ShowTrackManager, trEllipsis("menu.view.track_manager"), true, false);
            menu.addSeparator();
            bool headersOnRight = Config::getInstance().getScrollbarOnLeft();
            menu.addItem(ToggleScrollbarPosition, tr("menu.view.headers_right"), true,
                         headersOnRight);
            menu.addSeparator();
            menu.addItem(ZoomIn, tr("menu.view.zoom_in") + keyHint(CommandIDs::zoomIn), true,
                         false);
            menu.addItem(ZoomOut, tr("menu.view.zoom_out") + keyHint(CommandIDs::zoomOut), true,
                         false);
            menu.addItem(ZoomToFit, tr("menu.view.zoom_to_fit"), true, false);
            menu.addItem(ZoomLoopToFit, tr("menu.view.zoom_loop"), true, false);
            menu.addItem(ZoomSelectionToFit, tr("menu.view.zoom_selection"), true, false);
            menu.addSeparator();
            menu.addItem(ToggleFullscreen, tr("menu.view.fullscreen"), true, false);
            break;
        }

        case 3:  // Transport
        {
            menu.addItem(Play, isPlaying_ ? tr("menu.transport.pause") : tr("menu.transport.play"),
                         true, false);
            menu.addItem(Stop, tr("menu.transport.stop"), true, false);
            menu.addItem(Record, tr("menu.transport.record"), true, isRecording_);
            menu.addSeparator();
            menu.addItem(ToggleLoop, tr("menu.transport.loop"), true, isLooping_);
            menu.addSeparator();
            menu.addItem(GoToStart, tr("menu.transport.go_to_start"), true, false);
            menu.addItem(GoToEnd, tr("menu.transport.go_to_end"), true, false);
            menu.addSeparator();
            menu.addItem(AddMarker, "Add Marker" + keyHint(CommandIDs::addMarker), true, false);
            menu.addItem(GoToPreviousMarker,
                         "Previous Marker" + keyHint(CommandIDs::goToPreviousMarker), true, false);
            menu.addItem(GoToNextMarker, "Next Marker" + keyHint(CommandIDs::goToNextMarker), true,
                         false);
            menu.addSeparator();
            menu.addItem(CaptureRecentAudio,
                         "Recent Capture" + keyHint(CommandIDs::captureRecentAudio), true, false);
            break;
        }

        case 4:  // Track
        {
            menu.addItem(AddTrack, tr("menu.track.add_track") + keyHint(CommandIDs::newAudioTrack),
                         true, false);
            menu.addItem(AddGroupTrack,
                         tr("menu.track.add_group") + keyHint(CommandIDs::newMidiTrack), true,
                         false);
            menu.addItem(AddAuxTrack, tr("menu.track.add_aux"), true, false);
            // Chord track is a singleton - disable once one already exists.
            menu.addItem(AddChordTrack, tr("menu.track.add_chord"),
                         !TrackManager::getInstance().hasChordTrack(), false);
            menu.addItem(AddSeparatorTrack, tr("menu.track.add_separator"), true, false);
            menu.addSeparator();
            menu.addItem(DeleteTrack, tr("menu.track.delete") + keyHint(CommandIDs::deleteCmd),
                         true, false);
            menu.addItem(DuplicateTrack,
                         tr("menu.track.duplicate") + keyHint(CommandIDs::duplicate), true, false);
            menu.addItem(DuplicateTrackNoContent,
                         tr("menu.track.duplicate_no_content") +
                             keyHint(CommandIDs::duplicateTrackNoContent),
                         true, false);
            menu.addItem(DuplicateTrackContentOnly,
                         tr("menu.track.duplicate_content_only") +
                             keyHint(CommandIDs::duplicateTrackContentOnly),
                         true, false);
            menu.addSeparator();
            menu.addItem(MuteTrack,
                         tr("menu.track.mute") + keyHint(CommandIDs::toggleMuteSelectedTracks),
                         true, false);
            menu.addItem(SoloTrack,
                         tr("menu.track.solo") + keyHint(CommandIDs::toggleSoloSelectedTracks),
                         true, false);
            break;
        }

        case 5:  // Window
        {
            menu.addItem(Minimize, tr("menu.window.minimize"), true, false);
            menu.addItem(Zoom, tr("menu.window.zoom"), true, false);
            menu.addSeparator();
            menu.addItem(BringAllToFront, tr("menu.window.bring_to_front"), true, false);
            break;
        }

        case 6:  // Help
        {
            menu.addItem(OpenManual, tr("menu.help.manual"), true, false);
            menu.addItem(CheckForUpdates, trEllipsis("menu.help.check_updates"), true, false);
            menu.addSeparator();
            menu.addItem(
                About,
                tr("menu.help.about")
                    .replace("{0}", magda::technicalText(magda::TechnicalTextToken::Magda)),
                true, false);
            break;
        }

        default:
            break;
    }
}

void MenuManager::menuItemSelected(int menuItemID, int topLevelMenuIndex) {
    if (menuItemID >= kContributedBase) {
        // A copy: the action may refresh the bar, which rebuilds the table it came from.
        const auto found = contributedActions_.find(menuItemID);
        if (found != contributedActions_.end() && found->second) {
            const auto action = found->second;
            action();
        }
        return;
    }

    switch (menuItemID) {
        // File menu
        case NewProject:
            invokeApplicationCommand(CommandIDs::newProject);
            break;
        case OpenProject:
            invokeApplicationCommand(CommandIDs::openProject);
            break;
        case RecoverProject:
            if (callbacks_.onRecoverProject)
                callbacks_.onRecoverProject();
            break;
        case CloseProject:
            invokeApplicationCommand(CommandIDs::closeProject);
            break;
        case SaveProject:
            invokeApplicationCommand(CommandIDs::saveProject);
            break;
        case SaveProjectAs:
            invokeApplicationCommand(CommandIDs::saveProjectAs);
            break;
        case CommitVersion:
            invokeApplicationCommand(CommandIDs::commitVersion);
            break;
        case ProjectSettings:
            invokeApplicationCommand(CommandIDs::projectSettings);
            break;
        case CollectFiles:
            invokeApplicationCommand(CommandIDs::collectFiles);
            break;
        case ExportAudio:
            invokeApplicationCommand(CommandIDs::exportAudio);
            break;
        case ExportMidi:
            invokeApplicationCommand(CommandIDs::exportMidi);
            break;
        case ImportDawProject:
            invokeApplicationCommand(CommandIDs::importDawProject);
            break;
        case ExportDawProject:
            invokeApplicationCommand(CommandIDs::exportDawProject);
            break;
        case Quit:
            // Quit stays on the application-owned path so the macOS app menu
            // remains its single command source.
            if (callbacks_.onQuit)
                callbacks_.onQuit();
            break;

        // Edit menu
        case Undo:
            if (callbacks_.onUndo)
                callbacks_.onUndo();
            break;
        case Redo:
            if (callbacks_.onRedo)
                callbacks_.onRedo();
            break;
        case Cut:
            if (callbacks_.onCut)
                callbacks_.onCut();
            break;
        case Copy:
            if (callbacks_.onCopy)
                callbacks_.onCopy();
            break;
        case Paste:
            if (callbacks_.onPaste)
                callbacks_.onPaste();
            break;
        case Duplicate:
            if (callbacks_.onDuplicate)
                callbacks_.onDuplicate();
            break;
        case DuplicateClipWithAutomation:
            if (callbacks_.onDuplicateClipWithAutomation)
                callbacks_.onDuplicateClipWithAutomation();
            break;
        case DuplicateClipWithoutAutomation:
            if (callbacks_.onDuplicateClipWithoutAutomation)
                callbacks_.onDuplicateClipWithoutAutomation();
            break;
        case DuplicateClipAsGhost:
            if (callbacks_.onDuplicateClipAsGhost)
                callbacks_.onDuplicateClipAsGhost();
            break;
        case MakeClipUnique:
            if (callbacks_.onMakeClipUnique)
                callbacks_.onMakeClipUnique();
            break;
        case Delete:
            if (callbacks_.onDelete)
                callbacks_.onDelete();
            break;
        case SplitOrTrim:
            if (callbacks_.onSplitOrTrim)
                callbacks_.onSplitOrTrim();
            break;
        case JoinClips:
            if (callbacks_.onJoinClips)
                callbacks_.onJoinClips();
            break;
        case RenderClip:
            if (callbacks_.onRenderClip)
                callbacks_.onRenderClip();
            break;
        case RenderTimeSelection:
            if (callbacks_.onRenderTimeSelection)
                callbacks_.onRenderTimeSelection();
            break;
        case InsertTime:
            if (callbacks_.onInsertTime)
                callbacks_.onInsertTime();
            break;
        case DuplicateTimeRange:
            if (callbacks_.onDuplicateTimeRange)
                callbacks_.onDuplicateTimeRange();
            break;
        case DuplicateLoopRange:
            if (callbacks_.onDuplicateLoopRange)
                callbacks_.onDuplicateLoopRange();
            break;
        case SplitAllTracksAtCursor:
            if (callbacks_.onSplitAllTracksAtCursor)
                callbacks_.onSplitAllTracksAtCursor();
            break;
        case CopyTimeRange:
            if (callbacks_.onCopyTimeRange)
                callbacks_.onCopyTimeRange();
            break;
        case CutTimeRange:
            if (callbacks_.onCutTimeRange)
                callbacks_.onCutTimeRange();
            break;
        case DeleteTimeRange:
            if (callbacks_.onDeleteTimeRange)
                callbacks_.onDeleteTimeRange();
            break;
        case CopyLoopRange:
            if (callbacks_.onCopyLoopRange)
                callbacks_.onCopyLoopRange();
            break;
        case CutLoopRange:
            if (callbacks_.onCutLoopRange)
                callbacks_.onCutLoopRange();
            break;
        case DeleteLoopRange:
            if (callbacks_.onDeleteLoopRange)
                callbacks_.onDeleteLoopRange();
            break;
        case PasteRipple:
            if (callbacks_.onPasteRipple)
                callbacks_.onPasteRipple();
            break;
        case SelectAll:
            if (callbacks_.onSelectAll)
                callbacks_.onSelectAll();
            break;
        case Preferences:
            invokeApplicationCommand(CommandIDs::openPreferences);
            break;

        // View menu
        case ToggleLeftPanel:
            if (callbacks_.onToggleLeftPanel)
                callbacks_.onToggleLeftPanel(!leftPanelVisible_);
            break;
        case ToggleRightPanel:
            if (callbacks_.onToggleRightPanel)
                callbacks_.onToggleRightPanel(!rightPanelVisible_);
            break;
        case ToggleBottomPanel:
            if (callbacks_.onToggleBottomPanel)
                callbacks_.onToggleBottomPanel(!bottomPanelVisible_);
            break;
        case ZoomIn:
            if (callbacks_.onZoomIn)
                callbacks_.onZoomIn();
            break;
        case ZoomOut:
            if (callbacks_.onZoomOut)
                callbacks_.onZoomOut();
            break;
        case ZoomToFit:
            if (callbacks_.onZoomToFit)
                callbacks_.onZoomToFit();
            break;
        case ZoomLoopToFit:
            if (callbacks_.onZoomLoopToFit)
                callbacks_.onZoomLoopToFit();
            break;
        case ZoomSelectionToFit:
            if (callbacks_.onZoomSelectionToFit)
                callbacks_.onZoomSelectionToFit();
            break;
        case ToggleFullscreen:
            if (callbacks_.onToggleFullscreen)
                callbacks_.onToggleFullscreen();
            break;
        case ShowTrackManager:
            if (callbacks_.onShowTrackManager)
                callbacks_.onShowTrackManager();
            break;
        case ToggleScrollbarPosition:
            if (callbacks_.onToggleScrollbarPosition)
                callbacks_.onToggleScrollbarPosition();
            break;

        // Transport menu
        case Play:
            if (callbacks_.onPlay)
                callbacks_.onPlay();
            break;
        case Stop:
            if (callbacks_.onStop)
                callbacks_.onStop();
            break;
        case Record:
            if (callbacks_.onRecord)
                callbacks_.onRecord();
            break;
        case ToggleLoop:
            if (callbacks_.onToggleLoop)
                callbacks_.onToggleLoop();
            break;
        case GoToStart:
            if (callbacks_.onGoToStart)
                callbacks_.onGoToStart();
            break;
        case GoToEnd:
            if (callbacks_.onGoToEnd)
                callbacks_.onGoToEnd();
            break;
        case AddMarker:
            if (callbacks_.onAddMarker)
                callbacks_.onAddMarker();
            break;
        case CaptureRecentAudio:
            if (callbacks_.onCaptureRecentAudio)
                callbacks_.onCaptureRecentAudio();
            break;
        case GoToPreviousMarker:
            if (callbacks_.onGoToPreviousMarker)
                callbacks_.onGoToPreviousMarker();
            break;
        case GoToNextMarker:
            if (callbacks_.onGoToNextMarker)
                callbacks_.onGoToNextMarker();
            break;

        // Track menu
        case AddTrack:
            if (callbacks_.onAddTrack)
                callbacks_.onAddTrack();
            break;
        case AddGroupTrack:
            if (callbacks_.onAddGroupTrack)
                callbacks_.onAddGroupTrack();
            break;
        case AddAuxTrack:
            if (callbacks_.onAddAuxTrack)
                callbacks_.onAddAuxTrack();
            break;
        case AddChordTrack:
            if (callbacks_.onAddChordTrack)
                callbacks_.onAddChordTrack();
            break;
        case AddSeparatorTrack:
            if (callbacks_.onAddSeparatorTrack)
                callbacks_.onAddSeparatorTrack();
            break;
        case DeleteTrack:
            if (callbacks_.onDeleteTrack)
                callbacks_.onDeleteTrack();
            break;
        case DuplicateTrack:
            if (callbacks_.onDuplicateTrack)
                callbacks_.onDuplicateTrack();
            break;
        case DuplicateTrackNoContent:
            if (callbacks_.onDuplicateTrackNoContent)
                callbacks_.onDuplicateTrackNoContent();
            break;
        case DuplicateTrackContentOnly:
            if (callbacks_.onDuplicateTrackContentOnly)
                callbacks_.onDuplicateTrackContentOnly();
            break;
        case MuteTrack:
            if (callbacks_.onMuteTrack)
                callbacks_.onMuteTrack();
            break;
        case SoloTrack:
            if (callbacks_.onSoloTrack)
                callbacks_.onSoloTrack();
            break;

        // Window menu
        case Minimize:
            if (callbacks_.onMinimize)
                callbacks_.onMinimize();
            break;
        case Zoom:
            if (callbacks_.onZoom)
                callbacks_.onZoom();
            break;
        case BringAllToFront:
            if (callbacks_.onBringAllToFront)
                callbacks_.onBringAllToFront();
            break;

        // Help menu
        case ShowHelp:
            if (callbacks_.onShowHelp)
                callbacks_.onShowHelp();
            break;
        case OpenManual:
            if (callbacks_.onOpenManual)
                callbacks_.onOpenManual();
            break;
        case CheckForUpdates:
            if (callbacks_.onCheckForUpdates)
                callbacks_.onCheckForUpdates();
            break;
        case About:
            if (callbacks_.onAbout)
                callbacks_.onAbout();
            break;

        default:
            // Recent projects (IDs 150-159)
            if (menuItemID >= RecentProjectBase && menuItemID < RecentProjectBase + 10) {
                int idx = menuItemID - RecentProjectBase;
                auto recentPaths = Config::getInstance().getRecentProjects();
                if (idx < static_cast<int>(recentPaths.size()) && callbacks_.onOpenRecentProject) {
                    callbacks_.onOpenRecentProject(juce::String(recentPaths[idx]));
                }
            }
            // Clear Recent Projects (ID 160)
            else if (menuItemID == RecentProjectBase + 10) {
                Config::getInstance().clearRecentProjects();
                Config::getInstance().save();
                menuItemsChanged();
            }
            break;
    }
}

}  // namespace magda
