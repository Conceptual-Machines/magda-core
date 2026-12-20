// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipStateCapture.hpp"

#include <algorithm>
#include <map>

#include "../project/serialization/ProjectSerializer.hpp"
#include "ClipManager.hpp"
#include "SourceRestore.hpp"

namespace magda {

namespace {

struct Serialized {
    juce::var state;
    juce::String text;
};

std::map<ClipId, Serialized> serialize(const std::vector<ClipInfo>& clips) {
    std::map<ClipId, Serialized> out;
    for (const auto& clip : clips) {
        auto state = ProjectSerializer::serializeClipInfo(clip);
        auto text = juce::JSON::toString(state, true);
        out.emplace(clip.id, Serialized{std::move(state), std::move(text)});
    }
    return out;
}

/// One clips.applyStates call taking @p from to @p to; empty when they match.
std::optional<EditOperation> transition(const std::map<ClipId, Serialized>& from,
                                        const std::map<ClipId, Serialized>& to) {
    juce::Array<juce::var> states;
    juce::Array<juce::var> remove;
    for (const auto& [id, clip] : to) {
        const auto found = from.find(id);
        if (found == from.end() || found->second.text != clip.text)
            states.add(clip.state);
    }
    for (const auto& [id, clip] : from)
        if (!to.contains(id))
            remove.add(id);
    if (states.isEmpty() && remove.isEmpty())
        return std::nullopt;
    return EditOperation{"clips.applyStates", editParams({{"states", states}, {"remove", remove}})};
}

}  // namespace

ClipStateCapture::ClipStateCapture(ClipId clipId) {
    watchClip(clipId);
}

void ClipStateCapture::watchClip(ClipId clipId) {
    if (clipId != INVALID_CLIP_ID && !std::ranges::contains(clipIds_, clipId))
        clipIds_.push_back(clipId);
}

void ClipStateCapture::watchTrack(TrackId trackId) {
    if (trackId != INVALID_TRACK_ID && !std::ranges::contains(trackIds_, trackId))
        trackIds_.push_back(trackId);
}

void ClipStateCapture::watchTracks(const std::vector<TrackId>& trackIds) {
    if (trackIds.empty())
        watchAll();
    for (const auto trackId : trackIds)
        watchTrack(trackId);
}

void ClipStateCapture::watchAll() {
    all_ = true;
}

std::vector<ClipInfo> ClipStateCapture::read() const {
    auto& manager = ClipManager::getInstance();
    std::vector<ClipId> ids = clipIds_;
    if (all_)
        for (const auto& clip : manager.getClips())
            ids.push_back(clip.id);
    for (const auto trackId : trackIds_)
        for (const auto id : manager.getClipsOnTrack(trackId))
            ids.push_back(id);
    for (std::size_t index = 0, count = ids.size(); index < count; ++index)
        for (const auto sibling : manager.getLinkGroupSiblings(ids[index]))
            ids.push_back(sibling);
    std::ranges::sort(ids);
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    std::vector<ClipInfo> clips;
    for (const auto id : ids)
        if (const auto* clip = manager.getClip(id))
            clips.push_back(*clip);
    return clips;
}

void ClipStateCapture::captureBefore() {
    if (before_)
        return;
    before_ = read();
    // A sibling that leaves the group stays watched, so it is not taken for deleted.
    for (const auto& clip : *before_)
        watchClip(clip.id);
}

void ClipStateCapture::captureAfter() {
    after_ = read();
    afterCaptured_ = true;
}

namespace {

/// The clips of @p to that are new or differ from @p from.
std::vector<ClipInfo> changedClips(const std::vector<ClipInfo>& from,
                                   const std::vector<ClipInfo>& to) {
    const auto previous = serialize(from);
    std::vector<ClipInfo> changed;
    for (const auto& clip : to)
        if (const auto found = previous.find(clip.id);
            found == previous.end() ||
            found->second.text !=
                juce::JSON::toString(ProjectSerializer::serializeClipInfo(clip), true))
            changed.push_back(clip);
    return changed;
}

/// Set the clips of @p to that differ from @p from, and delete the ones @p to lacks.
void restoreClips(const std::vector<ClipInfo>& from, const std::vector<ClipInfo>& to) {
    const auto states = changedClips(from, to);
    std::vector<ClipId> remove;
    for (const auto& clip : from)
        if (!std::ranges::contains(to, clip.id, &ClipInfo::id))
            remove.push_back(clip.id);
    applyClipStates(states, remove);
}

}  // namespace

void ClipStateCapture::restoreBefore() const {
    restoreClips(after_, *before_);
}

void ClipStateCapture::restoreAfter() const {
    restoreClips(*before_, after_);
}

void ClipStateCapture::adoptAfter(const ClipStateCapture& later) {
    after_ = later.after_;
}

bool ClipStateCapture::changed() const {
    const auto edit = form();
    return edit && !edit->forward.empty();
}

std::optional<EditForm> ClipStateCapture::form() const {
    if (!before_)
        return std::nullopt;
    return clipStatesForm(*before_, after_);
}

std::optional<EditForm> ClipStateCapture::formWithSources() const {
    if (!before_)
        return std::nullopt;
    return clipStatesWithSourcesForm(*before_, after_);
}

EditForm clipStatesWithSourcesForm(const std::vector<ClipInfo>& before,
                                   const std::vector<ClipInfo>& after) {
    auto states = clipStatesForm(before, after);
    if (states.forward.empty())
        return states;
    EditForm form;
    if (auto pooled = sourcesRestoreOperation(changedClips(before, after)))
        form.forward.push_back(std::move(*pooled));
    form.append(std::move(states));
    return form;
}

EditForm clipStatesForm(const std::vector<ClipInfo>& beforeClips,
                        const std::vector<ClipInfo>& afterClips) {
    const auto before = serialize(beforeClips);
    const auto after = serialize(afterClips);
    EditForm form;
    if (auto forward = transition(before, after))
        form.forward.push_back(std::move(*forward));
    if (auto inverse = transition(after, before))
        form.inverse.push_back(std::move(*inverse));
    return form;
}

void MidiEventCapture::watch(ClipId clipId) {
    if (clipId != INVALID_CLIP_ID && !std::ranges::contains(clipIds_, clipId))
        clipIds_.push_back(clipId);
}

MidiEventCapture::States MidiEventCapture::read() const {
    States states;
    for (const auto id : clipIds_)
        if (const auto* clip = ClipManager::getInstance().getClip(id); clip && clip->isMidi())
            states.emplace_back(id, clip->midiEventState());
    return states;
}

void MidiEventCapture::captureBefore() {
    if (!before_)
        before_ = read();
}

void MidiEventCapture::captureAfter() {
    after_ = read();
}

void MidiEventCapture::adoptAfter(const MidiEventCapture& later) {
    after_ = later.after_;
}

std::optional<EditForm> MidiEventCapture::form() const {
    if (!before_)
        return std::nullopt;
    EditForm form;
    for (const auto& [id, after] : after_) {
        const auto before = std::ranges::find(*before_, id, &States::value_type::first);
        if (before == before_->end() || before->second == after)
            continue;
        // Undo keeps ids allocated, so the inverse does not lower the counter.
        auto restored = before->second;
        restored.nextEventId = std::max(restored.nextEventId, after.nextEventId);
        form.forward.push_back(setMidiEventsOperation(id, after));
        form.inverse.insert(form.inverse.begin(), setMidiEventsOperation(id, restored));
    }
    return form;
}

EditOperation setMidiEventsOperation(ClipId clipId, const MidiEventState& state) {
    return {"clips.setMidiEvents",
            editParams({{"clipId", clipId},
                        {"events", ProjectSerializer::serializeMidiEventState(state)}})};
}

void applyClipStates(const std::vector<ClipInfo>& states, const std::vector<ClipId>& remove) {
    auto& manager = ClipManager::getInstance();
    // A clip that changes slot or group is deleted and restored, the rest replaced in place.
    // Every delete runs first so a swap finds its slot free, and the replaces before the
    // restores so a restored link-group member adopts its group's new content.
    std::vector<const ClipInfo*> inPlace;
    std::vector<const ClipInfo*> restored;
    for (const auto& state : states) {
        const auto* current = manager.getClip(state.id);
        const bool stays = current != nullptr && current->trackId == state.trackId &&
                           current->view == state.view && current->sceneIndex == state.sceneIndex &&
                           current->linkGroupId == state.linkGroupId;
        (stays ? inPlace : restored).push_back(&state);
    }
    for (const auto id : remove)
        manager.deleteClip(id);
    for (const auto* state : restored)
        manager.deleteClip(state->id);
    for (const auto* state : inPlace)
        manager.replaceClipState(*state);
    for (const auto* state : restored)
        manager.restoreClip(*state);
    if (!remove.empty() || !restored.empty())
        manager.forceNotifyClipsChanged();
}

ApplyClipStatesCommand::ApplyClipStatesCommand(std::vector<ClipInfo> states,
                                               std::vector<ClipId> remove)
    : states_(std::move(states)), remove_(std::move(remove)) {
    for (const auto& state : states_)
        capture_.watchClip(state.id);
    for (const auto id : remove_)
        capture_.watchClip(id);
}

void ApplyClipStatesCommand::execute() {
    auto& manager = ClipManager::getInstance();
    if (before_.empty() && created_.empty()) {
        for (const auto& state : states_) {
            if (const auto* clip = manager.getClip(state.id))
                before_.push_back(*clip);
            else
                created_.push_back(state.id);
        }
        for (const auto id : remove_)
            if (const auto* clip = manager.getClip(id))
                before_.push_back(*clip);
    }
    capture_.captureBefore();
    applyClipStates(states_, remove_);
    capture_.captureAfter();
}

void ApplyClipStatesCommand::undo() {
    applyClipStates(before_, created_);
}

}  // namespace magda
