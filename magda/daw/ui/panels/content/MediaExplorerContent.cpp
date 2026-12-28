// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MediaExplorerContent.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>

#include "../../../audio/io/AudioIOControl.hpp"
#include "../../../core/Config.hpp"
#include "../../../project/ProjectManager.hpp"
#include "../../components/common/InternalFileDrag.hpp"
#include "../../components/common/PreviewOutputCallback.hpp"
#include "../../components/common/SvgButton.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FileBrowserLookAndFeel.hpp"
#include "../../themes/FontManager.hpp"
#include "AudioThumbnailManager.hpp"
#include "BinaryData.h"
#include "MediaDbBrowserContent.hpp"
#include "MediaExplorerPreviewState.hpp"
#include "media_db/MediaDbMetadata.hpp"
#include "ui/state/TimelineController.hpp"
#include "ui/utils/AudioFileTypes.hpp"

namespace magda::daw::ui {

namespace {

constexpr double kPreviewMinDb = -60.0;
constexpr double kPreviewMaxDb = 6.0;
constexpr double kPreviewDefaultDb = -6.0;
const juce::String kMetaSep = juce::String::fromUTF8(" \xc2\xb7 ");

float previewGain(double db) {
    return juce::Decibels::decibelsToGain(static_cast<float>(db),
                                          static_cast<float>(kPreviewMinDb));
}

juce::String formatDb(double db) {
    if (db <= kPreviewMinDb)
        return juce::String::fromUTF8("-\xe2\x88\x9e dB");
    return juce::String(db, 1) + " dB";
}

}  // namespace

//==============================================================================
// ThumbnailComponent - Displays waveform thumbnail for selected file
//==============================================================================
class MediaExplorerContent::ThumbnailComponent : public juce::Component,
                                                 public juce::ChangeListener,
                                                 public juce::Timer {
  public:
    ThumbnailComponent() {
        stopIndexingButton_ = std::make_unique<magda::SvgButton>(
            "Stop Scan", BinaryData::server_stop_svg, BinaryData::server_stop_svgSize);
        stopIndexingButton_->setTooltip("Stop scanning after the current file");
        stopIndexingButton_->setOriginalColor(juce::Colour(0xffb3b3b3));
        stopIndexingButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        stopIndexingButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        stopIndexingButton_->setPressedColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        stopIndexingButton_->setBorderColor(ActiveTheme::getBorderColour());
        stopIndexingButton_->setCornerRadius(5.0f);
        stopIndexingButton_->setIconPadding(10.0f);
        stopIndexingButton_->setVisible(false);
        stopIndexingButton_->onClick = [this]() {
            stopIndexingButton_->setEnabled(false);
            if (onStopIndexing) {
                onStopIndexing();
            }
        };
        addChildComponent(*stopIndexingButton_);
    }

    ~ThumbnailComponent() override {
        stopTimer();
        detachThumbnailListener();
    }

    void setFile(const juce::File& file) {
        detachThumbnailListener();

        currentFile_ = file;
        playbackPosition_ = 0.0;
        if (file.existsAsFile()) {
            indexingStatus_.clear();
        }

        // Get and listen to new thumbnail
        if (file.existsAsFile()) {
            currentThumbnailPath_ = file.getFullPathName();
            if (auto* thumbnail = magda::AudioThumbnailManager::getInstance().getThumbnail(
                    currentThumbnailPath_)) {
                thumbnail->addChangeListener(this);
            }
        }

        updateStopIndexingButtonVisibility();
        repaint();
    }

    void setTransportSource(juce::AudioTransportSource* source) {
        transportSource_ = source;
    }

    void setPlaying(bool playing) {
        if (playing) {
            startTimerHz(30);  // ~30fps playhead updates
        } else {
            stopTimer();
            playbackPosition_ = 0.0;
            repaint();
        }
    }

    // While the media DB indexer is running it pushes its progress string
    // here so the preview area surfaces it even when the user is in the
    // filesystem browser. Empty -> no indexing in progress; paint reverts
    // to the normal waveform / "No file selected" behaviour.
    void setIndexingStatus(const juce::String& text) {
        if (text.isNotEmpty() && !indexingActive_ && currentFile_.existsAsFile()) {
            return;
        }
        if (indexingStatus_ == text) {
            return;
        }
        indexingStatus_ = text;
        updateStopIndexingButtonVisibility();
        repaint();
    }

    void setIndexingActive(bool active) {
        indexingActive_ = active;
        updateStopIndexingButtonVisibility();
        resized();
        repaint();
    }

    std::function<void()> onStopIndexing;

    // ChangeListener - called when thumbnail finishes loading
    void changeListenerCallback(juce::ChangeBroadcaster*) override {
        repaint();
    }

    void timerCallback() override {
        if (transportSource_ != nullptr && transportSource_->isPlaying()) {
            playbackPosition_ = transportSource_->getCurrentPosition();
        } else {
            playbackPosition_ = 0.0;
            stopTimer();
        }
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds();

        // Background
        g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
        g.fillRect(bounds);

        // Border
        g.setColour(ActiveTheme::getBorderColour());
        g.drawRect(bounds, 1);

        // Indexing status preempts everything else — the user explicitly
        // asked for scan progress to be visible whether they're on the
        // filesystem browser or the DB browser, and this panel is the one
        // shared place above the result lists.
        if (indexingStatus_.isNotEmpty() && !currentFile_.existsAsFile()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
            g.setFont(FontManager::getInstance().getUIFont(11.0F));
            if (indexingActive_) {
                bounds.removeFromRight(48);
            }
            g.drawFittedText(indexingStatus_, bounds.reduced(8), juce::Justification::centred, 3);
            return;
        }

        if (currentFile_.existsAsFile()) {
            auto* thumbnail = magda::AudioThumbnailManager::getInstance().getThumbnail(
                currentFile_.getFullPathName());

            if (thumbnail != nullptr && thumbnail->getTotalLength() > 0.0) {
                auto waveformBounds = bounds.reduced(4);
                magda::AudioThumbnailManager::getInstance().drawWaveform(
                    g, waveformBounds, currentFile_.getFullPathName(), 0.0,
                    thumbnail->getTotalLength(),
                    ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY), 1.0f);

                // Draw playhead
                if (playbackPosition_ > 0.0) {
                    double totalLength = thumbnail->getTotalLength();
                    float xPos = waveformBounds.getX() +
                                 static_cast<float>(playbackPosition_ / totalLength) *
                                     waveformBounds.getWidth();
                    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
                    g.drawVerticalLine(static_cast<int>(xPos),
                                       static_cast<float>(waveformBounds.getY()),
                                       static_cast<float>(waveformBounds.getBottom()));
                }
            } else {
                g.setColour(ActiveTheme::getSecondaryTextColour());
                g.setFont(FontManager::getInstance().getUIFont(11.0f));
                g.drawText("Loading waveform...", bounds, juce::Justification::centred);
            }
        } else {
            g.setColour(ActiveTheme::getSecondaryTextColour());
            g.setFont(FontManager::getInstance().getUIFont(11.0f));
            g.drawText("No file selected", bounds, juce::Justification::centred);
        }
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(8, 6);
        if (stopIndexingButton_) {
            stopIndexingButton_->setBounds(bounds.removeFromRight(38).reduced(1));
        }
    }

  private:
    void updateStopIndexingButtonVisibility() {
        const bool showStop =
            indexingActive_ && indexingStatus_.isNotEmpty() && !currentFile_.existsAsFile();
        if (stopIndexingButton_) {
            stopIndexingButton_->setVisible(showStop);
            stopIndexingButton_->setEnabled(showStop);
        }
    }

    void detachThumbnailListener() {
        if (currentThumbnailPath_.isNotEmpty()) {
            magda::AudioThumbnailManager::getInstance().removeThumbnailChangeListener(
                currentThumbnailPath_, this);
            currentThumbnailPath_.clear();
        }
    }

    juce::File currentFile_;
    juce::String currentThumbnailPath_;
    juce::AudioTransportSource* transportSource_ = nullptr;
    double playbackPosition_ = 0.0;
    juce::String indexingStatus_;
    bool indexingActive_ = false;
    std::unique_ptr<magda::SvgButton> stopIndexingButton_;
};

//==============================================================================
// SidebarComponent - Places and folder tree navigation
//==============================================================================
// An SvgButton that forwards right-clicks to a callback
class FavoriteButton : public magda::SvgButton {
  public:
    FavoriteButton(const juce::String& name)
        : SvgButton(name, BinaryData::sidebar_favorite_svg, BinaryData::sidebar_favorite_svgSize) {}

    std::function<void()> onRightClick;

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onRightClick) {
            onRightClick();
            return;
        }
        SvgButton::mouseDown(e);
    }
};

class MediaExplorerContent::SidebarComponent : public juce::Component {
  public:
    SidebarComponent() {
        // Setup icon buttons
        projectButton_ = std::make_unique<magda::SvgButton>(
            "Project", BinaryData::sidebar_project_svg, BinaryData::sidebar_project_svgSize);
        projectButton_->setToggleable(true);
        projectButton_->setClickingTogglesState(true);
        projectButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
        projectButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        projectButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        projectButton_->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        projectButton_->setActiveBackgroundColor(
            ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.15f));
        projectButton_->setCornerRadius(6.0f);
        projectButton_->setTooltip("Show the media files of the project.");
        projectButton_->onClick = [this]() {
            auto& pm = magda::ProjectManager::getInstance();
            // Prefer the media directory (works for both saved and unsaved projects)
            auto projectDir = pm.getMediaDirectory();
            // Fall back to project file's parent for saved projects without media dir
            if (!projectDir.isDirectory())
                projectDir = pm.getCurrentProjectFile().getParentDirectory();
            if (!projectDir.isDirectory())
                return;
            // Don't call selectButton here — applyView() in the parent is the
            // single writer of sidebar visual selection. We just announce intent.
            if (onLocationSelected)
                onLocationSelected(projectDir, SidebarTarget::Project);
        };
        addAndMakeVisible(*projectButton_);

