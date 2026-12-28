// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VersionsContent.hpp"

#include <algorithm>
#include <functional>
#include <initializer_list>

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "core/StringTable.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"
#include "ui/windows/MenuManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kPad = 10;
constexpr int kBarHeight = 46;
constexpr int kRowHeight = 46;
constexpr int kCompactRowHeight = 24;
constexpr int kFilterHeight = 30;
constexpr int kNumberWidth = 22;
constexpr int kDotSize = 7;
constexpr int kAuthorDotSize = 6;

juce::String numbered(const juce::String& key, int number) {
    return tr(key).replace("{0}", juce::String(number));
}

juce::String dot() {
    return juce::String(juce::CharPointer_UTF8(" \xc2\xb7 "));
}

juce::String whenText(juce::Time time) {
    const auto sameDay = [](juce::Time a, juce::Time b) {
        return a.getYear() == b.getYear() && a.getDayOfYear() == b.getDayOfYear();
    };
    const auto now = juce::Time::getCurrentTime();
    const auto clock = time.formatted("%H:%M");
    if (sameDay(time, now))
        return tr("versions.today") + " " + clock;
    if (sameDay(time, now - juce::RelativeTime::days(1)))
        return tr("versions.yesterday") + " " + clock;
    return time.formatted("%d %b %H:%M");
}

juce::String titleOf(const ProjectVersion& version) {
    if (version.beforeRestoring != 0)
        return numbered("versions.before_restoring", version.beforeRestoring);
    return version.message.isEmpty() ? tr("versions.no_message") : version.message;
}

juce::String detailOf(const ProjectVersion& version) {
    auto text = whenText(version.time);
    if (version.restoredFrom != 0)
        text << dot() << numbered("versions.from", version.restoredFrom);
    if (version.beforeRestoring != 0)
        text << dot() << tr("versions.automatic");
    return text;
}

/// The detail line, led by the author's dot and name when the entry has one.
void drawDetail(juce::Graphics& g, juce::Rectangle<int> area, const VersionHistoryEntry& entry,
                juce::Justification justification) {
    auto text = detailOf(entry.version);
    if (entry.author.isNotEmpty()) {
        g.setColour(entry.authorColour);
        g.fillEllipse(area.removeFromLeft(kAuthorDotSize)
                          .withSizeKeepingCentre(kAuthorDotSize, kAuthorDotSize)
                          .toFloat());
        area.removeFromLeft(5);
        text = entry.author + dot() + text;
    }
    g.setFont(FontManager::getInstance().getUIFont(11.0f));
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    g.drawText(text, area, justification, true);
}

/// Two lines, title over detail, in @p area.
void drawTwoLines(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& title,
                  const juce::Font& titleFont, juce::Colour titleColour,
                  const std::function<void(juce::Rectangle<int>)>& drawDetailLine) {
    auto top = area.removeFromTop(area.getHeight() / 2 + 1);
    g.setFont(titleFont);
    g.setColour(titleColour);
    g.drawText(title, top.withTrimmedBottom(1), juce::Justification::bottomLeft, true);
    drawDetailLine(area.withTrimmedTop(1).withHeight(14));
}
}  // namespace

/** @brief The version rows, newest first; the hovered row shows Restore. An entry that is not
 *  named gets a compact one-line row. */
class VersionsContent::VersionList : public juce::Component {
  public:
    explicit VersionList(VersionsContent& owner) : owner_(owner) {
        restoreButton_.setButtonText(tr("versions.restore.button"));
        restoreButton_.setLookAndFeel(&owner_.buttonLook_);
        restoreButton_.setTooltip(tr("versions.restore.tooltip"));
        restoreButton_.addMouseListener(this, false);
        restoreButton_.onClick = [this] {
            if (hovered_ >= 0 && hovered_ < static_cast<int>(owner_.shown_.size()))
                owner_.confirmRestore(rowEntry(hovered_));
        };
        addChildComponent(restoreButton_);
        applyColours();
    }

    ~VersionList() override {
        restoreButton_.setLookAndFeel(nullptr);
    }

    void applyColours() {
        restoreButton_.setColour(juce::TextButton::buttonColourId,
                                 ActiveTheme::getColour(ActiveTheme::SURFACE));
        restoreButton_.setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
        restoreButton_.setColour(juce::ComboBox::outlineColourId, ActiveTheme::getBorderColour());
    }

