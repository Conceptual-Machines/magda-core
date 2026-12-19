// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Media database browser content (issue #768 — Phase F2).
//
// Shows one kind of library row at a time (#3468). Samples, clips and
// progressions get family, shape, key, BPM and tonal filters and columns;
// presets get type, device and role filters and type, device and format
// columns. Tags, the results table and the empty state are shared.
//
// Parent component (MediaExplorerContent) drives the search by calling
// setQueryText() whenever the shared search box changes. Selection fires
// onFileSelected so the parent's audio preview path can stay in one place.

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../../../media_db/MediaDatabase.hpp"
#include "../../../media_db/MediaDbIndexer.hpp"
#include "../../../media_db/MediaDbQuery.hpp"
#include "../../components/common/SvgButton.hpp"
#include "../../components/common/ToggleSwitch.hpp"
#include "MediaDbFilterWidgets.hpp"
#include "PresetCategoryTree.hpp"

namespace magda::daw::ui {

class MediaDbBrowserContent : public juce::Component, private juce::Timer {
  public:
    // isPopOutInstance: true when this is the content of a detached pop-out
    // window (suppresses its own pop-out button and skips the empty-state hint
    // about indexing — the docked instance owns that path).
    explicit MediaDbBrowserContent(bool isPopOutInstance = false, std::string kind = "audio");
    ~MediaDbBrowserContent() override;

    // Push the current search box text. Triggers a query refresh.
    void setQueryText(const juce::String& text);

    // Re-run the current query. Useful after indexing finishes or filters change.
    void refresh();

    // Kick off a background scan of `dir` and update the status label as
    // it progresses. Called from the file-browser's folder-right-click
    // menu. Mode controls how existing rows are treated — see
    // MediaDbIndexer::Mode for the three semantics (Incremental, OnlyNew,
    // ForceAll).
    void startIndexing(const juce::File& dir, magda::media::MediaDbIndexer::Mode mode =
                                                  magda::media::MediaDbIndexer::Mode::Incremental);
    void requestStopIndexing();

    /**
     * @brief Shows one kind: "audio", "clip", "preset" or "progression".
     *
     * Presets get their own columns and filters; the other kinds share the sample ones. Re-runs
     * the search, and passes the kind on to an open pop-out.
     */
    void setKindFilter(std::string kind);

    // Fired when the user clicks a result row OR selects a different row
    // via the keyboard. The parent uses this to drive audition / autoplay,
    // so keyboard nav (UP/DOWN/PgUp/PgDn/Home/End) needs to fire it too —
    // not only mouse clicks. See ResultsTable::keyPressed.
    std::function<void(const juce::File&)> onFileSelected;

    /// The row's play button: audition @p file now, whatever Auto says.
    std::function<void(const juce::File&)> onPlayRequested;

    // Keyboard transport hooks for the results list (issue #1339):
    //   LEFT  arrow → onPreviewStopRequest  (stop the current preview)
    //   RIGHT arrow → onPreviewReplayRequest (restart preview from 0)
    // Parent (MediaExplorerContent) owns the audio transport, so these
    // bubble out instead of being handled here.
    std::function<void()> onPreviewStopRequest;
    std::function<void()> onPreviewReplayRequest;

    // Indexing-progress callbacks. Empty string in onIndexingStatus means
    // "no indexing in progress" — the parent component uses these to
    // surface scan status in shared UI (e.g. the preview area) so it's
    // visible regardless of which browser mode the user is on.
    std::function<void(const juce::String&)> onIndexingStatus;
    std::function<void(bool)> onIndexingActiveChanged;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;
    void visibilityChanged() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;

  private:
    class ResultsTableModel;
    class PopOutWindow;
    class HeaderLookAndFeel;

    // TableListBox subclass that remembers the selection before JUCE's
    // RowComp collapses it. Pill-click bulk semantics need that snapshot
    // because cellClicked fires after selection handling.
    class ResultsTable : public juce::TableListBox {
      public:
        void mouseDown(const juce::MouseEvent& e) override {
            preClickSelection_ = getSelectedRows();
            juce::TableListBox::mouseDown(e);
        }

        void selectedRowsChanged(int row) override {
            preClickSelection_ = lastKnownSelection_;
            lastKnownSelection_ = getSelectedRows();
            juce::TableListBox::selectedRowsChanged(row);
        }

