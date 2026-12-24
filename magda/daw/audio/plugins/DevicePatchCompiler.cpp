// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/DevicePatchCompiler.hpp"

#include <utility>

#include "plugins/DeviceStateDocument.hpp"
#include "plugins/IFaustEditorModel.hpp"
#include "plugins/InternalPluginRegistry.hpp"

namespace magda::daw::audio {

namespace {

DevicePatchCompiler* activeCompiler = nullptr;

/// What the main thread has, since a secondary one gets 512 KB on macOS.
constexpr std::size_t kWorkerStackBytes = 8 * 1024 * 1024;

const DevicePatchHooks* patchHooks(const juce::String& pluginId) {
    const auto* spec = findInternalPluginSpec(pluginId);
    return spec != nullptr ? spec->patch : nullptr;
}

}  // namespace

std::optional<DevicePatch> devicePatchOf(const DeviceInfo& device) {
    if (device.format != PluginFormat::Internal)
        return std::nullopt;
    const auto* hooks = patchHooks(device.pluginId);
    if (hooks == nullptr)
        return std::nullopt;

    juce::String source;
    if (const auto state = normaliseDeviceState(device.pluginState))
        source = juce::String::fromUTF8(
            std::string(state->document.root.getString(kFaustDspSourceProperty)).c_str());
    return DevicePatch{device.pluginId, source.isNotEmpty() ? source : hooks->defaultSource()};
}

DevicePatchCompiler::DevicePatchCompiler(std::function<void()> finished,
                                         std::function<void(Job)> runJob)
    : finished_(std::move(finished)), runJob_(std::move(runJob)) {
    if (!runJob_) {
        worker_ =
            std::make_unique<juce::ThreadPool>(juce::ThreadPoolOptions{}
                                                   .withThreadName("Patch compiler")
                                                   .withNumberOfThreads(1)
                                                   .withThreadStackSizeBytes(kWorkerStackBytes));
        runJob_ = [this](Job job) { worker_->addJob(std::move(job)); };
    }
    activeCompiler = this;
}

DevicePatchCompiler::~DevicePatchCompiler() {
    if (activeCompiler == this)
        activeCompiler = nullptr;

    // Without a timeout: the pool's own destructor kills a thread that outlasts one.
    if (worker_ != nullptr)
        worker_->removeAllJobs(true, -1);
    worker_.reset();
    cancelPendingUpdate();
}

DevicePatchCompiler* DevicePatchCompiler::active() {
    return activeCompiler;
}

bool DevicePatchCompiler::mustWaitFor(const DeviceInfo& device, Failed failed) {
    const auto patch = devicePatchOf(device);
    if (!patch)
        return false;
    if (waiting_.contains(*patch))
        return true;

    const auto status = patchHooks(patch->pluginId)->status(patch->source);
    const bool retry = status == PatchStatus::Failed && failed == Failed::Retry;
    if (status != PatchStatus::NotCompiled && !retry)
        return false;

    start(*patch, retry);
    return true;
}

void DevicePatchCompiler::compileNow(const DeviceInfo& device) {
    const auto patch = devicePatchOf(device);
    if (!patch)
        return;

    const auto* hooks = patchHooks(patch->pluginId);
    if (!waiting_.contains(*patch) && hooks->status(patch->source) != PatchStatus::NotCompiled)
        return;

    juce::String error;
    hooks->compile(patch->source, /*retryFailed=*/false, error);
    waiting_.erase(*patch);
}

void DevicePatchCompiler::start(const DevicePatch& patch, bool retryFailed) {
    waiting_.insert(patch);
    runJob_([this, patch, retryFailed] {
        juce::String error;
        if (!patchHooks(patch.pluginId)->compile(patch.source, retryFailed, error))
            juce::Logger::writeToLog("[devices] a " + patch.pluginId +
                                     " patch did not compile: " + error);
        {
            const std::scoped_lock lock(doneLock_);
            done_.push_back(patch);
        }
        triggerAsyncUpdate();
    });
}

void DevicePatchCompiler::handleAsyncUpdate() {
    std::vector<DevicePatch> done;
    {
        const std::scoped_lock lock(doneLock_);
        done.swap(done_);
    }
    for (const auto& patch : done)
        waiting_.erase(patch);
    if (!done.empty() && finished_)
        finished_();
}

bool devicePatchFailed(const DeviceInfo& device) {
    const auto patch = devicePatchOf(device);
    return patch && patchHooks(patch->pluginId)->status(patch->source) == PatchStatus::Failed;
}

bool waitsForPatch(DeviceInfo& device, DevicePatchCompiler::Failed failed) {
    auto* compiler = DevicePatchCompiler::active();
    if (compiler == nullptr || !compiler->mustWaitFor(device, failed))
        return false;

    device.loadState = DeviceLoadState::Loading;
    return true;
}

}  // namespace magda::daw::audio
