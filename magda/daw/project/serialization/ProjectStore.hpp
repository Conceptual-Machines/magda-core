// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>

namespace magda {

/** @brief A project's content-addressed store, `<name>_Versions` beside its .mgd (#3130).
 *  The .mgd becomes a manifest naming its document's slices, each a blob in `objects/`. */
class ProjectStore {
  public:
    explicit ProjectStore(const juce::File& projectFile);

    juce::File directory() const;
    juce::File manifestsDirectory() const;
    /// A project is versioned once its store directory exists.
    bool exists() const;
    static bool isManifest(const juce::var& json);

    /// Slices @p document, writes the slices the store lacks, and returns the manifest.
    std::optional<juce::var> writeSlices(const juce::var& document, juce::String& error);
    /// Replaces the project file with @p manifest in one rename (ReplaceFile on Windows).
    bool swapManifest(const juce::var& manifest, juce::String& error);
    bool save(const juce::var& document, juce::String& error);
    /// The document @p manifest names; nullopt when a slice is missing or corrupt.
    std::optional<juce::var> resolve(const juce::var& manifest, juce::String& error) const;
    /// Deletes blobs named by neither @p tip nor a frozen manifest; returns how many.
    int collectGarbage(const juce::var& tip);

    int blobsWritten() const {
        return blobsWritten_;
    }

    /// @p value with keys sorted at every level, on one line: equal states give equal bytes.
    static juce::String canonical(const juce::var& value);

  private:
    juce::File projectFile_;
    juce::File objects_;
    int blobsWritten_ = 0;

    juce::File blobFile(const juce::String& hash) const;
    juce::String put(const juce::var& value, juce::String& error);
    std::optional<juce::var> get(const juce::String& hash, juce::String& error) const;
};

bool readCompressedJson(const juce::File& file, juce::var& out, juce::String& error);
/// Writes @p text gzip-compressed beside @p file, then swaps it in.
bool writeCompressedText(const juce::File& file, const juce::String& text, juce::String& error);

}  // namespace magda
