// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ClipInfo.hpp"
#include "ClipManager.hpp"
#include "ClipStateCapture.hpp"

namespace magda {

class AddChordAnnotationCommand : public ClipEditCommand {
  public:
    AddChordAnnotationCommand(ClipId clipId, ClipInfo::ChordAnnotation annotation)
        : ClipEditCommand(clipId), clipId_(clipId), annotation_(std::move(annotation)) {}

    void apply() override {
        auto& cm = ClipManager::getInstance();
        if (auto* clip = cm.getClip(clipId_)) {
            insertedIndex_ = clip->chordAnnotations.size();
        }
        cm.addChordAnnotation(clipId_, annotation_);
        executed_ = true;
    }

    void undo() override {
        if (executed_) {
            ClipManager::getInstance().removeChordAnnotation(clipId_, insertedIndex_);
        }
    }

    juce::String getDescription() const override {
        return "Add Chord Annotation";
    }
    bool didMutate() const override {
        return changedClips();
    }

  private:
    ClipId clipId_;
    ClipInfo::ChordAnnotation annotation_;
    size_t insertedIndex_ = 0;
    bool executed_ = false;
};

class RemoveChordAnnotationCommand : public ClipEditCommand {
  public:
    RemoveChordAnnotationCommand(ClipId clipId, size_t index)
        : ClipEditCommand(clipId), clipId_(clipId), index_(index) {}

    void apply() override {
        auto& cm = ClipManager::getInstance();
        if (auto* clip = cm.getClip(clipId_)) {
            if (index_ < clip->chordAnnotations.size()) {
                removedAnnotation_ = clip->chordAnnotations[index_];
                captured_ = true;
            }
        }
        cm.removeChordAnnotation(clipId_, index_);
    }

    void undo() override {
        if (captured_) {
            auto& cm = ClipManager::getInstance();
            if (auto* clip = cm.getClip(clipId_)) {
                auto pos =
                    clip->chordAnnotations.begin() +
                    static_cast<ptrdiff_t>(juce::jmin(index_, clip->chordAnnotations.size()));
                clip->chordAnnotations.insert(pos, removedAnnotation_);
                cm.forceNotifyClipPropertyChanged(clipId_);
            }
        }
    }

    juce::String getDescription() const override {
        return "Remove Chord Annotation";
    }
    bool didMutate() const override {
        return changedClips();
    }

  private:
    ClipId clipId_;
    size_t index_;
    ClipInfo::ChordAnnotation removedAnnotation_;
    bool captured_ = false;
};

class ClearChordAnnotationsCommand : public ClipEditCommand {
  public:
    explicit ClearChordAnnotationsCommand(ClipId clipId)
        : ClipEditCommand(clipId), clipId_(clipId) {}

    void apply() override {
        auto& cm = ClipManager::getInstance();
        if (auto* clip = cm.getClip(clipId_)) {
            removedAnnotations_ = clip->chordAnnotations;
        }
        cm.clearChordAnnotations(clipId_);
    }

    void undo() override {
        auto& cm = ClipManager::getInstance();
        if (auto* clip = cm.getClip(clipId_)) {
            clip->chordAnnotations = removedAnnotations_;
            cm.forceNotifyClipPropertyChanged(clipId_);
        }
    }

    juce::String getDescription() const override {
        return "Clear Chord Annotations";
    }
    bool didMutate() const override {
        return changedClips();
    }

  private:
    ClipId clipId_;
    std::vector<ClipInfo::ChordAnnotation> removedAnnotations_;
};

}  // namespace magda
