// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackRoleIcon.hpp"

#include <BinaryData.h>

#include <algorithm>

#include "../../themes/ActiveTheme.hpp"
#include "core/StringTable.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/UndoManager.hpp"

namespace magda {

namespace {

/** @brief One submenu of the role menu, drawn with one of its roles' icons. */
struct Category {
    const char* nameKey;
    TrackRole icon;
    std::vector<TrackRole> roles;
};

const std::vector<Category>& categories() {
    using enum TrackRole;
    static const std::vector<Category> all{
        {"tracks.role.group.drums",
         Drums,
         {Kick, Snare, Clap, HiHat, Cymbal, Tom, Overheads, Room, Percussion, HandDrums, Timpani,
          Shaker, Break, Drums}},
        {"tracks.role.group.instruments",
         Keys,
         {Piano, ElectricPiano, Keys, Organ, ElectricGuitar, AcousticGuitar, ElectricBass,
          Contrabass, Bells, Mallets, Strings, Violin, Viola, Cello, Harp, Brass, Woodwinds}},
        {"tracks.role.group.synth",
         Synth,
         {Sub, MidBass, Bass808, Reese, Acid, Growl, PluckBass, Synth, Modular, Granular, Lead, Pad,
          Pluck, Arp, Chords}},
        {"tracks.role.group.vocals", LeadVocal, {LeadVocal, BackingVocals, Choir, VocalChop}},
        {"tracks.role.group.fx", Fx, {Fx, Riser, Impact, Atmos, Texture, Noise, Sample}},
    };
    return all;
}

}  // namespace

std::unique_ptr<juce::Drawable> createTrackRoleDrawable(TrackRole role) {
    if (role == TrackRole::None)
        return nullptr;
    // assets/icons/roles/role_<id>.svg, the id's dashes as underscores.
    const auto id = trackRoleId(role);
    const auto resource =
        "role_" + juce::String(id.data(), id.size()).replaceCharacter('-', '_') + "_svg";
    int size = 0;
    const auto* data = BinaryData::getNamedResource(resource.toRawUTF8(), size);
    if (data == nullptr)
        return nullptr;
    auto drawable = juce::Drawable::createFromImageData(data, static_cast<size_t>(size));
    if (drawable)
        ActiveTheme::applyToSvgIcon(*drawable);
    return drawable;
}

juce::String trackRoleDisplayName(TrackRole role) {
    return tr("tracks.role." +
              juce::String(std::string(trackRoleId(role))).replaceCharacter('-', '_'));
}

TrackRoleIcon::TrackRoleIcon() {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setRepaintsOnMouseActivity(true);
}

void TrackRoleIcon::setTrack(TrackId trackId, TrackRole role) {
    trackId_ = trackId;
    setTooltip(role == TrackRole::None ? tr("tracks.role.tooltip") : trackRoleDisplayName(role));
    if (role == role_)
        return;
    role_ = role;
    drawable_ = createTrackRoleDrawable(role);
    repaint();
}

void TrackRoleIcon::paint(juce::Graphics& g) {
    const auto area = getLocalBounds().toFloat().reduced(1.0f);
    const auto side = std::min(area.getWidth(), area.getHeight());
    const auto box = area.withSizeKeepingCentre(side, side);
    if (drawable_) {
        drawable_->drawWithin(g, box, juce::RectanglePlacement::centred, 1.0f);
        return;
    }
    if (!alwaysShowsEmptySlot_ && !isMouseOver())
        return;
    // An empty slot shows where to click.
    juce::Path ring;
    ring.addEllipse(box.reduced(0.5f));
    juce::Path dashed;
    const float dashes[] = {2.0f, 2.0f};
    juce::PathStrokeType(1.0f).createDashedStroke(dashed, ring, dashes, 2);
    g.setColour(ActiveTheme::getColour(ActiveTheme::ICON_SUBTLE));
    g.fillPath(dashed);
}

void TrackRoleIcon::mouseEnter(const juce::MouseEvent&) {
    repaint();
}

void TrackRoleIcon::mouseExit(const juce::MouseEvent&) {
    repaint();
}

void TrackRoleIcon::mouseUp(const juce::MouseEvent& e) {
    if (e.mouseWasClicked() && trackId_ != INVALID_TRACK_ID)
        showMenu();
}

void TrackRoleIcon::lookAndFeelChanged() {
    drawable_ = createTrackRoleDrawable(role_);
    repaint();
}

void TrackRoleIcon::showMenu() {
    juce::PopupMenu menu;
    const auto itemId = [](TrackRole role) { return static_cast<int>(role) + 1; };
    menu.addItem(juce::PopupMenu::Item(trackRoleDisplayName(TrackRole::None))
                     .setID(itemId(TrackRole::None))
                     .setTicked(role_ == TrackRole::None));
    menu.addSeparator();
    for (const auto& category : categories()) {
        juce::PopupMenu sub;
        for (const auto role : category.roles)
            sub.addItem(juce::PopupMenu::Item(trackRoleDisplayName(role))
                            .setID(itemId(role))
                            .setTicked(role_ == role)
                            .setImage(createTrackRoleDrawable(role)));
        const bool holdsCurrent = std::ranges::find(category.roles, role_) != category.roles.end();
        menu.addSubMenu(tr(category.nameKey), sub, true, createTrackRoleDrawable(category.icon),
                        holdsCurrent);
    }

    const auto trackId = trackId_;
    const auto current = role_;
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [trackId, current](int choice) {
                           if (choice <= 0)
                               return;
                           const auto role = static_cast<TrackRole>(choice - 1);
                           if (role != current)
                               UndoManager::getInstance().executeCommand(
                                   std::make_unique<SetTrackRoleCommand>(trackId, role));
                       });
}

}  // namespace magda
