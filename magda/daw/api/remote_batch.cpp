// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <optional>
#include <vector>

#include "magda_api.hpp"
#include "remote_handlers.hpp"
#include "remote_scopes.hpp"
#include "undo_api.hpp"

namespace magda::remote {

const std::vector<juce::String>& batchStepOperations() {
    // Edits whose handlers record every change as an undo command, so a failed
    // batch can be rolled back in full (docs/architecture/remote-api-batch-decision.md).
    static const std::vector<juce::String> names{
        "tracks.create",
        "tracks.update",
        "tracks.delete",
        "tracks.duplicate",
        "tracks.restore",
        "clips.createMidi",
        "clips.addMidiEvents",
        "clips.replaceMidiEvents",
        "clips.updateMidiEvents",
        "clips.deleteMidiEvents",
        "clips.update",
        "clips.applyStates",
        "clips.setMidiEvents",
        "clips.duplicate",
        "clips.transpose",
        "clips.move",
        "clips.resize",
        "clips.split",
        "clips.delete",
        "clips.updateAudio",
        "sends.create",
        "sends.update",
        "project.setLoopRange",
        "markers.create",
        "markers.update",
        "markers.delete",
        "devices.add",
        "devices.remove",
        "devices.restore",
        "racks.restore",
        "chains.restore",
        "racks.wrap",
        "chains.placeElement",
        "devices.setBypassState",
        "racks.setState",
        "devices.applyState",
        "devices.setInsertState",
        "devices.replaceWith",
        "tracks.applyChainState",
        "mods.setName",
        "macros.setName",
        "mods.setCurve",
        "sidechains.setConfig",
        "sends.setAll",
        "routing.setStates",
        "automation.applyStates",
        "mods.setLinksEnabled",
        "markers.setAll",
        "tracks.setLayout",
        "tracks.setEnabled",
        "tracks.setMixerStrip",
        "master.update",
        "project.setTempo",
        "project.setTimeSignature",
        "project.setTimeSignatureChanges",
        "racks.remove",
        "chains.remove",
        "chains.update",
        "devices.setParameter",
        "devices.setParameters",
        "devices.setAuthoredState",
        "devices.setPads",
        "pads.setFader",
        "devices.setOutputGain",
        "session.setScenes",
        "sources.restore",
    };
    return names;
}

namespace handlers {

namespace {

constexpr int kMaxBatchMidiEvents = 16384;

struct Reference {
    int step = -1;
    juce::StringArray path;
};

/// `{"$ref": "N.field"}`, the only shape a reference takes; a number in the path indexes an array.
std::optional<juce::String> referenceText(const juce::var& value) {
    const auto* object = value.getDynamicObject();
    if (object == nullptr || object->getProperties().size() != 1 || !object->hasProperty("$ref"))
        return std::nullopt;
    return value["$ref"].toString();
}

std::optional<Reference> parseReference(const juce::String& text) {
    auto parts = juce::StringArray::fromTokens(text, ".", "");
    if (parts.size() < 2 || !parts[0].containsOnly("0123456789") || parts[0].isEmpty())
        return std::nullopt;
    Reference reference{parts[0].getIntValue(), {}};
    parts.remove(0);
    if (parts.contains(""))
        return std::nullopt;
    reference.path = parts;
    return reference;
}

/// A copy of @p value with every reference replaced by what @p resolve answers;
/// nothing once @p resolve answers an empty var. A null in @p value is kept.
template <typename Resolve>
std::optional<juce::var> substitute(const juce::var& value, Resolve& resolve) {
    if (const auto text = referenceText(value)) {
        auto resolved = resolve(*text);
        if (resolved.isVoid())
            return std::nullopt;
        return resolved;
    }
    if (const auto* items = value.getArray()) {
        juce::Array<juce::var> copy;
        for (const auto& item : *items) {
            auto replaced = substitute(item, resolve);
            if (!replaced)
                return std::nullopt;
            copy.add(*replaced);
        }
        return copy;
    }
    if (const auto* object = value.getDynamicObject()) {
        auto* copy = new juce::DynamicObject();
        const juce::var owner(copy);
        for (const auto& property : object->getProperties()) {
            auto replaced = substitute(property.value, resolve);
            if (!replaced)
                return std::nullopt;
            copy->setProperty(property.name, *replaced);
        }
        return owner;
    }
    return value;
}

juce::var walk(juce::var node, const juce::StringArray& path, bool schema) {
    for (const auto& key : path) {
        const bool index = key.containsOnly("0123456789");
        if (schema)
            node = index ? node["items"] : node["properties"][juce::Identifier(key)];
        else if (index)
            node = node.isArray() && key.getIntValue() < node.size() ? node[key.getIntValue()]
                                                                     : juce::var();
        else
            node = node[juce::Identifier(key)];
        if (node.isVoid())
            return {};
    }
    return node;
}

Error stepError(int index, const juce::String& method, Error error) {
    error.message = "step " + juce::String(index) + " (" + method + "): " + error.message;
    for (auto& issue : error.issues)
        issue.path = "$.steps[" + juce::String(index) + "].params" + issue.path.substring(1);
    return error;
}

HandlerResult stepFailure(int index, const juce::String& method, Error error) {
    return HandlerResult::fail(stepError(index, method, std::move(error)));
}

struct BatchPlan {
    std::vector<const OperationDescriptor*> operations;
    /// Steps that take an object from an earlier step, so are validated once it exists.
    std::vector<bool> deferred;
};

/// The operations a list of steps may name.
enum class StepRange { Batch, AnyEdit };

bool stepAllowed(const OperationDescriptor* operation, StepRange range) {
    if (operation == nullptr)
        return false;
    if (range == StepRange::AnyEdit)
        return operation->access == OperationAccess::Write && !operation->transportScoped;
    return std::ranges::contains(batchStepOperations(), operation->name);
}

/// Every step checked as if sent alone, before anything is applied.
std::optional<Error> planBatch(const juce::var& stepsVar, const RequestContext& context,
                               BatchPlan& plan, StepRange range = StepRange::Batch) {
    const auto& registry = OperationRegistry::instance();
    const auto& steps = *stepsVar.getArray();
    int midiEvents = 0;

    for (int index = 0; index < steps.size(); ++index) {
        const auto method = steps[index]["method"].toString();
        const auto* operation = registry.find(method);
        if (!stepAllowed(operation, range))
            return stepError(index, method,
                             {ErrorCode::ValidationFailed, "not allowed in a batch"});
        if (!context.scopes.has(operation->requiredScope))
            return stepError(index, method,
                             {ErrorCode::PermissionDenied,
                              "requires the '" + scopeName(operation->requiredScope) +
                                  "' permission, which this client has not been granted"});

        std::optional<Error> referenceError;
        bool deferred = false;
        auto placeholder = [&](const juce::String& text) -> juce::var {
            const auto reference = parseReference(text);
            if (!reference || reference->step >= index) {
                referenceError =
                    Error{ErrorCode::ValidationFailed,
                          "reference '" + text + "' must name an earlier step's field"};
                return {};
            }
            const auto field =
                walk(plan.operations[static_cast<std::size_t>(reference->step)]->outputSchema,
                     reference->path, true);
            if (field["type"].toString() == "integer")
                return 0;
            if (field["type"].toString() == "string")
                return "ref";
            if (field.getDynamicObject() != nullptr) {
                deferred = true;
                return juce::var(new juce::DynamicObject());
            }
            referenceError = Error{ErrorCode::ValidationFailed,
                                   "reference '" + text + "' names no field of that step"};
            return {};
        };
        const auto params = substitute(steps[index]["params"], placeholder).value_or(juce::var());
        if (referenceError)
            return stepError(index, method, *referenceError);
        if (!deferred)
            if (auto error = validateOperationInput(*operation, params))
                return stepError(index, method, *error);

        if (method.endsWith("MidiEvents") && params["events"].isArray())
            midiEvents += params["events"].getArray()->size();
        if (midiEvents > kMaxBatchMidiEvents)
            return stepError(index, method,
                             {ErrorCode::ValidationFailed, "the batch carries more than " +
                                                               juce::String(kMaxBatchMidiEvents) +
                                                               " MIDI events"});
        plan.operations.push_back(operation);
        plan.deferred.push_back(deferred);
    }
    return std::nullopt;
}

}  // namespace

std::optional<Error> checkBatchSteps(const juce::var& steps, const RequestContext& context) {
    BatchPlan plan;
    return planBatch(steps, context, plan);
}

std::optional<Error> checkEditSteps(const juce::var& steps, const RequestContext& context) {
    BatchPlan plan;
    return planBatch(steps, context, plan, StepRange::AnyEdit);
}

juce::var resolveStepReferences(const juce::var& params, const std::vector<juce::var>& results,
                                juce::String& missing) {
    auto resolve = [&](const juce::String& text) {
        const auto reference = parseReference(text);
        auto value =
            reference && reference->step < static_cast<int>(results.size())
                ? walk(results[static_cast<std::size_t>(reference->step)], reference->path, false)
                : juce::var();
        if (value.isVoid())
            missing = text;
        return value;
    };
    return substitute(params, resolve).value_or(juce::var());
}

HandlerResult batchApply(MagdaApi& api, const juce::var& input, const RequestContext& context) {
    const auto& steps = *input["steps"].getArray();
    BatchPlan plan;
    if (auto error = planBatch(input["steps"], context, plan))
        return HandlerResult::fail(std::move(*error));
    const auto& operations = plan.operations;

    std::vector<juce::var> results;
    bool mutated = false;
    const auto rollBack = [&](int index, Error error) {
        api.undo().rollbackCompound();
        return stepFailure(index, steps[index]["method"].toString(), std::move(error));
    };
    for (int index = 0; index < steps.size(); ++index) {
        juce::String missing;
        const auto params = resolveStepReferences(steps[index]["params"], results, missing);
        if (missing.isNotEmpty())
            return rollBack(index,
                            {ErrorCode::NotFound, "reference '" + missing + "' has no value"});
        if (plan.deferred[static_cast<std::size_t>(index)])
            if (auto error =
                    validateOperationInput(*operations[static_cast<std::size_t>(index)], params))
                return rollBack(index, *error);

        auto result = operations[static_cast<std::size_t>(index)]->handler(api, params, context);
        if (result.failed())
            return rollBack(index, *result.error);
        mutated = mutated || result.mutated;
        results.push_back(result.value);
    }

    juce::Array<juce::var> summaries;
    for (const auto& result : results)
        summaries.add(summaryIds(result));
    auto* output = new juce::DynamicObject();
    // The dispatcher commits a mutated write as exactly one revision.
    output->setProperty("revision", static_cast<juce::int64>(context.revision + (mutated ? 1 : 0)));
    output->setProperty("results", summaries);
    return mutated ? HandlerResult::ok(output) : HandlerResult::unchanged(output);
}

}  // namespace handlers
}  // namespace magda::remote