        diskButton_ = std::make_unique<magda::SvgButton>("Disk", BinaryData::sidebar_disk_svg,
                                                         BinaryData::sidebar_disk_svgSize);
        diskButton_->setToggleable(true);
        diskButton_->setClickingTogglesState(true);
        diskButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
        diskButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        diskButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        diskButton_->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        diskButton_->setActiveBackgroundColor(
            ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.15f));
        diskButton_->setCornerRadius(6.0f);
        diskButton_->setTooltip("Show the folders on this computer.");
        diskButton_->onClick = [this]() {
            if (!onLocationSelected) {
                return;
            }
            // Disk target resolution lives in the parent (it knows how to pick
            // a sensible startup root the same way). We just send a sentinel
            // empty File — applyView() picks Music/Home/saved when needed.
            onLocationSelected(juce::File(), SidebarTarget::Disk);
        };
        addAndMakeVisible(*diskButton_);

        // Library/DB button — Phase F1 of media DB (issue #768). Switches the
        // main content area into "library mode" (media DB) rather than
        // navigating the filesystem. The DB-mode UI is the placeholder until
        // F2 lands; the click here only fires the mode-switch callback.
        libraryButton_ = std::make_unique<magda::SvgButton>(
            "Library", BinaryData::sidebar_library_svg, BinaryData::sidebar_library_svgSize);
        libraryButton_->setToggleable(true);
        libraryButton_->setClickingTogglesState(true);
        libraryButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
        libraryButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        libraryButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        libraryButton_->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        libraryButton_->setActiveBackgroundColor(
            ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.15f));
        libraryButton_->setCornerRadius(6.0f);
        libraryButton_->setTooltip("Show the media library: the files that MAGDA indexed.");
        libraryButton_->onClick = [this]() {
            if (onLibrarySelected) {
                onLibrarySelected();
            }
        };
        addAndMakeVisible(*libraryButton_);

        // Favorites viewport for scrolling
        favoritesContent_ = std::make_unique<juce::Component>();
        favoritesViewport_.setViewedComponent(favoritesContent_.get(), false);
        favoritesViewport_.setScrollBarsShown(true, false);
        favoritesViewport_.setScrollBarThickness(4);
        addAndMakeVisible(favoritesViewport_);

        // Load favorites from config
        rebuildFavoriteButtons();

        // Note: initial selection is driven by the parent (MediaExplorerContent)
        // via selectInitialDisk() at the end of its constructor — that way
        // startup goes through the same code path as a user click, keeping
        // sidebar state, browser visibility, and file-browser root in lock-step.
    }

    // Sidebar visual selection — single writer, called only from
    // MediaExplorerContent::applyView. Button onClick handlers no longer set
    // visual state themselves, so this method is the sole route to that
    // state and it always agrees with the current ViewState.
    void setSidebarVisual(SidebarTarget target, const juce::File& favoriteRoot = {}) {
        switch (target) {
            case SidebarTarget::Project:
                selectButton(projectButton_.get());
                break;
            case SidebarTarget::Disk:
                selectButton(diskButton_.get());
                break;
            case SidebarTarget::Library:
                selectButton(libraryButton_.get());
                break;
            case SidebarTarget::Favorite:
                // No persistent visual highlight on the favorite row — the
                // disk icon stays neutral and the favorite's own toggle was
                // already flipped by the click. For startup we just leave
                // everything de-selected if a favorite is the initial view
                // (very unlikely path).
                juce::ignoreUnused(favoriteRoot);
                break;
        }
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(ActiveTheme::getColour(ActiveTheme::SURFACE));

        // Right border
        g.setColour(ActiveTheme::getBorderColour());
        g.fillRect(getWidth() - 1, 0, 1, getHeight());

        // Separator line between nav buttons and favorites
        g.setColour(ActiveTheme::getBorderColour());
        g.fillRect(4, separatorY_, getWidth() - 9, 1);
    }

    void resized() override {
        auto bounds = getLocalBounds();

        const int iconSize = 24;
        const int padding = 6;

        bounds.removeFromTop(padding);

        auto centerX = (getWidth() - iconSize) / 2;

        projectButton_->setBounds(centerX, bounds.getY(), iconSize, iconSize);
        bounds.removeFromTop(iconSize + padding);

        diskButton_->setBounds(centerX, bounds.getY(), iconSize, iconSize);
        bounds.removeFromTop(iconSize + padding);

        libraryButton_->setBounds(centerX, bounds.getY(), iconSize, iconSize);
        bounds.removeFromTop(iconSize + padding);

        // Separator
        separatorY_ = bounds.getY();
        bounds.removeFromTop(padding);

        // Favorites viewport fills remaining space
        favoritesViewport_.setBounds(bounds);
        layoutFavoriteButtons();
    }

    void rebuildFavoriteButtons() {
        favoriteButtons_.clear();
        auto favorites = magda::Config::getInstance().getBrowserFavorites();

        for (const auto& path : favorites) {
            juce::File dir(path);
            auto btn = std::make_unique<FavoriteButton>(dir.getFileName());
            btn->setOriginalColor(juce::Colour(0xFFB3B3B3));
            btn->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
            btn->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
            btn->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
            btn->setTooltip(dir.getFileName() + ": " + path + ". Right-click for its menu.");

            auto pathCopy = path;
            btn->onClick = [this, pathCopy]() {
                if (onLocationSelected)
                    onLocationSelected(juce::File(pathCopy), SidebarTarget::Favorite);
            };

            btn->onRightClick = [this, pathCopy]() { showFavoriteContextMenu(pathCopy); };

            favoritesContent_->addAndMakeVisible(*btn);
            favoriteButtons_.push_back(std::move(btn));
        }

        layoutFavoriteButtons();
        repaint();
    }

    std::function<void(const juce::File&, SidebarTarget)> onLocationSelected;
    std::function<void()> onLibrarySelected;  // Fired when the DB / library icon is picked.

    bool canAddFavorite() const {
        return static_cast<int>(favoriteButtons_.size()) < kMaxFavorites;
    }

  private:
    void layoutFavoriteButtons() {
        const int iconSize = 24;
        const int btnPadding = 4;
        int totalHeight = 0;
        auto centerX = (favoritesViewport_.getWidth() - iconSize) / 2;

        for (size_t i = 0; i < favoriteButtons_.size(); ++i) {
            int y = static_cast<int>(i) * (iconSize + btnPadding);
            favoriteButtons_[i]->setBounds(centerX, y, iconSize, iconSize);
            totalHeight = y + iconSize;
        }

        favoritesContent_->setSize(favoritesViewport_.getWidth(), totalHeight);
    }

    void showFavoriteContextMenu(const std::string& path) {
        juce::PopupMenu menu;
        menu.addItem(1, "Remove from favorites");
        menu.addItem(2, "Set as default directory");

        menu.showMenuAsync(juce::PopupMenu::Options(), [this, path](int result) {
            if (result == 1) {
                // Remove
                auto favorites = magda::Config::getInstance().getBrowserFavorites();
                std::erase(favorites, path);
                magda::Config::getInstance().setBrowserFavorites(favorites);
                magda::Config::getInstance().save();
                rebuildFavoriteButtons();
            } else if (result == 2) {
                // Set as default
                magda::Config::getInstance().setBrowserDefaultDirectory(path);
                magda::Config::getInstance().save();
            }
        });
    }

    void selectButton(magda::SvgButton* selected) {
        if (projectButton_.get() != selected) {
            projectButton_->setToggleState(false, juce::dontSendNotification);
            projectButton_->setActive(false);
        }
        if (diskButton_.get() != selected) {
            diskButton_->setToggleState(false, juce::dontSendNotification);
            diskButton_->setActive(false);
        }
        if (libraryButton_.get() != selected) {
            libraryButton_->setToggleState(false, juce::dontSendNotification);
            libraryButton_->setActive(false);
        }

        selected->setToggleState(true, juce::dontSendNotification);
        selected->setActive(true);
    }

    std::unique_ptr<magda::SvgButton> projectButton_;
    std::unique_ptr<magda::SvgButton> diskButton_;
    std::unique_ptr<magda::SvgButton> libraryButton_;

    static constexpr int kMaxFavorites = 8;

    // Favorites
    juce::Viewport favoritesViewport_;
    std::unique_ptr<juce::Component> favoritesContent_;
    std::vector<std::unique_ptr<FavoriteButton>> favoriteButtons_;
    int separatorY_ = 0;
};

//==============================================================================
// MediaFileFilter - Combines wildcard extension matching with filename search
//==============================================================================
class MediaFileFilter : public juce::FileFilter {
  public:
    MediaFileFilter(const juce::String& wildcardPattern, const juce::String& searchTerm)
        : juce::FileFilter("Media files"),
          wildcardFilter_(wildcardPattern, "*", "Media files"),
          searchTerm_(searchTerm.toLowerCase()) {}

    bool isFileSuitable(const juce::File& file) const override {
        if (!wildcardFilter_.isFileSuitable(file))
            return false;
        if (searchTerm_.isEmpty())
            return true;
        return file.getFileName().toLowerCase().contains(searchTerm_);
    }

    bool isDirectorySuitable(const juce::File& dir) const override {
        // Directories are always shown so the user can navigate into them
        // to find matching files; only file entries are filtered by search term.
        return wildcardFilter_.isDirectorySuitable(dir);
    }

  private:
    juce::WildcardFileFilter wildcardFilter_;
    juce::String searchTerm_;
};

//==============================================================================
// SearchResultsComponent - flat list of files matching the search term found
// anywhere under the current browser root. Scanning runs on one persistent
// background worker; cancellation is non-blocking: starting or cancelling a
// search just bumps a generation counter, the in-flight scan notices at its
// next file step and abandons itself, and stale result batches are dropped.
// The only blocking join is in the destructor.
//==============================================================================
class MediaExplorerContent::SearchResultsComponent : public juce::Component,
                                                     public juce::ListBoxModel,
                                                     private juce::Thread,
                                                     private juce::AsyncUpdater {
  public:
    explicit SearchResultsComponent(MediaExplorerContent& owner)
        : juce::Thread("MediaSearch"), owner_(owner) {
        list_.setModel(this);
        list_.setTooltip("Click to select a file. Double-click an audio file to play it. Drag a "
                         "file to a track to add it.");
        list_.setRowHeight(FileBrowserLookAndFeel::kRowHeight);
        list_.setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
        addAndMakeVisible(list_);
    }

    ~SearchResultsComponent() override {
        cancelPendingUpdate();
        stopThread(2000);  // signalThreadShouldExit + notify wakes the idle wait
    }

    void startSearch(const juce::File& root, const juce::String& term,
                     const juce::String& wildcardPattern) {
        {
            const juce::ScopedLock sl(lock_);
            ++generation_;
            request_ = {root, term.toLowerCase(), wildcardPattern, generation_};
            hasRequest_ = true;
            pending_.clear();
        }
        results_.clear();
        displayRoot_ = root;
        list_.updateContent();
        repaint();
        if (!isThreadRunning())
            startThread();
        notify();
    }

    void cancel() {
        {
            const juce::ScopedLock sl(lock_);
            ++generation_;  // in-flight scan abandons at its next file step
            hasRequest_ = false;
            pending_.clear();
        }
        results_.clear();
        list_.updateContent();
        repaint();
    }

    void resized() override {
        list_.setBounds(getLocalBounds());
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
        if (results_.isEmpty()) {
            bool done = false;
            {
                const juce::ScopedLock sl(lock_);
                done = doneGeneration_ == generation_;
            }
            g.setColour(ActiveTheme::getSecondaryTextColour());
            g.setFont(FontManager::getInstance().getUIFont(12.0f));
            g.drawText(done ? "No matches" : "Searching...", getLocalBounds(),
                       juce::Justification::centred);
        }
    }

    // ListBoxModel
    int getNumRows() override {
        return results_.size();
    }

    void paintListBoxItem(int row, juce::Graphics& g, int width, int height,
                          bool rowIsSelected) override {
        if (row < 0 || row >= results_.size())
            return;
        const auto& file = results_.getReference(row);

        FileBrowserLookAndFeel::paintRowBackground(g, width, height, rowIsSelected);
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        FileBrowserLookAndFeel::drawEntryGlyph(
            g, {12.0f, static_cast<float>(height) * 0.5f - 6.0f, 13.0f, 12.0f}, false,
            isAudioFile(file));

        // Name, then the containing folder relative to the searched root
        // (dimmed) so equally-named samples stay distinguishable.
        g.setColour(ActiveTheme::getTextColour());
        const auto nameFont = FontManager::getInstance().getUIFont(12.5f);
        g.setFont(nameFont);
        const auto name = file.getFileName();
        auto bounds = juce::Rectangle<int>(34, 0, width - 34, height).withTrimmedRight(6);
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(nameFont, name, 0.0f, 0.0f);
        const int nameWidth =
            juce::jmin(bounds.getWidth(),
                       juce::roundToInt(glyphs.getBoundingBox(0, -1, false).getWidth()) + 4);
        g.drawText(name, bounds.removeFromLeft(nameWidth), juce::Justification::centredLeft);

        const auto relativeDir = file.getParentDirectory().getRelativePathFrom(displayRoot_);
        if (relativeDir.isNotEmpty() && relativeDir != ".") {
            bounds.removeFromLeft(8);
            g.setColour(ActiveTheme::getSecondaryTextColour().withAlpha(0.7f));
            g.setFont(FontManager::getInstance().getUIFont(11.0f));
            g.drawText(relativeDir, bounds, juce::Justification::centredLeft);
        }
    }

    void listBoxItemClicked(int row, const juce::MouseEvent& e) override {
        if (row >= 0 && row < results_.size())
            owner_.searchResultClicked(results_.getReference(row), e);
    }

    void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override {
        if (row >= 0 && row < results_.size())
            owner_.fileDoubleClicked(results_.getReference(row));
    }

    void selectedRowsChanged(int lastRowSelected) override {
        if (lastRowSelected >= 0 && lastRowSelected < results_.size())
            owner_.searchResultSelected(results_.getReference(lastRowSelected));
    }

  private:
    struct Request {
        juce::File root;
        juce::String term;  // pre-lowered
        juce::String pattern;
        int generation = 0;
    };

    void run() override {
        while (!threadShouldExit()) {
            Request request;
            bool haveRequest = false;
            {
                const juce::ScopedLock sl(lock_);
                if (hasRequest_) {
                    request = request_;
                    hasRequest_ = false;
                    haveRequest = true;
                }
            }
            if (!haveRequest) {
                wait(-1);  // woken by notify() (new request) or stopThread()
                continue;
            }
            runScan(request);
        }
    }

    // True while this request is still the one the UI wants.
    bool requestIsCurrent(const Request& request) const {
        const juce::ScopedLock sl(lock_);
        return request.generation == generation_;
    }

    void runScan(const Request& request) {
        const juce::WildcardFileFilter wildcard(request.pattern, "*", "Media files");
        int found = 0;
        for (juce::RangedDirectoryIterator it(request.root, true, "*", juce::File::findFiles);
             it != juce::RangedDirectoryIterator(); ++it) {
            if (threadShouldExit() || !requestIsCurrent(request))
                return;  // abandoned - a newer search or cancel superseded it
            const auto file = (*it).getFile();
            if (!file.getFileName().toLowerCase().contains(request.term))
                continue;
            if (!wildcard.isFileSuitable(file))
                continue;
            {
                const juce::ScopedLock sl(lock_);
                if (request.generation != generation_)
                    return;
                pending_.add(file);
            }
            triggerAsyncUpdate();
            if (++found >= kMaxResults)
                break;
        }
        {
            const juce::ScopedLock sl(lock_);
            if (request.generation == generation_)
                doneGeneration_ = request.generation;
        }
        triggerAsyncUpdate();
    }

    void handleAsyncUpdate() override {
        {
            // pending_ only ever holds current-generation entries: the scan
            // adds under the lock after re-checking the generation, and every
            // generation bump clears it under the same lock.
            const juce::ScopedLock sl(lock_);
            results_.addArray(pending_);
            pending_.clear();
        }
        list_.updateContent();
        repaint();
    }

    static constexpr int kMaxResults = 500;  // keep huge libraries responsive

    MediaExplorerContent& owner_;
    juce::ListBox list_;
    juce::Array<juce::File> results_;
    juce::File displayRoot_;  // message-thread copy for painting relative paths

    // lock_ guards generation_, request_, hasRequest_, pending_, doneGeneration_.
    juce::CriticalSection lock_;
    int generation_ = 0;
    Request request_;
    bool hasRequest_ = false;
    juce::Array<juce::File> pending_;
    int doneGeneration_ = 0;
};

