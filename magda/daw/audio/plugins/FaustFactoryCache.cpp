// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/FaustFactoryCache.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <list>
#include <mutex>
#include <optional>
#include <set>

#include "FaustBackend.hpp"
#include "plugins/InternalPluginRegistry.hpp"

namespace magda::faust {

using daw::audio::PatchStatus;

namespace {

/** @brief A file the source imported, as it was when the source compiled. */
struct ImportedFile {
    juce::File file;
    juce::int64 modifiedMs = 0;
    juce::int64 size = 0;

    explicit ImportedFile(const juce::File& imported)
        : file(imported),
          modifiedMs(file.getLastModificationTime().toMilliseconds()),
          size(file.getSize()) {}

    bool unchanged() const {
        return file.getLastModificationTime().toMilliseconds() == modifiedMs &&
               file.getSize() == size;
    }
};

/// The .lib and .dsp names @p source has in quotes: every import(), library() and component().
std::vector<juce::String> quotedFileNames(const std::string& source) {
    std::vector<juce::String> names;
    for (auto open = source.find('"'); open != std::string::npos;) {
        const auto close = source.find_first_of("\"\n", open + 1);
        if (close == std::string::npos)
            break;
        const auto name = source.substr(open + 1, close - open - 1);
        if (source[close] == '"' && (name.ends_with(".lib") || name.ends_with(".dsp"))) {
            names.push_back(juce::String::fromUTF8(name.c_str()));
            open = source.find('"', close + 1);
        } else {
            // Unbalanced quotes, in a comment say, leave this one as a possible opening quote.
            open = source[close] == '"' ? close : source.find('"', close + 1);
        }
    }
    return names;
}

/// The files @p source imports, and the ones those import. Read from the text, because the
/// interpreter backend's getLibraryList() is always empty.
std::vector<ImportedFile> importsOf(const std::string& source,
                                    const std::vector<std::string>& arguments) {
    std::vector<juce::File> folders{juce::File::getCurrentWorkingDirectory()};
    for (std::size_t i = 1; i < arguments.size(); ++i)
        if (arguments[i - 1] == "-I")
            folders.push_back(
                folders.front().getChildFile(juce::String::fromUTF8(arguments[i].c_str())));

    // An imported file's own folder joins the search, as it does in libfaust, which can resolve a
    // name that was not found before.
    std::vector<ImportedFile> imports;
    std::set<juce::File> found;
    const auto sourceNames = quotedFileNames(source);
    std::set<juce::String> names(sourceNames.begin(), sourceNames.end());
    for (auto foundMore = true; foundMore;) {
        foundMore = false;
        for (const auto& folder : std::set<juce::File>(folders.begin(), folders.end())) {
            for (const auto& name : std::set<juce::String>(names)) {
                const auto file = folder.getChildFile(name);
                if (!file.existsAsFile() || !found.insert(file).second)
                    continue;

                foundMore = true;
                imports.emplace_back(file);
                folders.push_back(file.getParentDirectory());
                std::ranges::move(quotedFileNames(file.loadFileAsString().toStdString()),
                                  std::inserter(names, names.end()));
            }
        }
    }
    return imports;
}

struct CachedFactory {
    std::string name;
    std::string source;
    std::vector<std::string> arguments;
    std::vector<ImportedFile> imports;
    std::shared_ptr<Factory> factory;  // null for a source that failed
    std::string error;

    bool isFor(const std::string& otherName, const std::string& otherSource,
               const std::vector<std::string>& otherArguments) const {
        return name == otherName && arguments == otherArguments && source == otherSource;
    }

    bool isCurrent() const {
        return std::ranges::all_of(imports, &ImportedFile::unchanged);
    }
};

struct Cache {
    /// Held through a compile. libfaust's factory table has no lock of its own around deletion,
    /// so factories are deleted under this too.
    std::mutex compiling;

    /// Held briefly, so a lookup never waits for a compile. Taken after `compiling`.
    std::mutex lookup;
    std::list<CachedFactory> entries;  // most recently used first
    std::vector<Factory*> released;    // waiting for a thread that holds `compiling`

