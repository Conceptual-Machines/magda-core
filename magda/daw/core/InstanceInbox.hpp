// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file InstanceInbox.hpp
 * @brief Hands a second launch's command line to the running instance over a Unix socket.
 *
 * Linux needs it: JUCE's MessageManager::broadcastMessage() is empty there, so the second launch
 * quits without passing on what it was asked to open (#3849).
 */
#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <thread>

namespace magda {

#if !JUCE_WINDOWS

/** @brief The running instance's end: listens from construction to destruction. */
class InstanceInbox {
  public:
    /** @brief Listens at @p socket; @p onCommandLine runs on the inbox's own thread. */
    InstanceInbox(juce::File socket, std::function<void(const juce::String&)> onCommandLine);
    ~InstanceInbox();

    InstanceInbox(const InstanceInbox&) = delete;
    InstanceInbox& operator=(const InstanceInbox&) = delete;

    bool isListening() const {
        return thread_.joinable();
    }

    /** @brief Sends without blocking; false when no instance at @p socket takes it. */
    static bool send(const juce::File& socket, const juce::String& commandLine);

    /**
     * @brief Sends @p commandLine if another process holds the @p lockName instance lock.
     *
     * Waits a few seconds for an instance still starting to listen, or one quitting to let go.
     */
    static void handOver(const juce::File& socket, const juce::String& lockName,
                         const juce::String& commandLine);

    /** @brief This user's socket, in the session's runtime directory when it has one. */
    static juce::File defaultSocket();

  private:
    void receive();

    juce::File socket_;
    std::function<void(const juce::String&)> onCommandLine_;
    int fd_ = -1;
    int stopPipe_[2] = {-1, -1};
    std::thread thread_;
};

#endif

}  // namespace magda
