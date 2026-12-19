// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "../core/UndoManager.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "remote_handlers.hpp"
#include "undo_api.hpp"

namespace magda::remote::handlers {

namespace {

struct ParameterWrite {
    ChainNodePath path;
    int index = -1;
    float value = 0.0f;
    float previous = 0.0f;
    ParameterAccess access = ParameterAccess::SelectedForAgents;
};

/**
 * @brief An applied parameter write as an undo step, recorded once the write has landed.
 *
 * A hosted plugin's secondary changes are not restored
 * (docs/specs/hosted-plugin-parameter-control.md §11).
 */
class SetDeviceParameterCommand final : public UndoableCommand {
  public:
    SetDeviceParameterCommand(DeviceApi& devices, const ParameterWrite& write)
        : devices_(devices), write_(write) {}

    void execute() override {
        devices_.setDeviceParameter(write_.path, write_.index, write_.value, write_.access);
    }
    void undo() override {
        devices_.setDeviceParameter(write_.path, write_.index, write_.previous, write_.access);
    }
    bool didMutate() const override {
        return write_.value != write_.previous;
    }
    juce::String getDescription() const override {
        return "Set Parameter";
    }
    std::optional<EditForm> editForm() const override {
        const auto params = [this](float value) {
            return editParams({{"devicePath", toJson(makeDevicePathDto(write_.path))},
                               {"parameterIndex", write_.index},
                               {"value", static_cast<double>(value)}});
        };
        return setterForm("devices.setParameter", params(write_.value), params(write_.previous));
    }