//==============================================================================
// MediaExplorerContent
//==============================================================================

MediaExplorerContent::MediaExplorerContent() {
    setName("Media Explorer");

    // All theme-derived widget colours live in applyThemeColours() so a live
    // theme switch can re-apply them (lookAndFeelChanged).
    applyThemeColours();

    // Source selector removed - not needed for now
    // Can be added back later if needed

    searchBox_.onTextChange = [this]() {
        searchTerm_ = searchBox_.getText();
        stopTimer();
        startTimer(300);  // 300 ms debounce
    };
    // Library-mode (DB) search runs the ONNX text encoder + a cosine scan
    // over media_embedding — too costly to fire per-keystroke. Trigger it
    // explicitly on Return. Filesystem-mode filtering still updates as the
    // user types (cheap glob match). An empty box also re-pushes so clearing
    // the field restores the unfiltered library view without an extra Enter.
    searchBox_.onReturnKey = [this]() {
        searchTerm_ = searchBox_.getText();
        if (dbBrowser_ != nullptr) {
            dbBrowser_->setQueryText(searchTerm_);
        }
    };
    // Picked up now so the initial applyView() queries the library with an inherited term.
    searchBox_.shareSearchTerm();
    searchTerm_ = searchBox_.getText();
    addAndMakeVisible(searchBox_);

    // Setup type filter buttons with icons (issue #768).
    // Each filter type gets a distinct active-state tint so a user can
    // tell at a glance which combinations are on.
    audioFilterActive_ = magda::Config::getInstance().getBrowserFilterAudio();
    midiFilterActive_ = magda::Config::getInstance().getBrowserFilterMidi();
    presetFilterActive_ = magda::Config::getInstance().getBrowserFilterPreset();

    const auto audioActiveTint = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
    const auto midiActiveTint = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    const auto presetActiveTint = ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION);

    auto setupFilter = [&](std::unique_ptr<magda::SvgButton>& btn, const juce::String& name,
                           const char* svg, int svgSize, juce::Colour activeTint, bool initialState,
                           const juce::String& tooltip) {
        btn = std::make_unique<magda::SvgButton>(name, svg, static_cast<size_t>(svgSize));
        btn->setOriginalColor(juce::Colour(0xFFB3B3B3));
        btn->setActiveColor(activeTint);
        btn->setToggleable(true);
        btn->setClickingTogglesState(true);
        btn->setToggleState(initialState, juce::dontSendNotification);
        btn->setTooltip(tooltip);
    };

    setupFilter(audioFilterButton_, "Audio", BinaryData::iconaudioboldm_svg,
                BinaryData::iconaudioboldm_svgSize, audioActiveTint, audioFilterActive_,
                "Show audio files");
    audioFilterButton_->onClick = [this]() { onTypeIconClicked(audioFilterButton_.get()); };
    addAndMakeVisible(*audioFilterButton_);

    setupFilter(midiFilterButton_, "MIDI", BinaryData::iconmidiboldm_svg,
                BinaryData::iconmidiboldm_svgSize, midiActiveTint, midiFilterActive_,
                "Show MIDI files");
    midiFilterButton_->onClick = [this]() { onTypeIconClicked(midiFilterButton_.get()); };
    addAndMakeVisible(*midiFilterButton_);

    setupFilter(presetFilterButton_, "Presets", BinaryData::iconpresetboldm_svg,
                BinaryData::iconpresetboldm_svgSize, presetActiveTint, presetFilterActive_,
                "Show MAGDA presets");
    presetFilterButton_->onClick = [this]() { onTypeIconClicked(presetFilterButton_.get()); };
    addAndMakeVisible(*presetFilterButton_);

    const auto progressionActiveTint = ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE);
    setupFilter(progressionFilterButton_, "Progressions", BinaryData::iconchordtrackboldm_svg,
                BinaryData::iconchordtrackboldm_svgSize, progressionActiveTint,
                progressionFilterActive_, "Show chord progressions");
    progressionFilterButton_->onClick = [this]() {
        onTypeIconClicked(progressionFilterButton_.get());
    };
    addAndMakeVisible(*progressionFilterButton_);

    // View mode selector: flat list vs directory tree (#1699)
    viewModeSelector_.addItem("List", 1);
    viewModeSelector_.addItem("Tree", 2);
    viewModeSelector_.setSelectedId(magda::Config::getInstance().getBrowserTreeView() ? 2 : 1,
                                    juce::dontSendNotification);
    viewModeSelector_.setLookAndFeel(&FileBrowserLookAndFeel::getInstance());
    viewModeSelector_.setTooltip("File view: flat list or directory tree");
    viewModeSelector_.onChange = [this]() {
        const bool tree = viewModeSelector_.getSelectedId() == 2;
        if (tree == treeView_)
            return;
        treeView_ = tree;
        magda::Config::getInstance().setBrowserTreeView(tree);
        magda::Config::getInstance().save();
        rebuildFileBrowser();
    };
    addAndMakeVisible(viewModeSelector_);

    // Setup navigation buttons
    homeButton_.setButtonText("Home");
    homeButton_.setTooltip("Go to your home folder.");
    homeButton_.onClick = [this]() {
        navigateToDirectory(juce::File::getSpecialLocation(juce::File::userHomeDirectory));
    };
    addAndMakeVisible(homeButton_);

    musicButton_.setButtonText("Music");
    musicButton_.setTooltip("Go to your music folder.");
    musicButton_.onClick = [this]() {
        navigateToDirectory(juce::File::getSpecialLocation(juce::File::userMusicDirectory));
    };
    addAndMakeVisible(musicButton_);

    desktopButton_.setButtonText("Desktop");
    desktopButton_.setTooltip("Go to your desktop folder.");
    desktopButton_.onClick = [this]() {
        navigateToDirectory(juce::File::getSpecialLocation(juce::File::userDesktopDirectory));
    };
    addAndMakeVisible(desktopButton_);

    browseButton_.setButtonText("Browse...");
    browseButton_.setTooltip("Choose a folder to show.");
    browseButton_.onClick = [this]() {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Choose a folder to browse",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory));
        auto flags =
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
        fileChooser_->launchAsync(flags, [this](const juce::FileChooser& fc) {
            auto result = fc.getResult();
            if (result.exists()) {
                navigateToDirectory(result);
            }
            fileChooser_.reset();  // Clean up after callback completes
        });
    };
    addAndMakeVisible(browseButton_);

    // Setup preview controls with icon buttons
    const auto stylePreviewTransportButton = [](magda::SvgButton& button) {
        button.setIconPadding(0.0f);
        button.setStateColourReplacement(juce::Colour(0xFF1A1A1A),
                                         ActiveTheme::PIANO_ROLL_BACKGROUND,
                                         ActiveTheme::ACCENT_PRIMARY);
        button.setStateColourReplacement(juce::Colour(0xFFBCBCBC), ActiveTheme::ICON_TRANSPORT,
                                         ActiveTheme::TEXT_BRIGHT);
    };

    playButton_ =
        std::make_unique<magda::SvgButton>("Play", BinaryData::play_svg, BinaryData::play_svgSize);
    stylePreviewTransportButton(*playButton_);
    playButton_->setTooltip("Play the selected file.");
    playButton_->onClick = [this]() { playPreview(); };
    playButton_->setEnabled(false);
    addAndMakeVisible(*playButton_);

    stopButton_ =
        std::make_unique<magda::SvgButton>("Stop", BinaryData::stop_svg, BinaryData::stop_svgSize);
    stylePreviewTransportButton(*stopButton_);
    stopButton_->setTooltip("Stop the preview.");
    stopButton_->onClick = [this]() { stopPreview(); };
    stopButton_->setEnabled(false);
    addAndMakeVisible(*stopButton_);

    volumeSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    volumeSlider_.setRange(kPreviewMinDb, kPreviewMaxDb, 0.1);
    volumeSlider_.setSkewFactorFromMidPoint(-12.0);
    volumeSlider_.setDoubleClickReturnValue(true, kPreviewDefaultDb);
    volumeSlider_.setValue(kPreviewDefaultDb, juce::dontSendNotification);
    volumeSlider_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider_.setTooltip(
        "Volume of the preview. Drag left or right. Double-click to reset it.");
    volumeSlider_.onValueChange = [this]() {
        if (transportSource_) {
            transportSource_->setGain(previewGain(volumeSlider_.getValue()));
        }
        volumeDbLabel_.setText(formatDb(volumeSlider_.getValue()), juce::dontSendNotification);
    };
    addAndMakeVisible(volumeSlider_);

    volumeDbLabel_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    volumeDbLabel_.setJustificationType(juce::Justification::centredRight);
    volumeDbLabel_.setText(formatDb(kPreviewDefaultDb), juce::dontSendNotification);
    addAndMakeVisible(volumeDbLabel_);

    const auto makePreviewToggle = [this](const juce::String& name, const char* svg, int svgSize,
                                          const juce::String& tooltip) {
        auto button = std::make_unique<magda::SvgButton>(name, svg, static_cast<size_t>(svgSize));
        button->setOriginalColor(juce::Colour(0xFFB3B3B3));
        button->setNormalColor(ActiveTheme::TEXT_DIM);
        button->setHoverColor(ActiveTheme::TEXT_PRIMARY);
        button->setTintedChip(ActiveTheme::ACCENT_PRIMARY);
        button->setBorderColor(ActiveTheme::BORDER);
        button->setCornerRadius(5.0f);
        button->setIconPadding(6.0f);
        button->setToggleable(true);
        button->setClickingTogglesState(true);
        button->setTooltip(tooltip);
        addAndMakeVisible(*button);
        return button;
    };

    autoPlayButton_ =
        makePreviewToggle("Auto", BinaryData::preview_auto_svg, BinaryData::preview_auto_svgSize,
                          "Auto: play files as they are selected");

    syncButton_ =
        makePreviewToggle("Sync", BinaryData::preview_sync_svg, BinaryData::preview_sync_svgSize,
                          "Sync: play loops at the project tempo");
    syncButton_->onClick = [this]() { updatePreviewRate(); };

    detailsButton_ =
        makePreviewToggle("Wave", BinaryData::sinewave_svg, BinaryData::sinewave_svgSize,
                          "Show the file name and waveform");
    detailsButton_->setToggleState(magda::Config::getInstance().getBrowserPreviewExpanded(),
                                   juce::dontSendNotification);
    detailsButton_->onClick = [this]() {
        magda::Config::getInstance().setBrowserPreviewExpanded(detailsButton_->getToggleState());
        magda::Config::getInstance().save();
        resized();
        repaint();
    };

    fileInfoLabel_.setText("No file selected", juce::dontSendNotification);
    fileInfoLabel_.setFont(FontManager::getInstance().getUIFontMedium(13.0f));
    fileInfoLabel_.setJustificationType(juce::Justification::centredLeft);
    fileInfoLabel_.setMinimumHorizontalScale(1.0F);
    addAndMakeVisible(fileInfoLabel_);

    formatLabel_.setText("", juce::dontSendNotification);
    formatLabel_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    formatLabel_.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(formatLabel_);

    // Waveform thumbnail
    thumbnailComponent_ = std::make_unique<ThumbnailComponent>();
    thumbnailComponent_->onStopIndexing = [this]() {
        if (dbBrowser_) {
            dbBrowser_->requestStopIndexing();
        }
    };
    addAndMakeVisible(*thumbnailComponent_);

    // Setup file browser with initial filter
    mediaFileFilter_ = std::make_unique<MediaFileFilter>(getMediaFilterPattern(), juce::String());

    treeView_ = magda::Config::getInstance().getBrowserTreeView();
    setupFileBrowser(juce::File::getSpecialLocation(juce::File::userMusicDirectory));

    // Recursive search results — hidden until a search term is active.
    searchResults_ = std::make_unique<SearchResultsComponent>(*this);
    searchResults_->addMouseListener(this, true);  // reuse the file-drag machinery
    addChildComponent(*searchResults_);

    // Setup sidebar navigation
    sidebarComponent_ = std::make_unique<SidebarComponent>();
    sidebarComponent_->onLocationSelected = [this](const juce::File& location,
                                                   SidebarTarget target) {
        // Disk sends an empty File to indicate "you decide"; everything else
        // sends an explicit path. Both paths funnel into applyView.
        juce::File root = location.isDirectory() ? location : pickStartupFilesystemRoot();
        applyView({ViewState::Mode::Filesystem, target, root});
    };
    sidebarComponent_->onLibrarySelected = [this]() {
        applyView({ViewState::Mode::Library, SidebarTarget::Library, juce::File{}});
    };
    addAndMakeVisible(*sidebarComponent_);

    // Real DB browser (Phase F2). Hidden until library mode activates.
    // addChildComponent (not addAndMakeVisible) is required here:
    // addAndMakeVisible forces visibility=true, which would defeat the
    // setVisible(false) and leave the DB browser painted over the file
    // browser at startup.
    dbBrowser_ = std::make_unique<MediaDbBrowserContent>();
    dbBrowser_->onFileSelected = [this](const juce::File& f) {
        if (previewLockedForIndexing_) {
            return;
        }
        loadFileForPreview(f);
        // Match the file-browser's selectionChanged path: respect the Auto
        // toggle so picking a DB row auto-plays when the user wants it.
        // This fires from both mouse clicks (ResultsTableModel::cellClicked)
        // and keyboard nav (ResultsTable::keyPressed → onKeyboardRowSelected)
        // — issue #1339.
        if (autoPlayButton_->getToggleState()) {
            playPreview();
        }
    };
    // Issue #1339 — LEFT / RIGHT on the DB results table drive the same
    // preview transport that the filesystem browser uses.
    dbBrowser_->onPlayRequested = [this](const juce::File& f) {
        if (previewLockedForIndexing_) {
            return;
        }
        if (f != currentPreviewFile_ || readerSource_ == nullptr) {
            loadFileForPreview(f);
        }
        restartPreview();
    };
    dbBrowser_->onPreviewStopRequest = [this]() { stopPreview(); };
    dbBrowser_->onPreviewReplayRequest = [this]() { restartPreview(); };
    // Surface indexing progress in the preview area so it's visible from
    // both the filesystem browser and the DB browser. Empty string clears.
    dbBrowser_->onIndexingStatus = [this](const juce::String& status) {
        if (thumbnailComponent_) {
            thumbnailComponent_->setIndexingStatus(status);
        }
    };
    dbBrowser_->onIndexingActiveChanged = [this](bool active) {
        setPreviewLockedForIndexing(active);
    };
    addChildComponent(*dbBrowser_);
    dbBrowser_->setVisible(false);

    // Single source of truth: applyView writes sidebar visual + browser
    // visibility + file-browser root + db-browser kind filter + type-icon
    // toggle states from one place. The same code path serves startup and
    // every subsequent click. Run it once with the computed initial view —
    // restoring the user's last-used view (filesystem / library) from Config.
    if (magda::Config::getInstance().getBrowserLastView() == "library") {
        applyView({ViewState::Mode::Library, SidebarTarget::Library, juce::File{}});
    } else {
        applyView({ViewState::Mode::Filesystem, SidebarTarget::Disk, pickStartupFilesystemRoot()});
    }

    // Setup audio preview
    setupAudioPreview();
}