    std::atomic<int> compiles{0};
};

thread_local int compilesOnThisThread = 0;

// Never destroyed: libfaust's own factory table is a static that could go first.
Cache& cache() {
    static auto* instance = new Cache;
    return *instance;
}

/// Outside `lookup`: letting go of a factory takes it.
void deleteReleased(Cache& shared) {
    std::vector<Factory*> released;
    {
        const std::scoped_lock lock(shared.lookup);
        released.swap(shared.released);
    }
    for (auto* factory : released)
        deleteFactory(factory);
}

std::shared_ptr<Factory> compileFactory(const std::string& name, const std::string& source,
                                        const std::vector<std::string>& arguments,
                                        std::string& errorOut) {
    std::vector<const char*> argv;
    argv.reserve(arguments.size());
    for (const auto& argument : arguments)
        argv.push_back(argument.c_str());

    const auto number = ++cache().compiles;
    ++compilesOnThisThread;

    // libfaust answers with a factory it still has for the same text, whatever its imports hold
    // now, so no two compiles hand it the same text.
    const auto distinctSource = source + "\n// compile " + std::to_string(number);
    auto* factory = createFactoryFromString(name, distinctSource, static_cast<int>(argv.size()),
                                            argv.data(), errorOut);
    if (factory == nullptr)
        return nullptr;

    return {factory, [](Factory* released) {
                const std::scoped_lock lock(cache().lookup);
                cache().released.push_back(released);
            }};
}

/// Moves the entries past the idle limit out of @p entries, for the caller to destroy.
std::list<CachedFactory> takeOldestIdle(std::list<CachedFactory>& entries) {
    std::list<CachedFactory> dropped;
    std::size_t idle = 1;  // the newest entry, which its caller still holds
    for (auto entry = std::next(entries.begin()); entry != entries.end();) {
        const auto next = std::next(entry);
        if (entry->factory.use_count() <= 1 && ++idle > kMaxIdleFactories)
            dropped.splice(dropped.end(), entries, entry);
        entry = next;
    }
    return dropped;
}

/** @brief The cached answer, moved to the front, or nothing when the source has to be compiled. */
std::optional<CachedFactory> findCached(const std::string& name, const std::string& source,
                                        const std::vector<std::string>& arguments,
                                        FailedCompile failed) {
    auto& shared = cache();
    const std::scoped_lock lock(shared.lookup);
    const auto found = std::ranges::find_if(shared.entries, [&](const CachedFactory& entry) {
        return entry.isFor(name, source, arguments);
    });
    if (found == shared.entries.end() || !found->isCurrent() ||
        (found->factory == nullptr && failed == FailedCompile::Retry))
        return std::nullopt;

    shared.entries.splice(shared.entries.begin(), shared.entries, found);
    return *found;
}

void remember(CachedFactory compiled) {
    auto& shared = cache();
    std::list<CachedFactory> dropped;
    {
        const std::scoped_lock lock(shared.lookup);
        const auto replaced = std::ranges::find_if(shared.entries, [&](const auto& entry) {
            return entry.isFor(compiled.name, compiled.source, compiled.arguments);
        });
        if (replaced != shared.entries.end())
            dropped.splice(dropped.end(), shared.entries, replaced);
        shared.entries.push_front(std::move(compiled));
        dropped.splice(dropped.end(), takeOldestIdle(shared.entries));
    }
}

}  // namespace

std::shared_ptr<Factory> sharedFactory(const std::string& name, const std::string& source,
                                       const std::vector<std::string>& arguments,
                                       std::string& errorOut, FailedCompile failed) {
    const auto answer = [&errorOut](const CachedFactory& entry) {
        if (entry.factory == nullptr)
            errorOut = entry.error;
        return entry.factory;
    };

    if (const auto cached = findCached(name, source, arguments, failed))
        return answer(*cached);

    auto& shared = cache();
    const std::scoped_lock lock(shared.compiling);
    if (const auto cached = findCached(name, source, arguments, failed))
        return answer(*cached);

    deleteReleased(shared);
    CachedFactory compiled{.name = name,
                           .source = source,
                           .arguments = arguments,
                           // Before the compile, so an edit made during it is noticed.
                           .imports = importsOf(source, arguments)};
    compiled.factory = compileFactory(name, source, arguments, compiled.error);
    remember(compiled);
    deleteReleased(shared);
    return answer(compiled);
}

PatchStatus factoryStatus(const std::string& name, const std::string& source,
                          const std::vector<std::string>& arguments) {
    const auto cached = findCached(name, source, arguments, FailedCompile::Reuse);
    if (!cached)
        return PatchStatus::NotCompiled;
    return cached->factory != nullptr ? PatchStatus::Compiled : PatchStatus::Failed;
}

bool canCompileInBackground() {
    return kInstancesLeaveFactoryTableAlone;
}

int factoryCompileCount() {
    return cache().compiles.load();
}

int factoryCompilesOnThisThread() {
    return compilesOnThisThread;
}

}  // namespace magda::faust