  private:
    DeviceApi& devices_;
    ParameterWrite write_;
};

void recordWrite(MagdaApi& api, const ParameterWrite& write) {
    api.undo().executeCommand(std::make_unique<SetDeviceParameterCommand>(api.devices(), write));
}

/// One write checked by devices.setParameter's rules; a refusal's message starts with @p where.
std::optional<ParameterWrite> resolveParameterWrite(MagdaApi& api, const juce::var& write,
                                                    const juce::String& where,
                                                    ParameterAccess access,
                                                    HandlerResult& failure) {
    const auto refuse = [&](ErrorCode code, const juce::String& message) {
        failure = HandlerResult::fail(code, where + message);
        return std::optional<ParameterWrite>{};
    };
    const auto path = toChainNodePath(devicePathFromJson(write["devicePath"]));
    if (!path)
        return refuse(ErrorCode::ValidationFailed, "devicePath does not resolve");
    const auto* device = api.devices().getDevice(*path);
    if (device == nullptr)
        return refuse(ErrorCode::NotFound, "no device at devicePath");

    const auto parameterIndex = static_cast<int>(write["parameterIndex"]);
    const auto parameters = makeDeviceParameterDtos(*device, *path);
    const auto named = std::ranges::find(parameters, parameterIndex, &DeviceParameterDto::index);
    if (named == parameters.end())
        return refuse(ErrorCode::NotFound,
                      "parameter " + juce::String(parameterIndex) + " not found");

    // DeviceApi::setDeviceParameter enforces the user's per-parameter opt-in
    // for every facade consumer; this pre-check only exists to classify the
    // refusal as PermissionDenied with a useful message, which the facade's
    // bare bool cannot convey (#2296).
    if (access != ParameterAccess::Any && !named->aiAgentEnabled)
        return refuse(ErrorCode::PermissionDenied,
                      "parameter " + juce::String(parameterIndex) +
                          " is not enabled for AI agent control; enable it under "
                          "Configure Parameters, or grant this client all-params");

    if (auto held = refuseIfHeld(api, ControlTarget::pluginParam(*path, parameterIndex),
                                 "parameter " + juce::String(parameterIndex))) {
        held->error->message = where + held->error->message;
        failure = std::move(*held);
        return std::nullopt;
    }

    auto value = static_cast<double>(write["value"]);
    if (write.hasProperty("text")) {
        const auto text = write["text"].toString();
        const auto read = api.devices().parameterValueForText(*path, parameterIndex, text);
        if (!read)
            return refuse(ErrorCode::ValidationFailed,
                          "parameter " + juce::String(parameterIndex) + " cannot read \"" + text +
                              "\": the device does not read it, and it matches none of the "
                              "parameter's choices or sampled values");
        value = *read;
    }

    // Reject rather than clamp, for the same reason the facade does: a clamped
    // write reports success while setting a value the caller did not ask for.
    if (!std::isfinite(value) || value < named->minValue || value > named->maxValue)
        return refuse(ErrorCode::ValidationFailed,
                      "value " + juce::String(value) + " is outside [" +
                          juce::String(named->minValue) + ", " + juce::String(named->maxValue) +
                          "] " + named->unit);
    return ParameterWrite{*path, parameterIndex, static_cast<float>(value),
                          static_cast<float>(named->currentValue), access};
}

/// The parameter with the value the write applied, through the projection listParameters uses.
std::optional<juce::var> writtenParameter(MagdaApi& api, const ParameterWrite& write) {
    const auto* updated = api.devices().getDevice(write.path);
    if (updated == nullptr)
        return std::nullopt;
    const auto parameter = makeWrittenParameterDto(*updated, write.path, write.index, write.value);
    return parameter ? std::optional(toJson(*parameter)) : std::nullopt;
}

}  // namespace

HandlerResult devicesSetParameter(MagdaApi& api, const juce::var& input,
                                  const RequestContext& context) {
    HandlerResult failure = HandlerResult::fail(ErrorCode::InternalError, "unreachable");
    const auto write = resolveParameterWrite(api, input, {}, parameterAccess(context), failure);
    if (!write)
        return failure;
    if (!api.devices().setDeviceParameter(write->path, write->index, write->value, write->access))
        return HandlerResult::fail(ErrorCode::Conflict, "parameter write was rejected");
    recordWrite(api, *write);
    if (auto parameter = writtenParameter(api, *write))
        return HandlerResult::ok(std::move(*parameter));
    return HandlerResult::fail(ErrorCode::InternalError, "parameter vanished after write");
}

HandlerResult devicesSetParameters(MagdaApi& api, const juce::var& input,
                                   const RequestContext& context) {
    HandlerResult failure = HandlerResult::fail(ErrorCode::InternalError, "unreachable");
    std::vector<ParameterWrite> writes;
    const auto& items = *input["writes"].getArray();
    for (int i = 0; i < items.size(); ++i) {
        auto write = resolveParameterWrite(
            api, items.getReference(i),
            "writes[" + juce::String(i) + "]: ", parameterAccess(context), failure);
        if (!write)
            return failure;
        writes.push_back(*write);
    }

    // Checked whole above, so nothing is written unless every write can land (#3347).
    for (const auto& write : writes) {
        if (!api.devices().setDeviceParameter(write.path, write.index, write.value, write.access))
            return HandlerResult::fail(ErrorCode::Conflict, "parameter write was rejected");
        recordWrite(api, write);
    }
    std::vector<juce::var> results;
    for (const auto& write : writes) {
        auto parameter = writtenParameter(api, write);
        if (!parameter)
            return HandlerResult::fail(ErrorCode::InternalError, "parameter vanished after write");
        results.push_back(std::move(*parameter));
    }
    juce::Array<juce::var> written;
    for (auto& result : results)
        written.add(std::move(result));
    return HandlerResult::ok(juce::var(written));
}

HandlerResult devicesReadTelemetry(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = toChainNodePath(devicePathFromJson(input["devicePath"]));
    if (!path)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return HandlerResult::fail(ErrorCode::NotFound, "no device at devicePath");

    const auto readings = api.devices().readDeviceTelemetry(*path);
    juce::Array<juce::var> items;
    for (const auto& reading : readings.value_or(std::vector<DeviceReading>{})) {
        auto* item = new juce::DynamicObject();
        item->setProperty("name", reading.name);
        item->setProperty("value", reading.value);
        item->setProperty("unit", reading.unit);
        items.add(item);
    }
    auto* result = new juce::DynamicObject();
    result->setProperty("rendering", readings.has_value());
    result->setProperty("readings", items);
    return HandlerResult::ok(juce::var(result));
}

}  // namespace magda::remote::handlers