void MediaExplorerContent::setupFileBrowser(const juce::File& initialRoot) {
    int flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                juce::FileBrowserComponent::canSelectMultipleItems |  // Enable multi-select
                juce::FileBrowserComponent::filenameBoxIsReadOnly;
    if (treeView_)
        flags |= juce::FileBrowserComponent::useTreeView;

    fileBrowser_ = std::make_unique<juce::FileBrowserComponent>(flags, initialRoot,
                                                                mediaFileFilter_.get(), nullptr);

    fileBrowser_->addListener(this);
    // Set colours before LookAndFeel so lookAndFeelChanged() picks them up
    applyFileBrowserThemeColours();
    // Apply LookAndFeel — triggers lookAndFeelChanged() which recreates go-up button
    fileBrowser_->setLookAndFeel(&FileBrowserLookAndFeel::getInstance());
    // Listen to mouse events on file browser (Component IS-A MouseListener)
    fileBrowser_->addMouseListener(this, true);
    addAndMakeVisible(*fileBrowser_);

    // Belt-and-braces: ensure the underlying list honours shift/cmd multi-select and
    // paints with our theme's highlight colour (FileListComponent::findColour does not
    // inherit from the parent FileBrowserComponent, so colours must be set here too).
    if (auto* listComp =
            dynamic_cast<juce::FileListComponent*>(fileBrowser_->getDisplayComponent())) {
        listComp->setMultipleSelectionEnabled(true);
        listComp->setRowSelectedOnMouseDown(true);
        listComp->setOutlineThickness(0);  // borderless, matching the tree view
        listComp->setRowHeight(FileBrowserLookAndFeel::kRowHeight);
        // Issue #1339 — bind LEFT/RIGHT on the file list to preview
        // stop/replay. UP/DOWN already audition via JUCE's built-in
        // selection-change path (FileListComponent::selectedRowsChanged
        // → FileBrowserListener::selectionChanged), provided the list has
        // keyboard focus.
        listComp->addKeyListener(this);
    }

    // Tree mode (#1699): same colours and key bindings on the FileTreeComponent.
    // Multi-select works via the TreeView; the sticky-selection drag helper is
    // list-only and degrades gracefully to single-file drags here.
    if (auto* treeComp =
            dynamic_cast<juce::FileTreeComponent*>(fileBrowser_->getDisplayComponent())) {
        treeComp->setMultiSelectEnabled(true);
        treeComp->setIndentSize(16);
        treeComp->setItemHeight(FileBrowserLookAndFeel::kRowHeight);
        treeComp->addKeyListener(this);
    }

    if (auto* display =
            dynamic_cast<juce::SettableTooltipClient*>(fileBrowser_->getDisplayComponent()))
        display->setTooltip("Click to select a file. Double-click an audio file to play it. Drag a "
                            "file to a track to add it. Right-click a folder for its menu.");

    // Apply LookAndFeel to ComboBox child and hide the filename editor
    for (int i = 0; i < fileBrowser_->getNumChildComponents(); ++i) {
        auto* child = fileBrowser_->getChildComponent(i);
        if (auto* comboBox = dynamic_cast<juce::ComboBox*>(child)) {
            comboBox->setLookAndFeel(&FileBrowserLookAndFeel::getInstance());
            comboBox->setTooltip("The folder that the list shows. Type a path, or click the arrow "
                                 "to choose a folder.");
        }
        if (auto* editor = dynamic_cast<juce::TextEditor*>(child)) {
            editor->setVisible(false);
        }
    }
}

void MediaExplorerContent::teardownFileBrowser() {
    if (!fileBrowser_)
        return;
    for (int i = 0; i < fileBrowser_->getNumChildComponents(); ++i) {
        if (auto* comboBox = dynamic_cast<juce::ComboBox*>(fileBrowser_->getChildComponent(i))) {
            comboBox->setLookAndFeel(nullptr);
        }
    }
    // Mirror addKeyListener in setupFileBrowser (issue #1339). The display
    // component is owned by fileBrowser_, which is still alive here — safe
    // to detach now.
    if (auto* listComp =
            dynamic_cast<juce::FileListComponent*>(fileBrowser_->getDisplayComponent())) {
        listComp->removeKeyListener(this);
    }
    if (auto* treeComp =
            dynamic_cast<juce::FileTreeComponent*>(fileBrowser_->getDisplayComponent())) {
        treeComp->removeKeyListener(this);
    }
    fileBrowser_->removeMouseListener(this);
    fileBrowser_->removeListener(this);
    fileBrowser_->setLookAndFeel(nullptr);
    removeChildComponent(fileBrowser_.get());
    fileBrowser_.reset();
}

// Swaps the list/tree display in place, keeping the current root and the
// filesystem-vs-library visibility state.
void MediaExplorerContent::rebuildFileBrowser() {
    const auto root = fileBrowser_ ? fileBrowser_->getRoot() : pickStartupFilesystemRoot();
    const bool wasVisible = fileBrowser_ == nullptr || fileBrowser_->isVisible();
    teardownFileBrowser();
    setupFileBrowser(root);
    fileBrowser_->setVisible(wasVisible);
    resized();
}

MediaExplorerContent::~MediaExplorerContent() {
    teardownFileBrowser();
    viewModeSelector_.setLookAndFeel(nullptr);

    stopPreview();

    // CRITICAL: Remove audio callback before destroying player/transport
    // to prevent use-after-free from audio thread
    if (audioEngine_ != nullptr) {
        if (auto* audioIO = audioEngine_->getAudioIO())
            audioIO->removeCallback(previewCallback_.get());
    }

    audioSourcePlayer_.setSource(nullptr);
    transportSource_.reset();
    stretchSource_.reset();
    readerSource_.reset();
    previewCallback_.reset();
}