    void update() {
        rowTops_.clear();
        int y = 0;
        for (int row = 0; row < static_cast<int>(owner_.shown_.size()); ++row) {
            rowTops_.push_back(y);
            y += rowEntry(row).named ? kRowHeight : kCompactRowHeight;
        }
        rowTops_.push_back(y);
        setSize(getWidth(), y);
        setHovered(-1);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto& fonts = FontManager::getInstance();
        const int count = static_cast<int>(owner_.shown_.size());
        for (int row = 0; row < count; ++row) {
            const auto& entry = rowEntry(row);
            const auto& version = entry.version;
            auto area = rowBounds(row);
            if (row == hovered_) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER));
                g.fillRect(area);
            }
            g.setColour(ActiveTheme::getBorderColour());
            g.fillRect(area.removeFromBottom(1));
            area.reduce(kPad, 0);
            g.setFont(fonts.getUIFont(entry.named ? 12.0f : 11.0f));
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.drawText("v" + juce::String(version.number), area.removeFromLeft(kNumberWidth),
                       juce::Justification::centredLeft, false);
            area.removeFromLeft(8);
            if (row == hovered_)
                area.removeFromRight(restoreButton_.getWidth() + 8);
            if (!entry.named) {
                drawDetail(g, area, entry, juce::Justification::centredLeft);
                continue;
            }
            const bool plain = version.beforeRestoring == 0 && version.message.isNotEmpty();
            auto titleFont = fonts.getUIFont(12.0f);
            drawTwoLines(
                g, area, titleOf(version), plain ? titleFont : titleFont.italicised(),
                ActiveTheme::getColour(plain ? ActiveTheme::TEXT_PRIMARY
                                             : ActiveTheme::TEXT_SECONDARY),
                [&](auto line) { drawDetail(g, line, entry, juce::Justification::centredLeft); });
        }
    }

    void mouseMove(const juce::MouseEvent& e) override {
        setHovered(rowAt(e.getEventRelativeTo(this).y));
    }

    void mouseExit(const juce::MouseEvent&) override {
        if (!isMouseOver(true))
            setHovered(-1);
    }

  private:
    VersionsContent& owner_;
    juce::TextButton restoreButton_;
    int hovered_ = -1;
    /// Each row's top, then the list's bottom.
    std::vector<int> rowTops_{0};

    const VersionHistoryEntry& rowEntry(int row) const {
        return owner_.shown_[owner_.shown_.size() - 1 - static_cast<size_t>(row)];
    }

    juce::Rectangle<int> rowBounds(int row) const {
        const auto top = rowTops_[static_cast<size_t>(row)];
        return {0, top, getWidth(), rowTops_[static_cast<size_t>(row) + 1] - top};
    }

    int rowAt(int y) const {
        if (y < 0 || y >= rowTops_.back())
            return -1;
        const auto next = std::ranges::upper_bound(rowTops_, y);
        return static_cast<int>(next - rowTops_.begin()) - 1;
    }

    void setHovered(int row) {
        if (row == hovered_)
            return;
        hovered_ = row;
        restoreButton_.setVisible(row >= 0);
        if (row >= 0) {
            const auto area = rowBounds(row).withTrimmedBottom(1).reduced(kPad, 0);
            const int height = juce::jmin(22, area.getHeight() - 2);
            restoreButton_.setBounds(
                area.withLeft(area.getRight() - 64).withSizeKeepingCentre(64, height));
        }
        repaint();
    }
};

VersionsContent::VersionsContent() : list_(std::make_unique<VersionList>(*this)) {
    setName("Versions");

    messageEditor_.setTextToShowWhenEmpty(tr("versions.placeholder"),
                                          ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    messageEditor_.setFont(FontManager::getInstance().getUIFont(12.0f));
    messageEditor_.setIndents(8, 6);
    messageEditor_.setTooltip(tr("versions.message.tooltip"));
    messageEditor_.onReturnKey = [this] { commit(); };
    addAndMakeVisible(messageEditor_);

    commitButton_.setButtonText(tr("versions.commit.button"));
    commitButton_.setLookAndFeel(&buttonLook_);
    commitButton_.setTooltip(tr("versions.commit.tooltip"));
    commitButton_.onClick = [this] { commit(); };
    addAndMakeVisible(commitButton_);

    authorBox_.onChange = [this] {
        const int index = authorBox_.getSelectedId() - 2;
        auto filter = filter_;
        filter.author = index >= 0 && index < static_cast<int>(authors_.size())
                            ? authors_[static_cast<size_t>(index)]
                            : juce::String();
        setFilter(filter);
    };
    authorBox_.setTooltip(tr("versions.author.tooltip"));
    addChildComponent(authorBox_);
    for (auto* button : {&allButton_, &namedButton_}) {
        button->setLookAndFeel(&filterButtonLook_);
        button->setClickingTogglesState(true);
        button->setRadioGroupId(1);
        button->onClick = [this] {
            auto filter = filter_;
            filter.namedOnly = namedButton_.getToggleState();
            if (filter.namedOnly != filter_.namedOnly)
                setFilter(filter);
        };
        addChildComponent(*button);
    }
    allButton_.setButtonText(tr("versions.filter.all"));
    allButton_.setTooltip(tr("versions.filter.all.tooltip"));
    allButton_.setConnectedEdges(juce::Button::ConnectedOnRight);
    allButton_.setToggleState(true, juce::dontSendNotification);
    namedButton_.setButtonText(tr("versions.filter.named"));
    namedButton_.setTooltip(tr("versions.filter.named.tooltip"));
    namedButton_.setConnectedEdges(juce::Button::ConnectedOnLeft);

    viewport_.setViewedComponent(list_.get(), false);
    viewport_.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport_);

    applyColours();
    ProjectManager::getInstance().addListener(this);
    VersionHistory::getInstance().addListener(this);
}

