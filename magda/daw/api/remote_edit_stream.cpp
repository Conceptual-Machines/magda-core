// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_edit_stream.hpp"

#include <juce_events/juce_events.h>

#include <utility>

namespace magda::remote {

namespace {

double nowMs() {
    return juce::Time::getMillisecondCounterHiRes();
}

EditStep stepFrom(EditStep::Kind kind, const UndoManager::HistoryEvent& event) {
    EditStep step;
    step.revision = event.stamp;
    step.kind = kind;
    step.name = event.description;
    step.author = event.author;
    return step;
}

/// Reads the command's form now; an undo runs the form backwards.
void fillOperations(EditStep& step, const UndoableCommand& command) {
    const auto form = command.editForm();
    step.reproducible = form.has_value();
    step.operations.clear();
    step.inverse.clear();
    if (form) {
        const bool undoing = step.kind == EditStep::Kind::Undo;
        step.operations = undoing ? form->inverse : form->forward;
        step.inverse = undoing ? form->forward : form->inverse;
    }
}

/// Reads the scope while the objects the command touched are still in the project.
EditScope scopeOf(const UndoableCommand& command) {
    const auto form = command.editForm();
    return form ? editScope(form->forward, form->inverse) : EditScope{};
}

}  // namespace

const char* toString(EditStep::Kind kind) {
    switch (kind) {
        case EditStep::Kind::Do:
            return "do";
        case EditStep::Kind::Undo:
            return "undo";
        case EditStep::Kind::Redo:
            return "redo";
    }
    return "do";
}

juce::var toJson(const std::vector<EditOperation>& operations) {
    juce::Array<juce::var> out;
    for (const auto& operation : operations) {
        auto* object = new juce::DynamicObject();
        object->setProperty("method", operation.method);
        object->setProperty("params", operation.params);
        out.add(juce::var(object));
    }
    return out;
}

juce::var toJson(const EditStep& step, const juce::String& caller) {
    const auto revision = [](std::optional<Revision> value) {
        return value ? juce::var(static_cast<juce::int64>(*value)) : juce::var();
    };
    auto* object = new juce::DynamicObject();
    object->setProperty("revision", static_cast<juce::int64>(step.revision));
    object->setProperty("kind", toString(step.kind));
    object->setProperty("name", step.name);
    object->setProperty("author", step.author.isEmpty() ? juce::var() : juce::var(step.author));
    object->setProperty("mine", step.author.isNotEmpty() && step.author == caller);
    object->setProperty("reproducible", step.reproducible);
    object->setProperty("operations", toJson(step.operations));
    object->setProperty("inverse", toJson(step.inverse));
    juce::Array<juce::var> tracks;
    for (const auto track : step.scope.tracks)
        tracks.add(track);
    object->setProperty("tracks", tracks);
    object->setProperty("projectWide", step.scope.projectWide);
    object->setProperty("amends", revision(step.amends));
    object->setProperty("moves", revision(step.moves));
    object->setProperty("open", step.open);
    return juce::var(object);
}

/// Absent with no MessageManager, where a Timer cannot exist.
class EditStream::Pump : private juce::Timer {
  public:
    explicit Pump(EditStream& owner) : owner_(owner) {}
    ~Pump() override {
        stopTimer();
    }

    void run(bool running) {
        if (running && !isTimerRunning())
            startTimer(33);
        else if (!running)
            stopTimer();
    }

  private:
    void timerCallback() override {
        owner_.tick();
    }