juce::File MediaExplorerContent::pickStartupFilesystemRoot() {
    // Saved default → user's Music folder → home. Returns the first that
    // exists as a directory.
    auto defaultDir = magda::Config::getInstance().getBrowserDefaultDirectory();
    if (!defaultDir.empty()) {
        juce::File configured(defaultDir);
        if (configured.isDirectory()) {
            return configured;
        }
    }
    auto music = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
    if (music.isDirectory()) {
        return music;
    }
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory);
}

void MediaExplorerContent::applyView(const ViewState& target) {
    // The ONE writer of view state. Touches everything that depends on the
    // mode/sidebar/root so nothing can drift out of sync:
    //   1. Sidebar visual selection
    //   2. file-browser / db-browser visibility
    //   3. file-browser root (Filesystem mode only)
    //   4. db-browser kind filter (cleared on every transition)
    //   5. type-icon toggle states (file-mode booleans vs library-mode radio)

    // 1. Sidebar visual selection.
    if (sidebarComponent_) {
        sidebarComponent_->setSidebarVisual(target.sidebar, target.filesystemRoot);
    }

    // 2–5. Mode-specific application.
    viewModeSelector_.setVisible(target.mode == ViewState::Mode::Filesystem);
    if (target.mode == ViewState::Mode::Filesystem) {
        if (dbBrowser_) {
            dbBrowser_->setVisible(false);
        }
        if (fileBrowser_) {
            fileBrowser_->setVisible(true);
            if (target.filesystemRoot.isDirectory()) {
                fileBrowser_->setRoot(target.filesystemRoot);
            }
        }
        // Restore the file-mode toggle visuals from the persisted booleans
        // (these reflect the user's last file-mode filter choice in Config).
        if (audioFilterButton_) {
            audioFilterButton_->setToggleState(audioFilterActive_, juce::dontSendNotification);
        }
        if (midiFilterButton_) {
            midiFilterButton_->setToggleState(midiFilterActive_, juce::dontSendNotification);
        }
        if (presetFilterButton_) {
            presetFilterButton_->setToggleState(presetFilterActive_, juce::dontSendNotification);
        }
        if (progressionFilterButton_) {
            progressionFilterButton_->setToggleState(progressionFilterActive_,
                                                     juce::dontSendNotification);
        }
    } else {  // Library
        if (fileBrowser_) {
            fileBrowser_->setVisible(false);
        }
        if (dbBrowser_) {
            dbBrowser_->setKindFilter(libraryKind_);
            dbBrowser_->setVisible(true);
            dbBrowser_->setQueryText(searchTerm_);
            dbBrowser_->refresh();
        }
        showLibraryKind();
    }

    currentView_ = target;
    updateSearchResults();

    // Persist the mode so the next launch restores the same view.
    const char* persistedMode =
        (target.mode == ViewState::Mode::Library) ? "library" : "filesystem";
    if (magda::Config::getInstance().getBrowserLastView() != persistedMode) {
        magda::Config::getInstance().setBrowserLastView(persistedMode);
        magda::Config::getInstance().save();
    }

    resized();
}

std::array<std::pair<std::string, magda::SvgButton*>, 4> MediaExplorerContent::libraryKindButtons()
    const {
    return {{{"audio", audioFilterButton_.get()},
             {"clip", midiFilterButton_.get()},
             {"preset", presetFilterButton_.get()},
             {"progression", progressionFilterButton_.get()}}};
}

void MediaExplorerContent::showLibraryKind() {
    for (const auto& [kind, button] : libraryKindButtons())
        if (button != nullptr)
            button->setToggleState(kind == libraryKind_, juce::dontSendNotification);
}

void MediaExplorerContent::onTypeIconClicked(magda::SvgButton* clicked) {
    if (!clicked) {
        return;
    }
    const bool nowOn = clicked->getToggleState();  // setClickingTogglesState flipped it already

    if (inLibraryMode()) {
        // Radio with one kind always on: clicking the lit icon leaves it lit.
        for (const auto& [kind, button] : libraryKindButtons())
            if (button == clicked)
                libraryKind_ = kind;
        showLibraryKind();
        if (dbBrowser_) {
            dbBrowser_->setKindFilter(libraryKind_);
        }
        return;
    }

    // File mode: existing multi-toggle behaviour. Each icon toggles its
    // own file-type filter independently and persists to Config.
    if (clicked == audioFilterButton_.get()) {
        audioFilterActive_ = nowOn;
        magda::Config::getInstance().setBrowserFilterAudio(audioFilterActive_);
    } else if (clicked == midiFilterButton_.get()) {
        midiFilterActive_ = nowOn;
        magda::Config::getInstance().setBrowserFilterMidi(midiFilterActive_);
    } else if (clicked == presetFilterButton_.get()) {
        presetFilterActive_ = nowOn;
        magda::Config::getInstance().setBrowserFilterPreset(presetFilterActive_);
    } else if (clicked == progressionFilterButton_.get()) {
        // File mode has no distinct progression extension (.mid covers both),
        // so this is a session-only toggle that widens the pattern to MIDI.
        progressionFilterActive_ = nowOn;
    }
    magda::Config::getInstance().save();
    updateMediaFilter();
}

void MediaExplorerContent::setAudioEngine(magda::AudioEngine* engine) {
    // Early return if engine hasn't changed (prevents duplicate callback registration)
    if (audioEngine_ == engine) {
        return;
    }

    // Stop any active playback before changing audio engine to ensure clean state transition
    if (transportSource_ && transportSource_->isPlaying()) {
        stopPreview();
    }

    // Remove callback from old device manager if it exists
    if (audioEngine_ != nullptr) {
        if (auto* audioIO = audioEngine_->getAudioIO())
            audioIO->removeCallback(previewCallback_.get());
    }

    audioEngine_ = engine;

    // Add callback to new device manager if it exists
    if (audioEngine_ != nullptr) {
        // Routes audio to the configured stereo pair, beside the engine's own callback.
        if (auto* audioIO = audioEngine_->getAudioIO())
            audioIO->addCallback(previewCallback_.get());
    }
}

void MediaExplorerContent::setupAudioPreview() {
    // Register audio formats
    formatManager_.registerBasicFormats();

    // Setup transport source
    transportSource_ = std::make_unique<juce::AudioTransportSource>();
    transportSource_->addChangeListener(this);
    transportSource_->setGain(previewGain(volumeSlider_.getValue()));

    // Setup audio device using shared device manager
    // The AudioEngine reference will be set by TabbedPanel via setAudioEngine()
    // Once set, the audio callback will be registered with the shared device manager
    audioSourcePlayer_.setSource(transportSource_.get());

    // Give thumbnail component access to transport for playhead tracking
    thumbnailComponent_->setTransportSource(transportSource_.get());

    // Create preview callback wrapper that routes audio to the configured stereo pair.
    // The offset is read live from Config on each audio callback so changes take effect
    // immediately.
    previewCallback_ = std::make_unique<magda::PreviewOutputCallback>();
    previewCallback_->setSource(&audioSourcePlayer_);

    // Note: Audio callback will be added when setAudioEngine() is called
    // This avoids creating a separate AudioDeviceManager that conflicts with main audio
}

void MediaExplorerContent::loadFileForPreview(const juce::File& file) {
    if (previewLockedForIndexing_) {
        return;
    }
    stopPreview();
    if (thumbnailComponent_) {
        thumbnailComponent_->setIndexingStatus({});
    }

    // CRITICAL: Clear the transport source BEFORE destroying the old reader source
    // This prevents use-after-free when clicking multiple samples
    transportSource_->setSource(nullptr);
    stretchSource_.reset();
    readerSource_.reset();

    if (!file.existsAsFile()) {
        return;
    }

    currentPreviewFile_ = file;

    auto* reader = formatManager_.createReaderFor(file);
    if (reader != nullptr) {
        // Read the rate off the reader before AudioFormatReaderSource takes ownership.
        const double fileSampleRate = reader->sampleRate;

        readerSource_ =
            std::make_unique<juce::AudioFormatReaderSource>(reader, true);  // owns reader
        stretchSource_ = std::make_unique<magda::PreviewStretchSource>(readerSource_.get(), 2);

        previewFileBpm_ = 0.0;
        if (auto meta = magda::media::getEffectiveMetadataForFile(
                std::filesystem::path(file.getFullPathName().toStdString()));
            meta && meta->bpm && *meta->bpm > 0.0)
            previewFileBpm_ = *meta->bpm;
        updatePreviewRate();

        // Simple direct playback (no buffering)
        // This is fine for preview - most samples are small enough to stream directly
        // For large files, there might be a brief load time, but no crashes
        //
        // Issue #1971 - the file's rate has to be passed as sourceSampleRateToCorrectFor,
        // otherwise JUCE inserts no ResamplingAudioSource and the reader's samples are
        // consumed at the device rate, so a 44.1 kHz file on a 48 kHz device plays 8.8%
        // fast and sharp. It also leaves the transport's sourceSampleRate at 0, which
        // makes getCurrentPosition() drift against the waveform playhead.
        transportSource_->setSource(stretchSource_.get(), 0, nullptr, fileSampleRate, 2);

        playButton_->setEnabled(true);
        updateFileInfo(file);

        // Update thumbnail
        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(file);
        }
    } else {
        playButton_->setEnabled(false);
        // A preset has no audio to preview; only an audio file that fails to open is an error.
        const bool audio =
            formatManager_.findFormatForFileExtension(file.getFileExtension()) != nullptr;
        fileInfoLabel_.setText(audio ? "Could not load: " + file.getFullPathName()
                                     : file.getFileName(),
                               juce::dontSendNotification);
        fileInfoLabel_.setTooltip(file.getFullPathName());

        // Clear thumbnail
        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(juce::File());
        }
    }
}

void MediaExplorerContent::playPreview() {
    if (previewLockedForIndexing_) {
        return;
    }
    if (transportSource_ && !isPlaying_) {
        isPlaying_ = true;
        updatePreviewRate();
        transportSource_->setPosition(0.0);
        transportSource_->start();
        playButton_->setEnabled(false);
        stopButton_->setEnabled(true);
        thumbnailComponent_->setPlaying(true);
    }
}

void MediaExplorerContent::stopPreview() {
    if (transportSource_ && isPlaying_) {
        transportSource_->stop();
        isPlaying_ = false;
        tempoPoll_.stopTimer();
        playButton_->setEnabled(currentPreviewFile_.existsAsFile());
        stopButton_->setEnabled(false);
        thumbnailComponent_->setPlaying(false);
    }
}

void MediaExplorerContent::updatePreviewRate() {
    double rate = 1.0;
    if (syncButton_->getToggleState() && previewFileBpm_ > 0.0) {
        if (auto* controller = TimelineController::getCurrent())
            rate = controller->getState().tempo.bpm / previewFileBpm_;
    }
    if (stretchSource_)
        stretchSource_->setRate(rate);

    const bool follow = syncButton_->getToggleState() && isPlaying_;
    if (follow && !tempoPoll_.isTimerRunning())
        tempoPoll_.startTimerHz(4);
    else if (!follow)
        tempoPoll_.stopTimer();
}

void MediaExplorerContent::restartPreview() {
    // playPreview() is a no-op while isPlaying_ is true, so stop first.
    // The stop is a no-op if we aren't already playing, which keeps
    // "RIGHT arrow on a loaded-but-paused file" working as "play from 0".
    if (transportSource_ == nullptr || !currentPreviewFile_.existsAsFile()) {
        return;
    }
    if (isPlaying_) {
        stopPreview();
    }
    playPreview();
}

bool MediaExplorerContent::keyPressed(const juce::KeyPress& key) {
    return searchBox_.handleFocusShortcut(key);
}