VersionsContent::~VersionsContent() {
    VersionHistory::getInstance().removeListener(this);
    ProjectManager::getInstance().removeListener(this);
    commitButton_.setLookAndFeel(nullptr);
    allButton_.setLookAndFeel(nullptr);
    namedButton_.setLookAndFeel(nullptr);
}

void VersionsContent::applyColours() {
    messageEditor_.setColour(juce::TextEditor::backgroundColourId,
                             ActiveTheme::getColour(ActiveTheme::INPUT_BACKGROUND));
    messageEditor_.setColour(juce::TextEditor::outlineColourId, ActiveTheme::getBorderColour());
    messageEditor_.setColour(juce::TextEditor::textColourId, ActiveTheme::getTextColour());
    commitButton_.setColour(juce::TextButton::buttonColourId,
                            ActiveTheme::getColour(ActiveTheme::BUTTON_ACTIVE));
    commitButton_.setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
    authorBox_.setColour(juce::ComboBox::backgroundColourId,
                         ActiveTheme::getColour(ActiveTheme::INPUT_BACKGROUND));
    authorBox_.setColour(juce::ComboBox::textColourId, ActiveTheme::getTextColour());
    authorBox_.setColour(juce::ComboBox::outlineColourId, ActiveTheme::getBorderColour());
    for (auto* button : {&allButton_, &namedButton_}) {
        button->setColour(juce::TextButton::buttonColourId,
                          ActiveTheme::getColour(ActiveTheme::SURFACE));
        button->setColour(juce::TextButton::buttonOnColourId,
                          ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER));
        button->setColour(juce::TextButton::textColourOffId,
                          ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        button->setColour(juce::TextButton::textColourOnId, ActiveTheme::getTextColour());
        button->setColour(juce::ComboBox::outlineColourId, ActiveTheme::getBorderColour());
    }
    list_->applyColours();
}

void VersionsContent::lookAndFeelChanged() {
    applyColours();
}

void VersionsContent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getPanelBackgroundColour());
    g.setColour(ActiveTheme::getBorderColour());
    g.fillRect(0, kBarHeight - 1, getWidth(), 1);

    auto row = workingRowBounds();
    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
    g.fillRect(row);
    g.setColour(ActiveTheme::getBorderColour());
    g.fillRect(row.removeFromBottom(1));
    row.reduce(kPad, 0);

    const bool uncommitted = working_.since != 0 && working_.matches == 0;
    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    const auto dim = ActiveTheme::getColour(ActiveTheme::TEXT_DIM);
    g.setColour(uncommitted ? accent : dim);
    g.fillEllipse(row.removeFromLeft(kDotSize).withSizeKeepingCentre(kDotSize, kDotSize).toFloat());
    row.removeFromLeft(8);

    juce::String detail = tr("versions.working.none");
    if (working_.matches != 0)
        detail = numbered("versions.working.matches", working_.matches);
    else if (uncommitted)
        detail = numbered("versions.working.since", working_.since);
    drawTwoLines(g, row, tr("versions.working"), FontManager::getInstance().getUIFont(12.0f),
                 ActiveTheme::getTextColour(), [&](auto line) {
                     g.setFont(FontManager::getInstance().getUIFont(11.0f));
                     g.setColour(uncommitted ? accent : dim);
                     g.drawText(detail, line, juce::Justification::centredLeft, true);
                 });

    if (!authors_.empty()) {
        g.setColour(ActiveTheme::getBorderColour());
        g.fillRect(filterBarBounds().removeFromBottom(1));
    }
}

void VersionsContent::resized() {
    auto bar = getLocalBounds().removeFromTop(kBarHeight).withTrimmedBottom(1).reduced(kPad);
    commitButton_.setBounds(bar.removeFromRight(
        juce::GlyphArrangement::getStringWidthInt(FontManager::getInstance().getUIFontBold(12.0f),
                                                  commitButton_.getButtonText()) +
        24));
    bar.removeFromRight(6);
    messageEditor_.setBounds(bar);

    auto filterBar = filterBarBounds().withTrimmedBottom(1).reduced(kPad, 5);
    authorBox_.setBounds(filterBar.removeFromLeft(juce::jmin(140, filterBar.getWidth() / 2)));
    namedButton_.setBounds(filterBar.removeFromRight(54));
    allButton_.setBounds(filterBar.removeFromRight(40));

    viewport_.setBounds(getLocalBounds().withTrimmedTop(filterBarBounds().getBottom()));
    list_->setSize(viewport_.getMaximumVisibleWidth(), list_->getHeight());
}