    EditStream& owner_;
};

EditStream::EditStream() = default;
EditStream::~EditStream() = default;

void EditStream::record(const UndoManager::HistoryEvent& event) {
    using Kind = UndoManager::HistoryEvent::Kind;
    switch (event.kind) {
        case Kind::Commit: {
            closeOpen();
            auto step = stepFrom(EditStep::Kind::Do, event);
            if (event.canMerge) {
                step.open = true;
                step.scope = scopeOf(*event.command);
                open_ = std::move(step);
                openCommand_ = event.command;
                openChangedMs_ = nowMs();
            } else {
                fillOperations(step, *event.command);
                step.scope = editScope(step.operations, step.inverse);
                publish(std::move(step));
            }
            break;
        }
        case Kind::Merge: {
            if (!open_ || open_->revision != event.previousStamp) {
                closeOpen();
                open_ = stepFrom(EditStep::Kind::Do, event);
                open_->amends = event.previousStamp;
                open_->open = true;
            } else {
                auto merged = stepFrom(EditStep::Kind::Do, event);
                merged.amends = open_->amends;
                merged.open = true;
                open_ = std::move(merged);
            }
            open_->scope = scopeOf(*event.command);
            openCommand_ = event.command;
            openChangedMs_ = nowMs();
            break;
        }
        case Kind::Undo:
        case Kind::Redo: {
            closeOpen();
            auto step = stepFrom(
                event.kind == Kind::Undo ? EditStep::Kind::Undo : EditStep::Kind::Redo, event);
            step.moves = event.previousStamp;
            fillOperations(step, *event.command);
            step.scope = editScope(step.operations, step.inverse);
            publish(std::move(step));
            break;
        }
        case Kind::Clear:
            closeOpen();
            break;
    }
    updatePump();
}

int EditStream::addListener(Listener listener, int openIntervalMs) {
    const auto token = nextToken_++;
    subscribers_.push_back({token, std::move(listener), openIntervalMs});
    updatePump();
    return token;
}

void EditStream::removeListener(int token) {
    std::erase_if(subscribers_, [token](const Subscriber& entry) { return entry.token == token; });
}

void EditStream::settle() {
    closeOpen();
    deliver();
    updatePump();
}

std::vector<EditStep> EditStream::stepsSince(Revision since) const {
    std::vector<EditStep> steps;
    for (const auto& step : published_)
        if (step.revision > since)
            steps.push_back(step);
    return steps;
}

std::optional<EditStep> EditStream::openStep() const {
    if (!open_)
        return std::nullopt;
    auto step = *open_;
    fillOperations(step, *openCommand_);
    return step;
}

void EditStream::setSettleMs(int settleMs) {
    settleMs_ = settleMs;
}

void EditStream::reset() {
    open_.reset();
    openCommand_ = nullptr;
    published_.clear();
    undelivered_.clear();
    updatePump();
}

void EditStream::tick() {
    const auto now = nowMs();
    if (open_ && now - openChangedMs_ >= settleMs_)
        closeOpen();
    if (open_) {
        const auto revision = open_->revision;
        std::vector<Listener> due;
        for (auto& subscriber : subscribers_) {
            if (subscriber.openIntervalMs <= 0 || subscriber.lastOpenRevision == revision ||
                now - subscriber.lastOpenMs < subscriber.openIntervalMs)
                continue;
            subscriber.lastOpenMs = now;
            subscriber.lastOpenRevision = revision;
            due.push_back(subscriber.listener);
        }
        if (!due.empty()) {
            const auto step = *openStep();
            for (const auto& listener : due)
                listener(step);
        }
    }
    deliver();
    updatePump();
}

void EditStream::closeOpen() {
    if (!open_)
        return;
    auto step = std::move(*open_);
    open_.reset();
    step.open = false;
    fillOperations(step, *std::exchange(openCommand_, nullptr));
    publish(std::move(step));
}

void EditStream::publish(EditStep step) {
    published_.push_back(step);
    while (published_.size() > capacity())
        published_.pop_front();
    if (!subscribers_.empty())
        undelivered_.push_back(std::move(step));
}

void EditStream::deliver() {
    if (undelivered_.empty())
        return;
    const auto steps = std::exchange(undelivered_, {});
    // A copy, so a listener may add or remove listeners while it is called.
    const auto subscribers = subscribers_;
    for (const auto& step : steps)
        for (const auto& subscriber : subscribers)
            subscriber.listener(step);
}

void EditStream::updatePump() {
    const bool needed = open_.has_value() || !undelivered_.empty();
    if (pump_ == nullptr) {
        if (!needed || juce::MessageManager::getInstanceWithoutCreating() == nullptr)
            return;
        pump_ = std::make_unique<Pump>(*this);
    }
    pump_->run(needed);
}

}  // namespace magda::remote