bool MediaExplorerContent::keyPressed(const juce::KeyPress& key, juce::Component* /*origin*/) {
    // Issue #1339 — invoked via FileListComponent::addKeyListener above.
    // Only handle LEFT/RIGHT; UP/DOWN (and PgUp/PgDn/Home/End) are owned
    // by FileListComponent and already audition via selectionChanged().
    if (key == juce::KeyPress::leftKey) {
        stopPreview();
        return true;
    }
    if (key == juce::KeyPress::rightKey) {
        restartPreview();
        return true;
    }
    return false;
}

void MediaExplorerContent::setPreviewLockedForIndexing(bool locked) {
    if (previewLockedForIndexing_ == locked) {
        return;
    }
    previewLockedForIndexing_ = locked;
    if (thumbnailComponent_) {
        thumbnailComponent_->setIndexingActive(locked);
    }
    // The scan status and its stop button live in the waveform area.
    resized();

    if (locked) {
        stopPreview();
        if (transportSource_) {
            transportSource_->setSource(nullptr);
        }
        stretchSource_.reset();
        readerSource_.reset();
        playButton_->setEnabled(false);
        stopButton_->setEnabled(false);
        autoPlayButton_->setEnabled(false);
        volumeSlider_.setEnabled(false);
        currentPreviewFile_ = juce::File();
        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(juce::File());
        }
        fileInfoLabel_.setText("Preview locked during media scan", juce::dontSendNotification);
        fileInfoLabel_.setTooltip({});
        formatLabel_.setText("", juce::dontSendNotification);
        return;
    }

    autoPlayButton_->setEnabled(true);
    volumeSlider_.setEnabled(true);
    playButton_->setEnabled(currentPreviewFile_.existsAsFile());
    stopButton_->setEnabled(false);
    if (!currentPreviewFile_.existsAsFile()) {
        fileInfoLabel_.setText("No file selected", juce::dontSendNotification);
        fileInfoLabel_.setTooltip({});
    }
}

void MediaExplorerContent::updateFileInfo(const juce::File& file) {
    if (!file.existsAsFile()) {
        fileInfoLabel_.setText("No file selected", juce::dontSendNotification);
        fileInfoLabel_.setTooltip({});
        formatLabel_.setText("", juce::dontSendNotification);
        return;
    }

    fileInfoLabel_.setText(file.getFileName(), juce::dontSendNotification);
    fileInfoLabel_.setTooltip(file.getFullPathName());

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager_.createReaderFor(file));
    if (reader == nullptr) {
        formatLabel_.setText(formatFileSize(file.getSize()), juce::dontSendNotification);
        return;
    }

    const double seconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    juce::StringArray parts;
    if (previewFileBpm_ > 0.0)
        parts.add(juce::String(juce::roundToInt(previewFileBpm_)) + " bpm");
    parts.add(seconds < 60.0 ? juce::String(seconds, seconds < 1.0 ? 2 : 1) + "s"
                             : formatDuration(seconds));
    const double khz = reader->sampleRate / 1000.0;
    parts.add((std::abs(khz - std::round(khz)) < 0.05 ? juce::String(juce::roundToInt(khz))
                                                      : juce::String(khz, 1)) +
              "k");
    parts.add(juce::String(reader->bitsPerSample) + "b");
    if (reader->numChannels == 1)
        parts.add("mono");
    formatLabel_.setText(parts.joinIntoString(kMetaSep), juce::dontSendNotification);
}

void MediaExplorerContent::navigateToDirectory(const juce::File& directory) {
    if (directory == juce::File()) {
        // Empty file = hide browser (placeholder state)
        fileBrowser_->setVisible(false);
    } else if (directory.isDirectory()) {
        fileBrowser_->setVisible(true);
        fileBrowser_->setRoot(directory);
    }
    resized();  // Ensure layout updates after visibility change
}

juce::String MediaExplorerContent::formatFileSize(int64_t bytes) {
    if (bytes < 1024) {
        return juce::String(bytes) + " B";
    } else if (bytes < 1024 * 1024) {
        return juce::String(bytes / 1024.0, 1) + " KB";
    } else {
        return juce::String(bytes / (1024.0 * 1024.0), 1) + " MB";
    }
}

juce::String MediaExplorerContent::formatDuration(double seconds) {
    int minutes = static_cast<int>(seconds) / 60;
    int secs = static_cast<int>(seconds) % 60;
    return juce::String(minutes) + ":" + juce::String(secs).paddedLeft('0', 2);
}

void MediaExplorerContent::updateMediaFilter() {
    // Rebuild the file filter based on active types and current search term
    mediaFileFilter_ = std::make_unique<MediaFileFilter>(getMediaFilterPattern(), searchTerm_);

    // Update the file browser with the new filter
    if (fileBrowser_) {
        fileBrowser_->setFileFilter(mediaFileFilter_.get());
        fileBrowser_->refresh();
    }
    // Library mode no longer auto-syncs the text into the DB browser as the
    // user types — DB search is Return-triggered (see searchBox_.onReturnKey
    // above). Empty box is the one exception: clearing the field should
    // restore the unfiltered library view without an extra Enter press.
    if (dbBrowser_ != nullptr && searchTerm_.isEmpty()) {
        dbBrowser_->setQueryText(searchTerm_);
    }

    updateSearchResults();
}

juce::String MediaExplorerContent::getMediaFilterPattern() const {
    juce::StringArray patterns;

    if (audioFilterActive_) {
        // Audio file formats
        patterns.add("*.wav");
        patterns.add("*.aiff");
        patterns.add("*.aif");
        patterns.add("*.mp3");
        patterns.add("*.ogg");
        patterns.add("*.flac");
    }

    if (midiFilterActive_ || progressionFilterActive_) {
        // MIDI file formats (progressions are .mid files on disk too).
        patterns.add("*.mid");
        patterns.add("*.midi");
    }

    if (presetFilterActive_) {
        // Preset file formats (placeholder extensions)
        patterns.add("*.magdapreset");
        patterns.add("*.magdaclip");
        // Sampler instruments (#3099).
        patterns.add("*.sfz");
        patterns.add("*.dspreset");
        patterns.add("*.sf2");
        patterns.add("*.sf3");
    }

    // If no filters active, show all supported types
    if (patterns.isEmpty()) {
        patterns.add("*.wav");
        patterns.add("*.aiff");
        patterns.add("*.aif");
        patterns.add("*.mp3");
        patterns.add("*.ogg");
        patterns.add("*.flac");
        patterns.add("*.mid");
        patterns.add("*.midi");
        patterns.add("*.magdapreset");
        patterns.add("*.magdaclip");
        // Sampler instruments (#3099).
        patterns.add("*.sfz");
        patterns.add("*.dspreset");
        patterns.add("*.sf2");
        patterns.add("*.sf3");
    }

    return patterns.joinIntoString(";");
}

bool MediaExplorerContent::isMagdaClip(const juce::File& file) {
    auto ext = file.getFileExtension().toLowerCase();
    return ext == ".magdaclip";
}

bool MediaExplorerContent::isPresetFile(const juce::File& file) {
    auto ext = file.getFileExtension().toLowerCase();
    return ext == ".magdapreset";
}

void MediaExplorerContent::applyThemeColours() {
    viewModeSelector_.setColour(juce::ComboBox::backgroundColourId,
                                ActiveTheme::getColour(ActiveTheme::SURFACE));
    viewModeSelector_.setColour(juce::ComboBox::textColourId, ActiveTheme::getTextColour());
    viewModeSelector_.setColour(juce::ComboBox::outlineColourId, ActiveTheme::getBorderColour());

    for (auto* button : {&homeButton_, &musicButton_, &desktopButton_, &browseButton_}) {
        button->setColour(juce::TextButton::buttonColourId,
                          ActiveTheme::getColour(ActiveTheme::BUTTON_NORMAL));
        button->setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
    }

    volumeSlider_.setColour(juce::Slider::backgroundColourId,
                            ActiveTheme::getColour(ActiveTheme::SURFACE));
    volumeSlider_.setColour(juce::Slider::thumbColourId,
                            ActiveTheme::getColour(ActiveTheme::CONTROL_SLIDER_THUMB));
    volumeSlider_.setColour(juce::Slider::trackColourId,
                            ActiveTheme::getColour(ActiveTheme::CONTROL_VALUE_FILL));

    volumeDbLabel_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());

    fileInfoLabel_.setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    formatLabel_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());

    applyFileBrowserThemeColours();
}

void MediaExplorerContent::applyFileBrowserThemeColours() {
    if (fileBrowser_ == nullptr)
        return;

    fileBrowser_->setColour(juce::FileBrowserComponent::currentPathBoxBackgroundColourId,
                            ActiveTheme::getColour(ActiveTheme::SURFACE));
    fileBrowser_->setColour(juce::FileBrowserComponent::currentPathBoxTextColourId,
                            ActiveTheme::getTextColour());
    fileBrowser_->setColour(juce::FileBrowserComponent::filenameBoxBackgroundColourId,
                            ActiveTheme::getColour(ActiveTheme::SURFACE));
    fileBrowser_->setColour(juce::FileBrowserComponent::filenameBoxTextColourId,
                            ActiveTheme::getTextColour());
    fileBrowser_->setColour(juce::DirectoryContentsDisplayComponent::highlightColourId,
                            ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.3f));
    fileBrowser_->setColour(juce::DirectoryContentsDisplayComponent::textColourId,
                            ActiveTheme::getTextColour());

    // FileListComponent/FileTreeComponent::findColour does not inherit from the
    // parent FileBrowserComponent, so the display component needs its own set.
    if (auto* display = dynamic_cast<juce::Component*>(fileBrowser_->getDisplayComponent())) {
        display->setColour(juce::DirectoryContentsDisplayComponent::highlightColourId,
                           ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.3f));
        display->setColour(juce::DirectoryContentsDisplayComponent::textColourId,
                           ActiveTheme::getTextColour());
        display->setColour(juce::DirectoryContentsDisplayComponent::highlightedTextColourId,
                           ActiveTheme::getTextColour());
    }
}

void MediaExplorerContent::lookAndFeelChanged() {
    applyThemeColours();
    repaint();
}

void MediaExplorerContent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getPanelBackgroundColour());

    if (!filterGroupBounds_.isEmpty()) {
        const auto group = filterGroupBounds_.toFloat();
        g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
        g.fillRoundedRectangle(group, 6.0f);
        g.setColour(ActiveTheme::getBorderColour());
        g.drawRoundedRectangle(group.reduced(0.5f), 6.0f, 1.0f);
        // On the segment edges: the buttons sit inset inside their segments.
        const float segment = group.getWidth() / static_cast<float>(kFilterSegments);
        for (int i = 1; i < kFilterSegments; ++i)
            g.drawVerticalLine(juce::roundToInt(group.getX() + segment * static_cast<float>(i)),
                               group.getY() + 1.0f, group.getBottom() - 1.0f);
    }

    if (!previewBounds_.isEmpty()) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
        g.drawHorizontalLine(previewBounds_.getY(), static_cast<float>(previewBounds_.getX()),
                             static_cast<float>(previewBounds_.getRight()));
    }
}