juce::Rectangle<int> VersionsContent::workingRowBounds() const {
    return {0, kBarHeight, getWidth(), kRowHeight};
}

juce::Rectangle<int> VersionsContent::filterBarBounds() const {
    return {0, workingRowBounds().getBottom(), getWidth(), authors_.empty() ? 0 : kFilterHeight};
}

void VersionsContent::setFilter(VersionFilter filter) {
    filter_ = std::move(filter);
    shown_ = filterEntries(entries_, filter_);
    list_->update();
    list_->setSize(viewport_.getMaximumVisibleWidth(), list_->getHeight());
}

void VersionsContent::updateFilterBar(std::vector<juce::String> authors) {
    if (std::ranges::find(authors, filter_.author) == authors.end())
        filter_.author = {};
    if (authors != authors_) {
        const bool shownBefore = !authors_.empty();
        authors_ = std::move(authors);
        authorBox_.clear(juce::dontSendNotification);
        authorBox_.addItem(tr("versions.filter.everyone"), 1);
        for (size_t i = 0; i < authors_.size(); ++i)
            authorBox_.addItem(authors_[i], static_cast<int>(i) + 2);
        if (shownBefore != !authors_.empty()) {
            for (auto* control :
                 std::initializer_list<juce::Component*>{&authorBox_, &allButton_, &namedButton_})
                control->setVisible(!authors_.empty());
            resized();
        }
    }
    const auto selected = std::ranges::find(authors_, filter_.author);
    authorBox_.setSelectedId(
        filter_.author.isEmpty() ? 1 : static_cast<int>(selected - authors_.begin()) + 2,
        juce::dontSendNotification);
    (filter_.namedOnly ? namedButton_ : allButton_)
        .setToggleState(true, juce::dontSendNotification);
}

void VersionsContent::onActivated() {
    if (stale_)
        refresh();
}

void VersionsContent::visibilityChanged() {
    if (stale_)
        refresh();
}

void VersionsContent::refresh() {
    if (!isShowing()) {
        stale_ = true;
        return;
    }
    stale_ = false;
    const auto source = VersionHistory::getInstance().active();
    entries_ = source->entries();
    updateFilterBar(authorsOf(entries_));
    shown_ = filterEntries(entries_, filter_);
    working_ = source->workingState();
    list_->update();
    list_->setSize(viewport_.getMaximumVisibleWidth(), list_->getHeight());
    repaint();
}

void VersionsContent::commit() {
    auto& projects = ProjectManager::getInstance();
    if (!projects.hasOpenProject() || !projects.getCurrentProjectFile().existsAsFile()) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon,
                                               tr("versions.commit.title"),
                                               tr("versions.alert.save_first"));
        return;
    }
    const auto committed =
        VersionHistory::getInstance().active()->commit(messageEditor_.getText().trim());
    if (committed.failed()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon, tr("versions.commit.title"),
            tr("versions.alert.commit_failed") + " " + committed.getErrorMessage());
        return;
    }
    messageEditor_.clear();
}

void VersionsContent::confirmRestore(const VersionHistoryEntry& entry) {
    const auto& version = entry.version;
    auto body = version.message.isNotEmpty() && version.beforeRestoring == 0
                    ? tr("versions.restore.goes_back").replace("{0}", version.message)
                    : numbered("versions.restore.goes_back_plain", version.number);
    if (working_.matches == 0 && !entries_.empty())
        body << " " << numbered("versions.restore.saved_first", entries_.back().version.number + 1);
    body << " " << tr("versions.restore.undo_cleared");

    const int number = version.number;
    auto* prompt = new MagdaAlertWindow(numbered("versions.restore.title", number), body,
                                        juce::MessageBoxIconType::NoIcon, this);
    prompt->addButton(tr("versions.restore.button"), 1);
    prompt->addButton(tr("dialogs.cancel"), 0);
    prompt->enterModalState(true, juce::ModalCallbackFunction::create([prompt, entry](int result) {
                                delete prompt;
                                if (result == 1)
                                    MenuManager::getInstance().restoreVersion(entry);
                            }),
                            false);
}

void VersionsContent::projectOpened(const ProjectInfo&) {
    refresh();
}

void VersionsContent::projectSaved(const ProjectInfo&) {
    refresh();
}

void VersionsContent::projectClosed() {
    refresh();
}

void VersionsContent::projectDirtyStateChanged(bool) {
    refresh();
}

void VersionsContent::versionHistoryChanged() {
    refresh();
}

}  // namespace magda::daw::ui
