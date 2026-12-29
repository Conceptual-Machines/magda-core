// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ExternalPluginLoader.hpp"

#include <atomic>
#include <set>
#include <thread>
#include <utility>

#include "../../audio/plugins/engine/EngineExternalDevice.hpp"

namespace magda::daw::engine_host {

namespace adapter = magda::daw::audio::engine_adapter;

/// Triggers the loader's drain from any thread, and is safe to trigger or
/// destroy on any thread once detached: an AsyncUpdater is not (juce_AsyncUpdater.cpp).
class ExternalPluginLoader::Wake final {
  public:
    explicit Wake(juce::AsyncUpdater& drain) : drain_(&drain) {}

    void trigger() {
        inFlight_.fetch_add(1, std::memory_order_seq_cst);
        if (auto* drain = drain_.load(std::memory_order_seq_cst))
            drain->triggerAsyncUpdate();
        inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    /// Waits out a trigger already running, so the updater can go straight after.
    /// seq_cst on both sides: each stores, then loads what the other stored (#3851).
    void detach() {
        drain_.store(nullptr, std::memory_order_seq_cst);
        while (inFlight_.load(std::memory_order_seq_cst) != 0)
            std::this_thread::yield();
    }

  private:
    std::atomic<juce::AsyncUpdater*> drain_;
    std::atomic<int> inFlight_{0};
};

namespace {

/// Which plugin a slot is asking for, as one string to compare.
///
/// Every field the scan is searched by (ExternalPluginLookup.hpp), and nothing
/// a load is entitled to correct: the role, the bus widths and the MIDI flags
/// are all written back from the live instance, and including one of them would
/// make a successful load look like the slot asking for something else.
juce::String pluginIdentityOf(const DeviceInfo& device) {
    return device.uniqueId + "|" + device.fileOrIdentifier + "|" + device.name + "|" +
           device.manufacturer + "|" + device.getFormatString();
}

}  // namespace

ExternalPluginLoader::ExternalPluginLoader(adapter::CurrentDeviceLookup currentDevice,
                                           Loaded loaded)
    : currentDevice_(std::move(currentDevice)),
      loaded_(std::move(loaded)),
      wake_(std::make_shared<Wake>(static_cast<juce::AsyncUpdater&>(*this))) {}

ExternalPluginLoader::~ExternalPluginLoader() {
    wake_->detach();
    cancelPendingUpdate();
}

void ExternalPluginLoader::handleAsyncUpdate() {
    drainPluginEdits();

    if (woken_)
        woken_();
}

void ExternalPluginLoader::onWoken(std::function<void()> woken) {
    woken_ = std::move(woken);
}

void ExternalPluginLoader::drainPluginEdits() {
    for (auto source = editSources_.begin(); source != editSources_.end();) {
        const auto key = source->first;
        const auto wanted = source->second.request.isStillWanted();

        const auto alive = source->second.edits.drain(
            [this, key, wanted](adapter::EngineExternalDevice::Observation observation) {
                if (wanted && pluginEdit_)
                    pluginEdit_(key, observation);
            });
        if (alive && wanted && source->second.edits.takeLatencyMoved() && latencyMoved_)
            latencyMoved_(key);

        source = alive && wanted ? std::next(source) : editSources_.erase(source);
    }
}

void ExternalPluginLoader::onFailed(
    std::function<void(engine::DeviceKey key, const juce::String& reason)> failed) {
    failed_ = std::move(failed);
}

void ExternalPluginLoader::setServices(juce::AudioPluginFormatManager* formats,
                                       const juce::KnownPluginList* knownPlugins) {
    services_.formats = formats;
    services_.knownPlugins = knownPlugins;
}

void ExternalPluginLoader::onExternalLoaded(ExternalLoaded loaded) {
    externalLoaded_ = std::move(loaded);
}

void ExternalPluginLoader::onPluginEdit(PluginEdit sink) {
    pluginEdit_ = std::move(sink);
}

void ExternalPluginLoader::onLatencyMoved(std::function<void(engine::DeviceKey key)> moved) {
    latencyMoved_ = std::move(moved);
}

void ExternalPluginLoader::setContext(const engine::RenderContext& context) {
    services_.context = context;
}

void ExternalPluginLoader::syncAssignments(const std::map<engine::DeviceKey, DeviceInfo>& devices) {
    std::set<engine::DeviceKey> named;

    for (const auto& [key, device] : devices) {
        if (!adapter::isExternalDevice(device))
            continue;

        named.insert(key);
        auto identity = pluginIdentityOf(device);
        const auto found = slots_.find(key);

        if (found == slots_.end()) {
            assignments_.ensureAssignment(key);
            slots_.emplace(key, Slot{.identity = std::move(identity), .generation = ++generation_});
            continue;
        }

        if (found->second.identity == identity) {
            // The ordinary case, and the one that must not mint an assignment:
            // a plan compiled again for an unrelated edit re-registers every
            // device in the project, and a new assignment each time would
            // expire the load that is still running.
            assignments_.ensureAssignment(key);
            continue;
        }

        // Every load in flight against the old assignment expires here; the
        // bound instance is retired by the rebuild instead (#2572).
        assignments_.replaceAssignment(key);
        found->second = Slot{.identity = std::move(identity), .generation = ++generation_};
    }

    for (auto slot = slots_.begin(); slot != slots_.end();) {
        if (named.contains(slot->first)) {
            ++slot;
            continue;
        }

        assignments_.release(slot->first);
        slot = slots_.erase(slot);
    }
}

audio::engine_adapter::AssignmentRequest ExternalPluginLoader::request(
    engine::DeviceKey key) const {
    return assignments_.request(key);
}

void ExternalPluginLoader::forgetSlots() {
    assignments_.releaseAll();
    slots_.clear();
    editSources_.clear();
}

std::unique_ptr<engine::EngineDevice> ExternalPluginLoader::device(engine::DeviceKey key,
                                                                   const DeviceInfo& model) {
    auto found = slots_.find(key);

    // Nothing registered this key, so a load started for it would be refused at
    // completion anyway (PluginAssignments.hpp). Only reachable if a plan names
    // a device the publish's own model did not.
    if (found == slots_.end())
        return nullptr;

    if (found->second.instance != nullptr)
        return std::exchange(found->second.instance, nullptr);

    if (found->second.pending || found->second.spent)
        return nullptr;

    found->second.pending = true;
    const auto resolved = adapter::createEngineExternalDeviceAsync(
        model, key, services_, /*offlineRender=*/false, assignments_, currentDevice_,
        [this, key, generation = found->second.generation](adapter::ExternalDeviceResult result) {
            complete(key, generation, std::move(result));
        });

    // Asked again, because a format that answered without deferring has already
    // run complete() by here -- which is also how a resolution failure arrives.
    found = slots_.find(key);
    if (found == slots_.end())
        return nullptr;

    // A plugin the scan has never heard of has spent nothing, and a scan
    // finishing is exactly what changes the answer. So it is asked again at the
    // next publish, which costs a walk of the known list; anything that got as
    // far as instantiating is left spent.
    if (!resolved)
        found->second.spent = false;

    return std::exchange(found->second.instance, nullptr);
}

std::size_t ExternalPluginLoader::held() const {
    std::size_t held = 0;
    for (const auto& [key, slot] : slots_)
        held += slot.instance != nullptr ? 1 : 0;

    return held;
}

std::size_t ExternalPluginLoader::loading() const {
    std::size_t loading = 0;
    for (const auto& [key, slot] : slots_)
        loading += slot.pending ? 1 : 0;

    return loading;
}

void ExternalPluginLoader::complete(engine::DeviceKey key, std::uint64_t generation,
                                    adapter::ExternalDeviceResult result) {
    const auto found = slots_.find(key);

    // The load was started against an assignment this slot no longer holds, or
    // against a slot that has gone. completeExternalPluginLoad() has already
    // refused it on the same grounds; this is the loader's own bookkeeping
    // declining to write a stale answer over the one it is waiting for.
    if (found == slots_.end() || found->second.generation != generation)
        return;

    auto& slot = found->second;
    slot.pending = false;

    if (result.device == nullptr) {
        slot.spent = true;

        if (!std::exchange(slot.reported, true)) {
            juce::Logger::writeToLog("[engine] " + result.failure);
            if (failed_)
                failed_(key, result.failure);
        }

        return;
    }

    if (auto* external = dynamic_cast<adapter::EngineExternalDevice*>(result.device.get())) {
        editSources_.insert_or_assign(key, EditSource{.edits = external->pluginEdits(),
                                                      .request = assignments_.request(key)});
        external->listenForPluginEdits([wake = wake_] { wake->trigger(); });
        if (externalLoaded_)
            externalLoaded_(key, *external);
    }

    slot.instance = std::move(result.device);
    juce::Logger::writeToLog("[engine] loaded \"" + result.resolvedDevice->name + "\"");

    loaded_(key, *result.resolvedDevice, result.restoredParameters);
}

}  // namespace magda::daw::engine_host