        // Keyboard handling for issue #1339 — make UP/DOWN navigation
        // audition the highlighted row (the model's cellClicked path only
        // fires on mouse) and bind LEFT/RIGHT to stop / replay-from-zero.
        // We intercept *after* the base class moves the selection so we
        // can read the post-move row, and only fire when the row actually
        // changed (avoids re-trigger when arrowing past the list edge).
        bool keyPressed(const juce::KeyPress& key) override;

        void syncSelectionSnapshot() {
            lastKnownSelection_ = getSelectedRows();
            preClickSelection_ = lastKnownSelection_;
        }

        juce::SparseSet<int> preClickSelection_;

        // Wired from MediaDbBrowserContent ctor. Fired with the new row
        // index after a keyboard nav key changes the selection.
        std::function<void(int row)> onKeyboardRowSelected;
        // Wired from MediaDbBrowserContent ctor; forwarded to the parent
        // browser's transport via the public onPreviewStop/Replay hooks.
        std::function<void()> onStopRequest;
        std::function<void()> onReplayRequest;

      private:
        juce::SparseSet<int> lastKnownSelection_;
    };

    void runSearch();
    // New-query entry points: resets pagination to the initial page and
    // clears similar-sounds mode before calling runSearch().
    void restartSearch();

    // Re-appliable theme-derived widget colours (called from the constructor
    // and lookAndFeelChanged so a live theme switch restyles the panel).
    void applyThemeColours();
    // Enter similar-sounds mode: re-run the query as a cosine search
    // around the given file's audio embedding instead of text / FTS.
    // Cleared by the next restartSearch().
    void findSimilarTo(std::int64_t seedFileId, const juce::String& seedName);
    void startAnalyzingFileIds(std::vector<std::int64_t> fileIds);
    void showEditRowDialog(std::int64_t fileId);
    void showBulkEditRowsDialog(std::vector<std::int64_t> fileIds);
    void resetRowsToDetected(const std::vector<std::int64_t>& fileIds);
    void deleteRowMetadata(const std::vector<std::int64_t>& fileIds);
    void saveMatchingClipValuesToLibrary(std::int64_t fileId);
    void recoverMissingFile(std::int64_t fileId);
    // When `fileIds` has more than one entry the family/shape choice is
    // applied to all of them; the `current*` argument is the clicked row's
    // value and only drives the tick mark next to that value in the menu.
    void showFamilyMenuForRow(std::vector<std::int64_t> fileIds, const juce::String& currentFamily,
                              juce::Point<int> screenPosition);
    void showShapeMenuForRow(std::vector<std::int64_t> fileIds, const juce::String& currentShape,
                             juce::Point<int> screenPosition);
    void deleteFileIdsWithConfirmation(std::vector<std::int64_t> fileIds);
    void removeDuplicateFilePathsWithConfirmation();
    void startIndexingWithOptions(const juce::File& dir, magda::media::MediaDbIndexer::Mode mode,
                                  magda::media::MediaDbIndexer::ScanTagOptions tagOptions);
    // Body of the indexing flow. Split out from startIndexingWithOptions so
    // the "Sample Analyzer not installed" warning can gate it on the user's
    // choice (Continue / Cancel) via an async alert callback.
    void runIndexing(const juce::File& dir, magda::media::MediaDbIndexer::Mode mode,
                     magda::media::MediaDbIndexer::ScanTagOptions tagOptions);
    void openPopOutWindow();
    void passKindToPopOut(const std::string& kind);
    magda::media::QueryFilters currentFilters() const;
    bool showingPresets() const {
        return kindFilter_ == "preset";
    }
    /// Shows the columns and filters of the current kind.
    void applyKindLayout();
    /// Reloads the device filter's options from the library; re-runs the search if its pick went.
    void refreshDeviceOptions();
    void refreshCategoryTree(const magda::media::QueryFilters& filters);
    magda::media::QuerySort currentSort() const;
    void setSortOrder(int columnId, bool ascending);
    void timerCallback() override;

    // Filter strip: pills, bpm range and tonal on one row; tag chips and pop-out below.
    FilterPill familyFilter_;
    FilterPill shapeFilter_;
    FilterPill keyFilter_;
    BpmRangeField bpmRange_;
    ToggleSwitch tonalSwitch_;
    juce::Label tonalLabel_;
    TagChipInput tagsFilter_;
    FilterPill presetTypeFilter_;
    FilterPill deviceFilter_;
    FilterPill roleFilter_;
    PresetCategoryTree categoryTree_;
    std::unique_ptr<magda::SvgButton> popOutButton_;
    juce::Rectangle<int> headerBand_;  // filter strip, painted as one band