void MediaExplorerContent::resized() {
    auto bounds = getLocalBounds().reduced(8, 6);

    constexpr int kSegmentWidth = 34;
    constexpr int kMinSearchWidth = 160;
    // List or tree is a file view's choice; the library has neither.
    const int viewModeWidth = viewModeSelector_.isVisible() ? 72 + 8 : 0;
    auto topBar = bounds.removeFromTop(SearchTextEditor::kHeight);
    // Too narrow for one row (#3117): the search keeps the first row, filters and view drop below.
    auto controlsRow = topBar;
    if (topBar.getWidth() < kMinSearchWidth + kSegmentWidth * kFilterSegments + viewModeWidth + 8) {
        searchBox_.setBounds(topBar);
        bounds.removeFromTop(6);
        controlsRow = bounds.removeFromTop(SearchTextEditor::kHeight);
    }
    if (viewModeWidth > 0) {
        viewModeSelector_.setBounds(controlsRow.removeFromRight(72).withSizeKeepingCentre(72, 30));
        controlsRow.removeFromRight(8);
    }

    // At the panel's narrowest the segments shrink evenly to share the row (#3799).
    const int segmentWidth = juce::jmin(kSegmentWidth, controlsRow.getWidth() / kFilterSegments);
    filterGroupBounds_ = controlsRow.removeFromRight(segmentWidth * kFilterSegments);
    auto group = filterGroupBounds_;
    for (auto* btn : {audioFilterButton_.get(), midiFilterButton_.get(),
                      progressionFilterButton_.get(), presetFilterButton_.get()})
        btn->setBounds(group.removeFromLeft(segmentWidth)
                           .withSizeKeepingCentre(juce::jmin(22, segmentWidth), 22));
    controlsRow.removeFromRight(8);
    if (controlsRow.getY() == topBar.getY())
        searchBox_.setBounds(controlsRow);

    bounds.removeFromTop(8);

    homeButton_.setVisible(false);
    musicButton_.setVisible(false);
    desktopButton_.setVisible(false);
    browseButton_.setVisible(false);

    // Name row, waveform, transport. Collapsed keeps only the transport, except while a
    // media scan reports its progress in the waveform area.
    const bool showDetails = detailsButton_->getToggleState() || previewLockedForIndexing_;
    constexpr int kDetailsHeight = 22 + 6 + 56 + 8;
    constexpr int kTransportHeight = 24;
    const int previewHeight = 6 + (showDetails ? kDetailsHeight : 0) + kTransportHeight;
    previewBounds_ = bounds.removeFromBottom(previewHeight).expanded(8, 0);
    auto preview = previewBounds_.reduced(8, 0);
    preview.removeFromTop(6);

    fileInfoLabel_.setVisible(showDetails);
    formatLabel_.setVisible(showDetails);
    thumbnailComponent_->setVisible(showDetails);
    if (showDetails) {
        auto nameRow = preview.removeFromTop(22);
        formatLabel_.setBounds(nameRow.removeFromRight(juce::jmin(220, nameRow.getWidth() / 2)));
        fileInfoLabel_.setBounds(nameRow);
        preview.removeFromTop(6);

        thumbnailComponent_->setBounds(preview.removeFromTop(56));
        preview.removeFromTop(8);
    }

    auto transport = preview.removeFromTop(kTransportHeight);
    playButton_->setBounds(transport.removeFromLeft(kTransportHeight));
    transport.removeFromLeft(4);
    stopButton_->setBounds(transport.removeFromLeft(kTransportHeight));
    transport.removeFromLeft(10);
    for (auto* toggle : {autoPlayButton_.get(), syncButton_.get(), detailsButton_.get()}) {
        toggle->setBounds(transport.removeFromLeft(kTransportHeight));
        transport.removeFromLeft(4);
    }
    transport.removeFromLeft(6);

    // The dB readout gives way first when the row is narrow (#3117).
    volumeDbLabel_.setVisible(transport.getWidth() >= 120);
    if (volumeDbLabel_.isVisible())
        volumeDbLabel_.setBounds(transport.removeFromRight(60));
    volumeSlider_.setBounds(transport.removeFromRight(juce::jmin(180, transport.getWidth())));

    const int sidebarWidth = 40;
    sidebarComponent_->setBounds(bounds.removeFromLeft(sidebarWidth));
    bounds.removeFromLeft(8);

    fileBrowser_->setBounds(bounds);
    if (searchResults_) {
        searchResults_->setBounds(bounds);
    }
    if (dbBrowser_) {
        dbBrowser_->setBounds(bounds);
    }
}

void MediaExplorerContent::onActivated() {
    // The term may have changed in the plugin browser, and Library search otherwise waits for
    // Return (#3217). setQueryText skips an unchanged term.
    if (dbBrowser_ != nullptr && inLibraryMode())
        dbBrowser_->setQueryText(searchTerm_);
}

void MediaExplorerContent::onDeactivated() {
    // Stop preview when panel is deactivated
    stopPreview();
}

// FileBrowserListener implementation
void MediaExplorerContent::selectionChanged() {
    if (previewLockedForIndexing_) {
        return;
    }
    // Read selection from the underlying list directly (more reliable than
    // FileBrowserComponent's cached chosenFiles).
    auto* listComp = dynamic_cast<juce::FileListComponent*>(fileBrowser_->getDisplayComponent());
    const int numSelected = listComp ? listComp->getNumSelectedFiles() : 0;

    // Maintain sticky selection for drag. Rules:
    //   * selection size >= 2 → remember this set as the new sticky selection
    //   * size == 1 AND that single file was in the prior sticky set → keep sticky
    //     (user clicked within a multi-selection, presumably to drag it out)
    //   * otherwise → replace sticky with the current selection
    if (listComp != nullptr) {
        juce::Array<juce::File> current;
        for (int i = 0; i < numSelected; ++i)
            current.add(listComp->getSelectedFile(i));

        if (current.size() >= 2) {
            stickySelection_ = current;
            stickyRowSelection_ = listComp->getSelectedRows();
        } else if (current.size() == 1 && stickySelection_.size() >= 2 &&
                   stickySelection_.contains(current[0])) {
            // Keep sticky — user may be about to drag.
        } else {
            stickySelection_ = current;
            stickyRowSelection_ = listComp->getSelectedRows();
        }
    }

    // Multi-selection: show a summary in the preview area and stop any ongoing preview.
    if (numSelected > 1) {
        stopPreview();
        transportSource_->setSource(nullptr);
        stretchSource_.reset();
        readerSource_.reset();
        playButton_->setEnabled(false);

        juce::int64 totalBytes = 0;
        for (int i = 0; i < numSelected; ++i)
            totalBytes += listComp->getSelectedFile(i).getSize();

        fileInfoLabel_.setText(juce::String(numSelected) + " files selected",
                               juce::dontSendNotification);
        fileInfoLabel_.setTooltip({});
        formatLabel_.setText(formatFileSize(totalBytes), juce::dontSendNotification);
        if (thumbnailComponent_)
            thumbnailComponent_->setFile(juce::File());
        return;
    }

    auto selectedFile = listComp ? listComp->getSelectedFile(0) : fileBrowser_->getSelectedFile(0);

    if (!selectedFile.existsAsFile()) {
        // No valid file selected - stop preview
        stopPreview();
        transportSource_->setSource(nullptr);
        stretchSource_.reset();
        readerSource_.reset();
        playButton_->setEnabled(false);
        fileInfoLabel_.setText("No file selected", juce::dontSendNotification);
        fileInfoLabel_.setTooltip({});
        formatLabel_.setText("", juce::dontSendNotification);
        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(juce::File());
        }
        return;
    }

    // Handle different file types
    if (isAudioFile(selectedFile)) {
        loadFileForPreview(selectedFile);
        if (autoPlayButton_->getToggleState()) {
            playPreview();
        }
    } else if (isMidiFile(selectedFile)) {
        // MIDI files: show info, preview placeholder
        stopPreview();
        playButton_->setEnabled(false);

        fileInfoLabel_.setText(selectedFile.getFileName(), juce::dontSendNotification);
        fileInfoLabel_.setTooltip(selectedFile.getFullPathName());
        formatLabel_.setText("MIDI" + kMetaSep + formatFileSize(selectedFile.getSize()),
                             juce::dontSendNotification);

        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(juce::File());  // Clear thumbnail
        }
    } else if (isMagdaClip(selectedFile)) {
        // Magda clips: show info, preview placeholder
        stopPreview();
        playButton_->setEnabled(false);

        fileInfoLabel_.setText(selectedFile.getFileName(), juce::dontSendNotification);
        fileInfoLabel_.setTooltip(selectedFile.getFullPathName());
        formatLabel_.setText("Clip" + kMetaSep + formatFileSize(selectedFile.getSize()),
                             juce::dontSendNotification);

        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(juce::File());  // Clear thumbnail
        }
    } else if (isPresetFile(selectedFile)) {
        // Presets: show info, no preview
        stopPreview();
        playButton_->setEnabled(false);

        fileInfoLabel_.setText(selectedFile.getFileName(), juce::dontSendNotification);
        fileInfoLabel_.setTooltip(selectedFile.getFullPathName());
        formatLabel_.setText("Preset" + kMetaSep + formatFileSize(selectedFile.getSize()),
                             juce::dontSendNotification);

        if (thumbnailComponent_) {
            thumbnailComponent_->setFile(juce::File());  // Clear thumbnail
        }
    } else {
        // Unknown file type
        stopPreview();
        playButton_->setEnabled(false);

        fileInfoLabel_.setText(selectedFile.getFileName(), juce::dontSendNotification);
        fileInfoLabel_.setTooltip(selectedFile.getFullPathName());
        formatLabel_.setText("Unknown format" + kMetaSep + formatFileSize(selectedFile.getSize()),
                             juce::dontSendNotification);
    }
}

