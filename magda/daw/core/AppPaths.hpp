// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <string>

// Centralised filesystem path resolution for MAGDA's per-user files.
//
// Three configurable roots (resolved in this order — first non-empty wins):
//   1. Environment variable (MAGDA_DATA_DIR / MAGDA_PRESETS_DIR / MAGDA_RENDER_DIR)
//   2. magda::Config (Preferences → Paths)
//   3. OS-default (juce::File::getSpecialLocation)
//
// Resolution happens at startup via resolve(); for the hot-swappable knobs
// (presets, render) it can be re-run after Config changes. Once resolved,
// every path consumer goes through one of the named accessors below — no
// caller should bake juce::File::getSpecialLocation(...) into its own logic.
//
// The CONFIG FILE itself stays at alwaysOSDefault() / "config.json", because
// Config has to be loaded BEFORE the configured data dir is known.

namespace magda::paths {

// ---------------------------------------------------------------------------
// Resolved roots
// ---------------------------------------------------------------------------

/** Per-user data: logs, config, scripts, plugin caches, controller profiles. */
juce::File dataDir();

/** Per-user user-facing presets (Chains, Racks, Devices). */
juce::File presetsDir();

/** Default destination for rendered audio. */
juce::File renderDir();

/** The user's agent folders, one agent each (#3443). Read live, not from the resolved snapshot. */
juce::File agentsDir();

/** agentsDir() for a Config value not yet applied, such as a pending Settings edit. */
juce::File agentsDirFor(const std::string& configured);

/** The agent folders MAGDA ships, read beside agentsDir() (#3445). */
juce::File stockAgentsDir();

/** The presets MAGDA ships, read-only, laid out like presetsDir(); MAGDA_FACTORY_PRESETS_DIR
 *  overrides it. */
juce::File factoryPresetsDir();

/** OS-default appdata root (`~/Library/Application Support/MAGDA` on macOS).
 *  Returned regardless of override — needed because the config file itself
 *  is anchored here so the override can be read from it. */
juce::File alwaysOSDefault();

/** Directory holding the running executable, for resources the build stages
 *  next to the binary (lang/, faustlibraries/, faust_dsp/, drumkits/,
 *  controllers/, dawproject/, models/).
 *
 *  Use this rather than currentApplicationFile().getParentDirectory(): under a
 *  Linux AppImage, JUCE's currentApplicationFile resolves via argv[0]/dladdr to
 *  the OUTER .AppImage launcher, so resources are looked for beside the
 *  downloaded launcher instead of inside the mount and silently come up empty.
 *  /proc/self/exe always resolves to the real binary inside the mount. That is
 *  why a bug reproduces from the .AppImage but not from an extracted
 *  squashfs-root/usr/bin/ run, where the two paths happen to agree.
 *
 *  On macOS this is Contents/MacOS inside the bundle — callers wanting
 *  Contents/Resources should keep their own bundle-relative branch.
 *
 *  Linux-only /proc use: BSD would need /proc/curproc/file and procfs is not
 *  guaranteed to be mounted there. */
juce::File executableDir();

// ---------------------------------------------------------------------------
// Computed subpaths under dataDir()
// ---------------------------------------------------------------------------

juce::File logsDir();                // dataDir() / "Logs"
juce::File controllerScriptsDir();   // dataDir() / "Scripts" / "Controllers"
juce::File controllerProfilesDir();  // dataDir() / "controllers"
juce::File pluginConfigsDir();       // dataDir() / "PluginConfigs"
juce::File drumkitsDir();            // presetsDir() / "Drumkits"
juce::File articulationsDir();       // presetsDir() / "Articulations"
juce::File monitorCorrectionDir();   // dataDir() / "MonitorCorrection"
juce::File themesDir();              // userDocuments / "MAGDA" / "Themes"

juce::File configFile();                                      // alwaysOSDefault() / "config.json"
juce::File pluginMetadataFile();                              // dataDir() / "plugin_metadata.db"
juce::File pluginListFile();                                  // dataDir() / "PluginList.xml"
juce::File pluginCacheFile();                                 // dataDir() / "PluginCache.json"
juce::File pluginExclusionsFile();                            // dataDir() / "plugin_exclusions.txt"
juce::File pluginScanMarkerFile(const juce::String& format);  // dataDir() / "scanning_<format>.txt"
juce::File lastScanReportFile();                              // dataDir() / "last_scan_report.txt"
juce::File audioDeviceOpenMarkFile();  // dataDir() / "opening_audio_device.txt"
juce::File pluginFavoritesFile();      // dataDir() / "plugin_favorites.xml"
juce::File pluginAliasesFile();        // dataDir() / "plugin_aliases.xml"
juce::File pluginFoldersFile();        // dataDir() / "plugin_folders.xml"
juce::File pluginPreferencesFile();    // dataDir() / "plugin_preferences.json"
juce::File pluginCapabilitiesFile();   // dataDir() / "plugin_capabilities.json"
juce::File parameterDetectorLog();     // dataDir() / "param_detector.log"

// ---------------------------------------------------------------------------
// Resolution
// ---------------------------------------------------------------------------

/** Read env vars + (if loaded) Config and update the cached resolved roots.
 *
 *  Safe to call from anywhere; cheap. Called twice during startup:
 *    1. Before the file logger is created (Config not yet loaded — env vars
 *       and OS defaults take effect).
 *    2. After Config::load() — picks up persisted user overrides.
 *
 *  Also safe to call after Config::set{Data,Presets,Render}Dir at runtime to
 *  apply the change to subsequent path queries (the data-dir knob still
 *  requires a restart for full effect because file handles are already open;
 *  that's a UX choice, not a technical limit of resolve()).
 */
void resolve();

/** True iff MAGDA_DATA_DIR / MAGDA_PRESETS_DIR / MAGDA_RENDER_DIR is currently
 *  in effect for the corresponding root. Used by the Paths preferences page
 *  to mark a knob as "overridden by env var — Config setting is ignored". */
bool dataDirOverriddenByEnv();
bool presetsDirOverriddenByEnv();
bool renderDirOverriddenByEnv();
bool agentsDirOverriddenByEnv();

}  // namespace magda::paths
