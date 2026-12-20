// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// App-wide owner of the media database state (issue #768).
//
// Lazily opens the SQLite file under MAGDA's data dir on first access,
// and tries to load the CLAP encoders + RoBERTa tokenizer from the
// adjacent "models" subdirectory. Missing model files are not fatal —
// the rest of the app gets nullable encoders so search degrades to
// "FTS BM25 + filters" (the no-AI-pack story).
//
// Singleton pattern matches LlamaModelManager / AudioThumbnailManager:
// long-lived for the app's lifetime, init costs paid once.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>

#include "PresetDbIndexer.hpp"

namespace magda::media {

// True when the build includes the ONNX-backed CLAP encoders (semantic
// text→audio search, zero-shot tagging). Currently false on Intel macOS;
// see CMakeLists.txt for the gate.
constexpr bool clapBackendAvailable() noexcept {
#if defined(MAGDA_HAVE_CLAP) && MAGDA_HAVE_CLAP
    return true;
#else
    return false;
#endif
}

class MediaDatabase;
class ClapAudioEncoder;
class ClapTextEncoder;
class RobertaTokenizer;

class MediaDbContext {
  public:
    static MediaDbContext& getInstance();

    // Idempotent. Returns true if the database is open. Encoder + tokenizer
    // status is reported separately via the accessors below.
    bool ensureInitialized();

    // Reset everything (closes DB + drops encoders). Mainly useful in tests.
    void shutdown();

    [[nodiscard]] bool isReady() const noexcept;
    [[nodiscard]] bool hasAudioEncoder() const noexcept;
    [[nodiscard]] bool hasTextSearch() const noexcept;  // tokenizer + textEncoder both loaded

    // Runtime "loaded into memory" check — distinct from the file-on-disk
    // checks above. True once the underlying ORT session / tokenizer has
    // been instantiated (whether by lazy access or explicit preload).
    [[nodiscard]] bool isAudioEncoderLoaded() const noexcept;
    [[nodiscard]] bool isTextEncoderLoaded() const noexcept;
    [[nodiscard]] bool isTokenizerLoaded() const noexcept;

    // True while at least one model is currently being instantiated
    // (preloadModels in progress, or a lazy accessor mid-construction on
    // some other thread). Polled by the DB browser's status indicator.
    [[nodiscard]] bool isLoadInProgress() const noexcept;

    // Force the lazy-loaded models into memory now. No-op for any file that
    // isn't on disk. Safe to call from any thread.
    void preloadModels();

    // Drop the in-memory ORT sessions / tokenizer; files on disk stay.
    // Subsequent lazy-access reloads on demand.
    void unloadModels();

    // Delete every row in the media DB (files, embeddings, tags, FTS,
    // metadata). Keeps the schema so the next query path is the normal
    // "library is empty" branch rather than first-time init. Returns
    // true on success.
    bool wipeAll();
    [[nodiscard]] std::uint64_t mediaRevision() const noexcept;
    void bumpMediaRevision() noexcept;

    /** @brief Index the user's presets and the factory presets; drops an earlier factory folder's
     * rows. Needs ensureInitialized(). */
    PresetDbIndexer::Stats indexPresets();

    // Force the singleton to release the open DB connection and forget
    // its initAttempted_ latch. Called by the Preferences UI when the
    // user changes the media DB directory so the next access opens the
    // new file instead of continuing to point at the old one.
    void resetForReopen();

    MediaDatabase& db();
    // Shared, so a job keeps its model alive through an unload (#3734). Loads on first use.
    std::shared_ptr<ClapAudioEncoder> audioEncoder() noexcept;
    std::shared_ptr<ClapTextEncoder> textEncoder() noexcept;
    std::shared_ptr<RobertaTokenizer> tokenizer() noexcept;

    // Path helpers. The DB file is fixed at dataDir/MediaDB/media.db; model
    // files live in dataDir/MediaDB/models/ (Phase F's download UI will place
    // them there).
    [[nodiscard]] static std::filesystem::path dbPath();
    [[nodiscard]] static std::filesystem::path modelsDir();
    [[nodiscard]] std::filesystem::path midiClipsDir() const;
    [[nodiscard]] std::filesystem::path progressionsDir() const;
    [[nodiscard]] std::filesystem::path audioModelPath() const;
    [[nodiscard]] std::filesystem::path textModelPath() const;
    [[nodiscard]] std::filesystem::path tokenizerJsonPath() const;

    MediaDbContext(const MediaDbContext&) = delete;
    MediaDbContext& operator=(const MediaDbContext&) = delete;

  private:
    MediaDbContext();
    ~MediaDbContext();

    std::unique_ptr<MediaDatabase> db_;
    template <typename Model, typename File>
    std::shared_ptr<Model> loadModel(std::shared_ptr<Model>& slot, std::mutex& loading,
                                     File&& fileOf) noexcept;
    void dropModels() noexcept;

    // The three slots are read and written under modelsMutex_; each load holds its own mutex
    // too, so two threads never build the same model.
    mutable std::mutex modelsMutex_;
    std::mutex audioLoading_;
    std::mutex textLoading_;
    std::mutex tokenizerLoading_;
    std::shared_ptr<ClapAudioEncoder> audioEnc_;
    std::shared_ptr<ClapTextEncoder> textEnc_;
    std::shared_ptr<RobertaTokenizer> tokenizer_;
    bool initAttempted_ = false;
    // Counter rather than bool so concurrent loads (audio + text + tokenizer
    // from preloadModels, or a worker triggering text-encoder load while
    // the indexer triggers audio-encoder load) all show as "loading".
    std::atomic<int> loadInProgress_{0};
    std::atomic<std::uint64_t> mediaRevision_{0};
};

}  // namespace magda::media
