// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file Extension.hpp
 * @brief App-level extensions linked in at build time.
 *
 * An extension is a static library named in MAGDA_EXTENSION_DIRS. It registers a
 * factory from a static initialiser, and the app links the archive whole. Like the
 * device SDK this is a source contract, not a stable ABI; unlike it, an extension
 * may use any of the app's headers.
 */
#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace magda {
class AudioEngine;
class MainWindow;
class VersionHistorySource;
}  // namespace magda

namespace magda::remote {
class RemoteApiService;
}  // namespace magda::remote

namespace magda::extensions {

/** @brief How the app names itself, and where an edition with its own releases looks for updates.
 */
struct Edition {
    juce::String productName = "MAGDA";
    juce::String licenseNotice = "Free software under the GNU GPL v3. Get the source code";
    juce::URL licenseUrl{"https://github.com/Conceptual-Machines/magda-core"};
    /// The edition's own semver; empty when it ships as MAGDA_VERSION.
    juce::String version;
    /// Answers {"latest": {version, url}, "prerelease": {version, url}}; empty asks core's GitHub.
    juce::URL updateFeed;
    /// Adds headers, such as the user's sign-in, to each feed request. Runs on the checker's
    /// thread.
    std::function<void(juce::StringPairArray& headers)> addFeedHeaders;

    /** @brief The edition's version, or MAGDA_VERSION when it names none. */
    juce::String displayVersion() const;
};

/** @brief What an extension can reach once the main window exists. */
struct AppContext {
    AudioEngine& engine;
    MainWindow& mainWindow;
    /// Edit stream and operations; there whether or not a transport is listening.
    remote::RemoteApiService& remoteApi;
};

/**
 * @brief A part of the app built outside this repository.
 *
 * Created before the splash, so edition() is read for it. onStartup() runs once the
 * main window and Remote API exist and onShutdown() before either is destroyed. A handler for
 * magda:// links goes in LinkRouter from onStartup().
 */
class Extension {
  public:
    virtual ~Extension() = default;

    virtual const char* id() const = 0;
    virtual std::optional<Edition> edition() const {
        return std::nullopt;
    }
    virtual void onStartup(AppContext&) {}
    virtual void onShutdown() {}
};

using ExtensionFactory = std::unique_ptr<Extension> (*)();

/** @brief Adds @p factory; call from a static initialiser in the extension's archive. */
bool registerExtension(ExtensionFactory factory);

/** @brief Instantiates every registered extension. The app calls it once, at launch. */
void createExtensions();

/** @brief Runs onStartup() on each extension, in registration order. */
void startExtensions(AppContext& context);

/** @brief Runs onShutdown() on the started extensions in reverse order, then destroys all. */
void destroyExtensions();

/** @brief The ids of the instantiated extensions. */
std::vector<juce::String> loadedExtensionIds();

/** @brief The edition an extension supplies, or the default when none does. */
const Edition& currentEdition();

/** @brief Has the Versions tab show @p source for the open project, until it closes or another
 *  opens (#3573). False when no project is open. */
bool setVersionHistorySource(std::shared_ptr<VersionHistorySource> source);

/** @brief Returns the Versions tab to the project's local store. */
void clearVersionHistorySource();

}  // namespace magda::extensions
