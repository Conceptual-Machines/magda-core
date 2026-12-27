// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "core/DeviceInfo.hpp"

namespace magda::daw::audio {

/** @brief The source a device compiles when it is built, and the device type compiling it. */
struct DevicePatch {
    juce::String pluginId;
    juce::String source;

    bool operator<(const DevicePatch& other) const {
        return pluginId != other.pluginId ? pluginId < other.pluginId : source < other.source;
    }
};

/// The patch @p device compiles, or nothing for a device that compiles none.
std::optional<DevicePatch> devicePatchOf(const DeviceInfo& device);

/**
 * @brief Compiles device patches off the message thread, for a session that keeps running.
 *
 * It only makes a source ready to build from: nothing here names a device, so a result cannot
 * reach the wrong one. Whoever waits looks at the model again once a compile finishes.
 *
 * One compile at a time, since libfaust serialises them. While none of these exists, devices
 * compile where they are built. Message thread only.
 */
class DevicePatchCompiler final : private juce::AsyncUpdater {
  public:
    using Job = std::function<void()>;

    /// @p finished is called on the message thread after compiles finish, failed ones included.
    /// @p runJob replaces the worker thread, for tests.
    explicit DevicePatchCompiler(std::function<void()> finished,
                                 std::function<void(Job)> runJob = {});

    /// Drops what is queued, and waits for the compile that is running.
    ~DevicePatchCompiler() override;

    DevicePatchCompiler(const DevicePatchCompiler&) = delete;
    DevicePatchCompiler& operator=(const DevicePatchCompiler&) = delete;

    /// The one in use, or null.
    static DevicePatchCompiler* active();

    enum class Failed { Accept, Retry };

    /// Whether building @p device has to wait, starting its compile if so. A source that failed
    /// is ready, unless @p failed asks for another try.
    bool mustWaitFor(const DeviceInfo& device, Failed failed = Failed::Accept);

    /// Compiles @p device's patch before returning, unless it is ready.
    void compileNow(const DeviceInfo& device);

    /// Sources queued or compiling.
    std::size_t pending() const {
        return waiting_.size();
    }

    /// Takes in finished compiles without waiting for the message loop. For tests.
    void deliverFinished() {
        cancelPendingUpdate();
        handleAsyncUpdate();
    }

  private:
    void start(const DevicePatch& patch, bool retryFailed);
    void handleAsyncUpdate() override;

    std::function<void()> finished_;
    std::function<void(Job)> runJob_;
    std::set<DevicePatch> waiting_;

    std::mutex doneLock_;
    std::vector<DevicePatch> done_;

    std::unique_ptr<juce::ThreadPool> worker_;
};

/// Whether @p device's patch has been compiled and failed.
bool devicePatchFailed(const DeviceInfo& device);

/// Whether @p device's patch is still compiling, marking it as loading if so. Always false while
/// no compiler is active.
bool waitsForPatch(DeviceInfo& device,
                   DevicePatchCompiler::Failed failed = DevicePatchCompiler::Failed::Accept);

}  // namespace magda::daw::audio