void MediaExplorerContent::fileClicked(const juce::File& file, const juce::MouseEvent& e) {
    // Right-click on a directory: favorites + index actions.
    if (e.mods.isPopupMenu() && file.isDirectory()) {
        juce::PopupMenu menu;
        auto favorites = magda::Config::getInstance().getBrowserFavorites();
        auto path = file.getFullPathName().toStdString();
        bool alreadyFavorite = std::ranges::contains(favorites, path);

        if (alreadyFavorite) {
            menu.addItem(1, "Remove from favorites");
        } else if (sidebarComponent_->canAddFavorite()) {
            menu.addItem(2, "Add to favorites");
        } else {
            // SectionHeader, not addItem(0, …) — JUCE asserts on id 0
            // because it's reserved for "user dismissed". Section headers
            // are the sanctioned way to put non-clickable label text.
            menu.addSectionHeader("Favorites full (max 8)");
        }
        menu.addSeparator();
        // Context-aware: first-time Index when nothing under this folder is
        // in the DB; otherwise expose the two existing-data modes
        // (Scan for new files / Re-index everything). Range-query against
        // the path index is O(log N) so it's safe to run on every right-
        // click.
        const bool alreadyIndexed = magda::media::hasIndexedDescendantOfFolder(
            std::filesystem::path(file.getFullPathName().toStdString()));
        if (alreadyIndexed) {
            menu.addItem(4, "Scan for new files");
            menu.addItem(3, "Re-index this folder");
            menu.addItem(6, "Change folder location...");
            menu.addSeparator();
            menu.addItem(5, "Remove from media library");
        } else {
            menu.addItem(3, "Index this folder");
        }

        menu.showMenuAsync(juce::PopupMenu::Options(), [this, path, file,
                                                        alreadyIndexed](int result) {
            if (result == 1) {
                auto favs = magda::Config::getInstance().getBrowserFavorites();
                std::erase(favs, path);
                magda::Config::getInstance().setBrowserFavorites(favs);
                magda::Config::getInstance().save();
                sidebarComponent_->rebuildFavoriteButtons();
            } else if (result == 2) {
                auto favs = magda::Config::getInstance().getBrowserFavorites();
                favs.push_back(path);
                magda::Config::getInstance().setBrowserFavorites(favs);
                magda::Config::getInstance().save();
                sidebarComponent_->rebuildFavoriteButtons();
            } else if (result == 3 && dbBrowser_) {
                dbBrowser_->startIndexing(
                    file, alreadyIndexed ? magda::media::MediaDbIndexer::Mode::ForceAll
                                         : magda::media::MediaDbIndexer::Mode::Incremental);
            } else if (result == 4 && dbBrowser_) {
                dbBrowser_->startIndexing(file, magda::media::MediaDbIndexer::Mode::OnlyNew);
            } else if (result == 5 && dbBrowser_) {
                const auto folderName = file.getFileName();
                const auto fsPath = std::filesystem::path(file.getFullPathName().toStdString());
                juce::Component::SafePointer<MediaExplorerContent> self(this);
                juce::AlertWindow::showAsync(
                    juce::MessageBoxOptions{}
                        .withIconType(juce::MessageBoxIconType::WarningIcon)
                        .withTitle("Remove folder from media library")
                        .withMessage("Remove every indexed entry under \"" + folderName +
                                     "\" from the media library?\n"
                                     "Your audio files on disk are untouched.")
                        .withButton("Remove", 1)
                        .withButton("Cancel", 0),
                    [self, fsPath](int choice) {
                        if (self == nullptr || choice != 1) {
                            return;
                        }
                        magda::media::removeFolderFromLibrary(fsPath);
                        if (self->dbBrowser_ != nullptr) {
                            self->dbBrowser_->refresh();
                        }
                    });
            } else if (result == 6 && dbBrowser_) {
                const auto fsPath = std::filesystem::path(file.getFullPathName().toStdString());
                juce::Component::SafePointer<MediaExplorerContent> self(this);
                moveFolderChooser_ = std::make_unique<juce::FileChooser>(
                    "Choose the new parent folder",
                    file.getParentDirectory().exists()
                        ? file.getParentDirectory()
                        : juce::File::getSpecialLocation(juce::File::userHomeDirectory));
                moveFolderChooser_->launchAsync(
                    juce::FileBrowserComponent::openMode |
                        juce::FileBrowserComponent::canSelectDirectories,
                    [self, fsPath](const juce::FileChooser& fc) {
                        if (self == nullptr) {
                            return;
                        }
                        const auto picked = fc.getResult();
                        if (!picked.isDirectory()) {
                            return;
                        }
                        // The chooser returns the new PARENT directory.
                        // The folder itself keeps its original name at the
                        // new location, so build the full destination by
                        // appending the source folder's leaf name.
                        const auto newParent =
                            std::filesystem::path(picked.getFullPathName().toStdString());
                        const auto newFullPath = newParent / fsPath.filename();

                        auto showError = [](const juce::String& msg) {
                            juce::AlertWindow::showAsync(
                                juce::MessageBoxOptions{}
                                    .withIconType(juce::MessageBoxIconType::WarningIcon)
                                    .withTitle("Move folder")
                                    .withMessage(msg)
                                    .withButton("OK", 0),
                                nullptr);
                        };

                        if (newFullPath == fsPath) {
                            showError(juce::String::fromUTF8(
                                "The new parent is the folder's current parent — "
                                "nothing to do."));
                            return;
                        }
                        std::error_code ec;
                        if (std::filesystem::exists(newFullPath, ec)) {
                            showError("A folder named \"" +
                                      juce::String(fsPath.filename().string()) +
                                      "\" already exists at the chosen location. Pick a "
                                      "different parent or remove the existing folder "
                                      "first.");
                            return;
                        }

                        // Release every handle MAGDA holds on the
                        // source tree before attempting the rename.
                        // Two of our subsystems can keep the source
                        // alive:
                        //   1. The file browser's
                        //      DirectoryContentsList polls its current
                        //      root and enumerates child entries; if
                        //      that root is at or under the folder we
                        //      want to move, switching it away first
                        //      makes the worker stop walking the
                        //      doomed directory.
                        //   2. The preview transport keeps an audio
                        //      reader open on the last-played file,
                        //      which sits underneath the source
                        //      folder when the user just auditioned
                        //      something from it.
                        // POSIX would silently let the rename happen
                        // with these handles still open, but Windows
                        // returns access-denied — so the cleanup is
                        // required there and harmless elsewhere.
                        if (self->fileBrowser_ != nullptr) {
                            const auto parent = fsPath.parent_path();
                            if (!parent.empty()) {
                                self->fileBrowser_->setRoot(
                                    juce::File(juce::String(parent.string())));
                            }
                        }
                        self->stopPreview();
                        if (self->transportSource_) {
                            self->transportSource_->setSource(nullptr);
                        }
                        self->currentPreviewFile_ = juce::File();

                        // Physically move the folder first; only update
                        // the library rows if that succeeded, otherwise
                        // the DB would point at a path that doesn't
                        // exist on disk (the original bug).
                        std::filesystem::rename(fsPath, newFullPath, ec);
                        if (ec) {
                            juce::Logger::writeToLog(
                                juce::String("[moveFolder] rename failed: code=") +
                                juce::String(ec.value()) + " msg='" + juce::String(ec.message()) +
                                "' src='" + juce::String(fsPath.string()) + "' dst='" +
                                juce::String(newFullPath.string()) + "'");
                            showError(
                                "Could not move the folder on disk: " + juce::String(ec.message()) +
                                " (code " + juce::String(ec.value()) +
                                ").\n\nOn Windows this usually means MAGDA, "
                                "File Explorer, or an antivirus is holding the "
                                "folder open. Close any preview, switch the "
                                "explorer pane to a different folder, then try "
                                "again. The media library was not changed.");
                            return;
                        }

                        const int rows = magda::media::moveFolderInLibrary(fsPath, newFullPath);
                        if (rows < 0) {
                            // DB update failed after the disk move succeeded.
                            // Put the folder back so we don't leave the user
                            // with stale DB rows AND a moved folder.
                            std::error_code revertEc;
                            std::filesystem::rename(newFullPath, fsPath, revertEc);
                            showError("The folder was moved on disk, but the library update "
                                      "was rolled back (likely a name collision). The folder "
                                      "has been moved back to its original location.");
                            return;
                        }
                        // Navigate the explorer to the new parent so
                        // the user lands on the moved folder instead
                        // of staring at the old (now empty of it)
                        // location.
                        if (self->fileBrowser_ != nullptr) {
                            self->fileBrowser_->setRoot(
                                juce::File(juce::String(newParent.string())));
                        }
                        if (self->dbBrowser_ != nullptr) {
                            self->dbBrowser_->refresh();
                        }
                    });
            }
        });
        return;
    }

    // Store for potential drag (all media types are draggable)
    fileForDrag_ = file;
    mouseDownPosition_ = e.getScreenPosition();
}

void MediaExplorerContent::fileDoubleClicked(const juce::File& file) {
    if (previewLockedForIndexing_) {
        return;
    }
    // Only audio files can be played on double-click
    if (isAudioFile(file)) {
        loadFileForPreview(file);
        playPreview();
    }
}

void MediaExplorerContent::browserRootChanged(const juce::File& /*newRoot*/) {
    // Clear the search term when the user navigates to a new root directory so
    // the filter doesn't silently hide files in the new location.
    if (searchTerm_.isNotEmpty()) {
        searchTerm_ = juce::String();
        searchBox_.setText(juce::String(), juce::dontSendNotification);
        stopTimer();
        updateMediaFilter();
    }
}

// ChangeListener implementation
void MediaExplorerContent::changeListenerCallback(juce::ChangeBroadcaster* source) {
    if (source == transportSource_.get()) {
        if (transportSource_->hasStreamFinished()) {
            stopPreview();
        }
    }
}

// MouseListener implementation for drag detection
void MediaExplorerContent::mouseDrag(const juce::MouseEvent& e) {
    if (isDraggingFile_ || !fileForDrag_.existsAsFile() || e.getDistanceFromDragStart() <= 5)
        return;

    isDraggingFile_ = true;

    auto* listComp = dynamic_cast<juce::FileListComponent*>(fileBrowser_->getDisplayComponent());

    juce::StringArray paths;

    // Prefer the sticky selection if the drag started from one of its files.
    if (stickySelection_.size() >= 2 && stickySelection_.contains(fileForDrag_)) {
        for (const auto& f : stickySelection_) {
            if (f.existsAsFile() && mediaFileFilter_->isFileSuitable(f))
                paths.addIfNotAlreadyThere(f.getFullPathName());
        }
    } else if (listComp != nullptr) {
        const int numSelected = listComp->getNumSelectedFiles();
        for (int i = 0; i < numSelected; ++i) {
            auto f = listComp->getSelectedFile(i);
            if (f.existsAsFile() && mediaFileFilter_->isFileSuitable(f))
                paths.addIfNotAlreadyThere(f.getFullPathName());
        }
    }

    if (paths.isEmpty() && mediaFileFilter_->isFileSuitable(fileForDrag_))
        paths.add(fileForDrag_.getFullPathName());

    if (!paths.isEmpty()) {
        // Build a compact drag image showing the file names instead of
        // letting JUCE auto-snapshot the entire browser panel. Only the
        // internal (Linux) route uses it; the OS route draws its own.
        const int rowH = 18;
        const int maxRows = juce::jmin(paths.size(), 5);
        const int hasMore = (paths.size() > maxRows) ? 1 : 0;
        const int width = 240;
        const int height = (maxRows + hasMore) * rowH + 6;

        juce::Image dragImg(juce::Image::ARGB, width, height, true);
        {
            juce::Graphics g(dragImg);
            g.setColour(juce::Colours::black.withAlpha(0.78f));
            g.fillRoundedRectangle(0.0f, 0.0f, static_cast<float>(width),
                                   static_cast<float>(height), 4.0f);
            g.setColour(juce::Colours::white);
            g.setFont(FontManager::getInstance().getUIFont(13.0f));
            for (int i = 0; i < maxRows; ++i) {
                g.drawText(juce::File(paths[i]).getFileName(), 8, 3 + i * rowH, width - 16, rowH,
                           juce::Justification::centredLeft, true);
            }
            if (hasMore) {
                g.drawText("+" + juce::String(paths.size() - maxRows) + " more", 8,
                           3 + maxRows * rowH, width - 16, rowH, juce::Justification::centredLeft,
                           true);
            }
        }

        // Internal drag on Linux, OS drag elsewhere — see InternalFileDrag.hpp.
        const juce::Component::SafePointer<MediaExplorerContent> self(this);
        magda::dnd::startFilesDrag(this, paths, juce::ScaledImage(dragImg), [self]() {
            if (self != nullptr)
                self->isDraggingFile_ = false;
        });

        if (stickyRowSelection_.size() >= 2 && listComp != nullptr)
            listComp->setSelectedRows(stickyRowSelection_);
    }
}

void MediaExplorerContent::mouseUp(const juce::MouseEvent& /*e*/) {
    // isDraggingFile_ stays set until the drag itself reports it ended.
    fileForDrag_ = juce::File();
}

void MediaExplorerContent::timerCallback() {
    stopTimer();
    updateMediaFilter();
}

// While a search term is active in filesystem mode, the recursive results
// list replaces the browser; clearing the term (or leaving filesystem mode)
// restores it. Called from updateMediaFilter and applyView so every search /
// filter / mode / root transition re-derives the visibility.
void MediaExplorerContent::updateSearchResults() {
    if (!searchResults_)
        return;
    const bool active =
        currentView_.mode == ViewState::Mode::Filesystem && searchTerm_.isNotEmpty();
    if (active) {
        searchResults_->startSearch(fileBrowser_ ? fileBrowser_->getRoot()
                                                 : pickStartupFilesystemRoot(),
                                    searchTerm_, getMediaFilterPattern());
    } else {
        searchResults_->cancel();
    }
    searchResults_->setVisible(active);
    if (fileBrowser_)
        fileBrowser_->setVisible(currentView_.mode == ViewState::Mode::Filesystem && !active);
}

void MediaExplorerContent::searchResultSelected(const juce::File& file) {
    if (previewLockedForIndexing_ || !file.existsAsFile())
        return;
    fileForDrag_ = file;
    if (isAudioFile(file)) {
        loadFileForPreview(file);
        if (autoPlayButton_->getToggleState())
            playPreview();
    } else {
        stopPreview();
        playButton_->setEnabled(false);
    }
    updateFileInfo(file);
    if (thumbnailComponent_)
        thumbnailComponent_->setFile(isAudioFile(file) ? file : juce::File());
}

void MediaExplorerContent::searchResultClicked(const juce::File& file, const juce::MouseEvent& e) {
    // Mirror fileClicked's drag capture so results can drag to the arrangement.
    fileForDrag_ = file;
    mouseDownPosition_ = e.getScreenPosition();
}

}  // namespace magda::daw::ui