    // Set from the search-bar kind icons in MediaExplorerContent via setKindFilter().
    std::string kindFilter_;
    std::optional<bool> layoutShowsPresets_;  // the layout applyKindLayout last set
    std::set<int> userHiddenColumns_;

    // Results
    std::unique_ptr<ResultsTableModel> resultsModel_;
    ResultsTable resultsTable_;  // resizable, reorderable column header
    juce::Label emptyState_;
    juce::Label statusLabel_;  // similar-mode status only; indexing status lives in parent strip
    std::unique_ptr<juce::ArrowButton> prevPageBtn_;
    std::unique_ptr<juce::ArrowButton> nextPageBtn_;
    juce::Label rangeLabel_;  // "1–100 of 312"
    juce::Label pageLabel_;   // "1 / 4"
    std::unique_ptr<HeaderLookAndFeel> headerLnf_;
    int hoveredRow_ = -1;

    // State
    juce::String queryText_;
    std::vector<magda::media::QueryResult> results_;
    bool isPopOutInstance_ = false;
    std::uint64_t observedMediaRevision_ = 0;
    magda::media::QuerySort sort_;

    // Pagination. Fixed page size; currentPage_ is 0-based. Prev / Next
    // buttons in the footer step the page index and re-run the same query
    // with a different OFFSET. Reset to 0 whenever the query / filters
    // change (restartSearch).
    static constexpr int kPageSize = 100;
    int currentPage_ = 0;
    /// Rows the current filter-only browse matches; -1 for text and similar searches.
    int totalMatching_ = -1;
    void updatePager();

    // Similar-sounds mode. When set, runSearch dispatches to
    // MediaDbQuery::similarTo using the seed file's audio embedding
    // instead of text/FTS. Any new query/filter clears this via
    // restartSearch so the user goes back to normal browse.
    std::optional<std::int64_t> similarToFileId_;
    juce::String similarToFileName_;  // displayed in the status strip

    juce::Component::SafePointer<PopOutWindow>
        popOutWindow_;  // tracked so re-clicks focus existing

    // Drag-in-flight gate: ListBox can call getDragSourceDescription
    // repeatedly during a single drag gesture as the drag-threshold is
    // probed. Without this flag we'd queue multiple OS drags behind one
    // another. Held until the drag's completion callback.
    bool dragInProgress_ = false;

    // Single-thread pool so indexing doesn't block the message thread. The
    // pool is created lazily on first index click so app startup pays nothing.
    std::unique_ptr<juce::ThreadPool> indexPool_;
    bool indexing_ = false;
    std::shared_ptr<std::atomic_bool> indexCancel_;

    // Single-thread pool for text-search queries. Text search triggers the
    // ONNX text encoder which costs multi-second on first load + a few
    // hundred ms per query — putting it on a worker keeps the UI fluid.
    // Filter-only queries stay synchronous (cheap SQL). searchGeneration_
    // drops stale results: an outdated worker callback finds its
    // generation has been bumped by a newer query and bails before
    // touching the table.
    std::unique_ptr<juce::ThreadPool> searchPool_;
    std::atomic<int> searchGeneration_{0};
    // Set true on teardown so queued / not-yet-started search jobs bail
    // immediately instead of making the destructor's drain wait on them.
    // shared_ptr (not a bare member) so a captured copy outlives the
    // component. The in-flight ONNX text-encoder load is uninterruptible, so
    // the destructor still drains unbounded — this just keeps the common case
    // (queued query behind a running one) from blocking the close.
    std::shared_ptr<std::atomic_bool> searchCancel_ = std::make_shared<std::atomic_bool>(false);

    // Worker-thread-owned SQLite connection. Built lazily on the first
    // search and reused across queries — opening a fresh connection per
    // query costs a sqlite3_open + schema check. Touched only by the
    // single search-pool worker; the dtor drains the pool before the
    // unique_ptr is destroyed so there's no race.
    std::unique_ptr<magda::media::MediaDatabase> searchDb_;
    void applySearchResultsToUi();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MediaDbBrowserContent)
};

}  // namespace magda::daw::ui
