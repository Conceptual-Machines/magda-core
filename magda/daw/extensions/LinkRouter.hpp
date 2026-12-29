// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file LinkRouter.hpp
 * @brief Sends opened magda:// links to the extensions that handle them (#3849).
 */
#pragma once

#include <juce_core/juce_core.h>

#include <deque>
#include <functional>
#include <map>

namespace magda::extensions {

/**
 * @brief Receives a link opened outside the app.
 *
 * Any web page can open one, so treat its contents as untrusted. Message thread.
 */
using LinkHandler = std::function<void(const juce::URL& link)>;

/**
 * @brief Matches a link to a handler by its path: "account" in magda://account/callback?x=1.
 *
 * Links wait until start(), so one that launches the app finds its handler registered.
 * Message thread only.
 */
class LinkRouter {
  public:
    /** @brief The app's router. */
    static LinkRouter& getInstance();

    /** @brief Adds @p handler; false if @p path is invalid or taken. Case is ignored. */
    bool addHandler(const juce::String& path, LinkHandler handler);
    void removeHandler(const juce::String& path);

    /** @brief Delivers @p link, or keeps it for start(). */
    void open(const juce::String& link);

    /** @brief Delivers the waiting links, then each new one as it opens. */
    void start();

    /** @brief Drops every handler and waiting link, and stops delivery. */
    void reset();

  private:
    void deliverPending();
    void deliver(const juce::String& link) const;

    std::map<juce::String, LinkHandler> handlers_;
    std::deque<juce::String> pending_;
    bool started_ = false;
};

}  // namespace magda::extensions
