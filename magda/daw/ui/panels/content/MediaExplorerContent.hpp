// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include <array>
#include <string>
#include <utility>

#include "../../../engine/AudioEngine.hpp"
#include "../../components/common/PreviewOutputCallback.hpp"
#include "../../components/common/PreviewStretchSource.hpp"
#include "../../components/common/SvgButton.hpp"
#include "PanelContent.hpp"
#include "SearchTextEditor.hpp"

namespace magda::daw::ui {

class MediaDbBrowserContent;  // forward decl — defined in MediaDbBrowserContent.hpp

/**
 * @brief Media explorer panel content
 *
 * File browser for media files (audio samples, MIDI, presets, clips) with preview functionality.
 */
class MediaExplorerContent : public PanelContent,
                             public juce::FileBrowserListener,
                             public juce::ChangeListener,
                             public juce::Timer,
                             public juce::KeyListener {
  public:
    MediaExplorerContent();
    ~MediaExplorerContent() override;

    PanelContentType getContentType() const override {
        return PanelContentType::MediaExplorer;
    }

    PanelContentInfo getContentInfo() const override {
        return {PanelContentType::MediaExplorer, "Samples", "Browse audio samples", "Sample"};
    }

    void paint(juce::Graphics& g) override;
    void resized() final;
    void lookAndFeelChanged() override;

    void onActivated() override;
    void onDeactivated() override;

    /**
     * @brief Set the audio engine reference for audio preview functionality
     * Uses the shared device manager to avoid conflicts with main audio
     */
    void setAudioEngine(magda::AudioEngine* engine);

    // FileBrowserListener
    void selectionChanged() override;
    void fileClicked(const juce::File& file, const juce::MouseEvent& e) override;
    void fileDoubleClicked(const juce::File& file) override;
    void browserRootChanged(const juce::File& newRoot) override;

    // ChangeListener (for transport state changes)
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    // Mouse event overrides (Component already is a MouseListener)
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    // KeyListener — intercepts LEFT/RIGHT on the filesystem file list to
    // stop / replay the current preview (issue #1339). UP/DOWN are left
    // to FileListComponent's built-in selection handling, which already
    // routes through selectionChanged() and triggers autoplay.
    // The `using` un-hides the inherited Component::keyPressed(KeyPress)
    // overload that the two-arg KeyListener override would otherwise
    // shadow (-Woverloaded-virtual).
    bool keyPressed(const juce::KeyPress& key, juce::Component* origin) override;
    /** @brief Cmd+F focuses the search box while the panel has focus. */
    bool keyPressed(const juce::KeyPress& key) override;

  private:
    // Routes a click on the audio/MIDI/preset type icon to either the
    // file-mode multi-toggle filter or the library-mode radio kind selector.
    void onTypeIconClicked(magda::SvgButton* clicked);

    /// The library kind each search-bar type icon selects.
    std::array<std::pair<std::string, magda::SvgButton*>, 4> libraryKindButtons() const;
    /// Lights the icon of libraryKind_ and no other.
    void showLibraryKind();
    std::string libraryKind_ = "audio";

    // Top Bar Components
    juce::ComboBox sourceSelector_;               // Left: Source dropdown (User, Library, etc.)
    SearchTextEditor searchBox_{"Search media"};  // Center-left: Search
    std::unique_ptr<magda::SvgButton> audioFilterButton_;        // Center: Audio type filter
    std::unique_ptr<magda::SvgButton> midiFilterButton_;         // Center: MIDI type filter
    std::unique_ptr<magda::SvgButton> presetFilterButton_;       // Center: Preset type filter
    std::unique_ptr<magda::SvgButton> progressionFilterButton_;  // Center: Progression filter
    juce::ComboBox viewModeSelector_;                            // Right: View mode dropdown

    // Navigation buttons (may be moved to sidebar later)
    juce::TextButton homeButton_;
    juce::TextButton musicButton_;
    juce::TextButton desktopButton_;
    juce::TextButton browseButton_;

    // Preview controls
    std::unique_ptr<magda::SvgButton> playButton_;
    std::unique_ptr<magda::SvgButton> stopButton_;
    std::unique_ptr<magda::SvgButton> autoPlayButton_;
    std::unique_ptr<magda::SvgButton> syncButton_;
    // Shows the name row and waveform; off leaves only the transport row (#3115).
    std::unique_ptr<magda::SvgButton> detailsButton_;
    juce::Slider volumeSlider_;  // dB
    juce::Label volumeDbLabel_;

    // Metadata display: file name, then "bpm · length · rate · bits" on the right.
    juce::Label fileInfoLabel_;
    juce::Label formatLabel_;

    // Waveform thumbnail preview
    class ThumbnailComponent;
    std::unique_ptr<ThumbnailComponent> thumbnailComponent_;

    // Sidebar navigation
    class SidebarComponent;
    std::unique_ptr<SidebarComponent> sidebarComponent_;

    // File browser. Shown either as a flat list or a directory tree (#1699);
    // the choice is a Config-persisted toggle and swapping recreates the
    // browser component with the matching FileBrowserComponent flags.
    bool treeView_ = false;
    void setupFileBrowser(const juce::File& initialRoot);
    void teardownFileBrowser();

    // Re-appliable theme-derived widget colours (called from the constructor
    // and lookAndFeelChanged so a live theme switch restyles the panel).
    void applyThemeColours();
    void applyFileBrowserThemeColours();
    void rebuildFileBrowser();

    // Recursive search (#1699 follow-up): while a search term is active in
    // filesystem mode, a flat results list of matches found anywhere under
    // the current root replaces the browser — searching no longer requires
    // drilling into the folder that holds the samples.
    class SearchResultsComponent;
    std::unique_ptr<SearchResultsComponent> searchResults_;
    void updateSearchResults();
    void searchResultSelected(const juce::File& file);
    void searchResultClicked(const juce::File& file, const juce::MouseEvent& e);
    std::unique_ptr<juce::FileFilter> mediaFileFilter_;
    std::unique_ptr<juce::FileBrowserComponent> fileBrowser_;
    std::unique_ptr<juce::FileChooser> fileChooser_;  // Persisted for async callbacks
    // Persisted for the "Move folder in library..." async callback.
    std::unique_ptr<juce::FileChooser> moveFolderChooser_;

    // Library / DB mode (issue #768 — Phase F1+F2)
    // The file browser and dbBrowser_ share the same bounds; only one is
    // visible at a time. Visibility, sidebar highlight, file-browser root,
    // db-browser kind filter, and type-icon toggle state are *all* derived
    // from currentView_. Mutation goes through applyView() — never set
    // those properties directly.
    std::unique_ptr<MediaDbBrowserContent> dbBrowser_;

    enum class SidebarTarget { Project, Disk, Library, Favorite };
    struct ViewState {
        enum class Mode { Filesystem, Library } mode = Mode::Filesystem;
        SidebarTarget sidebar = SidebarTarget::Disk;
        juce::File filesystemRoot;  // meaningful when mode == Filesystem
    };
    ViewState currentView_;
    void applyView(const ViewState& target);

    // Helper: best initial Filesystem root — saved default, then Music,
    // then Home. Always returns an existing directory.
    [[nodiscard]] static juce::File pickStartupFilesystemRoot();

    // Public-facing query equivalent of the old libraryMode_ flag, used by
    // the type-icon click handler to know whether it's driving DB kind or
    // file-type filter.
    [[nodiscard]] bool inLibraryMode() const noexcept {
        return currentView_.mode == ViewState::Mode::Library;
    }

    // Active media type filters
    bool audioFilterActive_ = true;
    bool midiFilterActive_ = false;
    bool presetFilterActive_ = false;
    // Library-mode only (kind='progression'); not persisted to Config.
    bool progressionFilterActive_ = false;
    juce::String searchTerm_;

    // Audio engine reference for shared device manager
    magda::AudioEngine* audioEngine_ = nullptr;

    // Audio preview
    juce::AudioFormatManager formatManager_;
    juce::AudioSourcePlayer audioSourcePlayer_;
    std::unique_ptr<juce::AudioTransportSource> transportSource_;
    std::unique_ptr<juce::AudioFormatReaderSource> readerSource_;
    std::unique_ptr<magda::PreviewStretchSource> stretchSource_;
    /// The previewed file's library tempo; 0 when it has none, so Sync leaves it alone.
    double previewFileBpm_ = 0.0;
    /// Follows project tempo changes while a synced preview plays.
    juce::TimedCallback tempoPoll_{[this] { updatePreviewRate(); }};

    // Preview output channel routing wrapper
    std::unique_ptr<magda::PreviewOutputCallback> previewCallback_;

    juce::File currentPreviewFile_;
    bool isPlaying_ = false;
    bool previewLockedForIndexing_ = false;

    // Drag detection
    juce::File fileForDrag_;
    juce::Point<int> mouseDownPosition_;
    bool isDraggingFile_ = false;

    // Sticky multi-selection: JUCE's FileListComponent collapses the selection to
    // the clicked row on plain mouseDown, which makes it impossible to drag a
    // multi-selection out without a modifier. We remember the last ≥2-file
    // selection and keep it as the drag payload as long as the user keeps
    // clicking within that set. We also snapshot the row indices so we can
    // restore the visual multi-selection after an external drag completes.
    juce::Array<juce::File> stickySelection_;
    juce::SparseSet<int> stickyRowSelection_;

    // Helper methods
    void timerCallback() override;
    void setupAudioPreview();
    void loadFileForPreview(const juce::File& file);
    void playPreview();
    void stopPreview();
    // Restart the current preview from t=0, even if it's already playing.
    // playPreview() short-circuits when isPlaying_ is true, so the RIGHT
    // arrow / DB browser onPreviewReplayRequest path goes through this
    // wrapper instead of calling playPreview() directly.
    void restartPreview();
    void setPreviewLockedForIndexing(bool locked);
    /** @brief Stretch to the project tempo when Sync is on and the file has a tempo. */
    void updatePreviewRate();

    // Painted chrome placed by resized().
    static constexpr int kFilterSegments = 4;
    juce::Rectangle<int> filterGroupBounds_;
    juce::Rectangle<int> previewBounds_;
    void updateFileInfo(const juce::File& file);
    void navigateToDirectory(const juce::File& directory);
    void updateMediaFilter();
    juce::String getMediaFilterPattern() const;
    static bool isMagdaClip(const juce::File& file);
    static bool isPresetFile(const juce::File& file);
    static juce::String formatFileSize(int64_t bytes);
    static juce::String formatDuration(double seconds);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MediaExplorerContent)
};

}  // namespace magda::daw::ui
