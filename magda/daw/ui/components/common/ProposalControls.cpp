// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ProposalControls.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "../../../api/remote_api_host.hpp"
#include "../../../api/remote_change_preview.hpp"
#include "../../../api/remote_proposals.hpp"
#include "../../../api/remote_service.hpp"
#include "../../../core/StringTable.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/DialogLookAndFeel.hpp"
#include "../../themes/FontManager.hpp"
#include "MarkedText.hpp"

namespace magda::daw::ui {

namespace {
using remote::ChangeLine;

constexpr int kPad = 12;
constexpr int kTitlePad = 10;
constexpr int kRowPad = 7;
constexpr int kMarkWidth = 22;
constexpr int kNotesHeight = 46;
constexpr int kMaxListHeight = 320;
constexpr int kDetailHeight = 18;
constexpr int kButtonHeight = 26;
constexpr int kButtonWidth = 78;
constexpr int kFooterHeight = kButtonHeight + 20;
constexpr int kIdleHeight = 44;

juce::Font bodyFont() {
    return FontManager::getInstance().getUIFont(13.0f);
}

juce::Font smallFont() {
    return FontManager::getInstance().getUIFont(11.5f);
}

juce::TextLayout layoutText(const juce::AttributedString& text, int width) {
    juce::TextLayout layout;
    layout.createLayout(text, static_cast<float>(juce::jmax(1, width)));
    return layout;
}

int heightOf(const juce::TextLayout& layout) {
    return static_cast<int>(std::ceil(layout.getHeight()));
}

juce::AttributedString plain(const juce::String& text, const juce::Font& font,
                             juce::Colour colour) {
    juce::AttributedString s;
    s.setWordWrap(juce::AttributedString::byWord);
    s.append(text, font, colour);
    return s;
}

/// The right-hand column: a dim remark, or the old value and the new one.
juce::AttributedString valueText(const ChangeLine& line) {
    juce::AttributedString s;
    s.setWordWrap(juce::AttributedString::byWord);
    s.setJustification(juce::Justification::topRight);
    const auto dim = ActiveTheme::getSecondaryTextColour();
    if (line.after.isNotEmpty()) {
        if (line.before.isNotEmpty())
            s.append(line.before + juce::String::fromUTF8(" \xe2\x86\x92 "), bodyFont(), dim);
        s.append(line.after, bodyFont().boldened(), ActiveTheme::getTextColour());
    } else if (line.detail.isNotEmpty()) {
        s.append(line.detail, bodyFont(), dim);
    }
    return s;
}

std::pair<juce::String, juce::Colour> markFor(ChangeLine::Kind kind) {
    switch (kind) {
        case ChangeLine::Kind::Added:
            return {"+", ActiveTheme::getColour(ActiveTheme::STATUS_SUCCESS)};
        case ChangeLine::Kind::Removed:
            return {juce::String::fromUTF8("\xe2\x88\x92"),
                    ActiveTheme::getColour(ActiveTheme::STATUS_ERROR)};
        case ChangeLine::Kind::Changed:
            return {"~", ActiveTheme::getColour(ActiveTheme::STATUS_WARNING)};
        case ChangeLine::Kind::Described:
            break;
    }
    return {juce::String::fromUTF8("\xe2\x80\xa2"), ActiveTheme::getSecondaryTextColour()};
}

void paintNotes(juce::Graphics& g, juce::Rectangle<float> area, const ChangeLine& line) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    g.fillRoundedRectangle(area, 3.0f);

    double length = line.lengthBeats;
    for (const auto& note : line.notes)
        length = juce::jmax(length, note.beat + note.lengthBeats);
    if (length <= 0.0)
        return;
    const auto x = [&](double beat) {
        return area.getX() + static_cast<float>(beat / length) * area.getWidth();
    };

    // Past this many bars the lines would be closer than they help.
    if (line.barBeats > 0.0 && length / line.barBeats <= 64.0) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::HAIRLINE));
        for (double beat = line.barBeats; beat < length - 1.0e-6; beat += line.barBeats)
            g.fillRect(x(beat), area.getY(), 1.0f, area.getHeight());
    }

    const auto [low, high] = std::ranges::minmax(line.notes, {}, &ChangeLine::Note::number);
    // A single pitch sits in the middle, and a narrow range is not blown up to the full height.
    const float span = juce::jmax(8.0f, static_cast<float>(high.number - low.number));
    const float centre = static_cast<float>(high.number + low.number) * 0.5f;
    const auto inner = area.reduced(0.0f, 6.0f);
    for (const auto& note : line.notes) {
        const float up = (static_cast<float>(note.number) - centre) / span + 0.5f;
        const float y = inner.getBottom() - up * inner.getHeight();
        const float left = x(note.beat);
        const float width = juce::jmax(2.0f, x(note.beat + note.lengthBeats) - left - 1.0f);
        g.setColour(ActiveTheme::getAccentColour().withAlpha(
            0.45f + 0.55f * static_cast<float>(note.velocity) / 127.0f));
        g.fillRoundedRectangle(left, y - 2.0f, width, 4.0f, 1.0f);
    }
}
}  // namespace

/** @brief One row per change. */
class ProposalControls::Rows : public juce::Component {
  public:
    /** @brief Whether @p lines differ from the ones shown. */
    bool setLines(std::vector<ChangeLine> lines) {
        juce::String signature;
        for (const auto& line : lines) {
            signature << static_cast<int>(line.kind) << line.text << '\n'
                      << line.detail << '\n'
                      << line.before << '\n'
                      << line.after << '\n';
            for (const auto& note : line.notes)
                signature << note.beat << ' ' << note.lengthBeats << ' ' << note.number << ';';
        }
        if (signature == signature_)
            return false;
        signature_ = signature;
        lines_ = std::move(lines);
        return true;
    }

    int heightFor(int width) const {
        int height = 0;
        for (const auto& line : lines_)
            height += layoutRow(line, width).height;
        return height;
    }

    void paint(juce::Graphics& g) override {
        int y = 0;
        for (const auto& line : lines_) {
            const auto row = layoutRow(line, getWidth());
            if (g.getClipBounds().intersects(juce::Rectangle<int>(0, y, getWidth(), row.height)))
                paintRow(g, line, row, y);
            y += row.height;
            g.setColour(ActiveTheme::getColour(ActiveTheme::HAIRLINE));
            g.fillRect(0, y - 1, getWidth(), 1);
        }
    }

  private:
    struct Row {
        juce::TextLayout text, value;
        int valueWidth = 0;
        int textHeight = 0;
        int height = 0;
    };

    static Row layoutRow(const ChangeLine& line, int width) {
        const int available = width - kPad * 2 - kMarkWidth;
        Row row;
        const auto value = valueText(line);
        if (value.getText().isNotEmpty()) {
            const auto whole = layoutText(value, 10000);
            row.valueWidth =
                juce::jmin(available / 2, static_cast<int>(std::ceil(whole.getWidth())) + 2);
            row.value = layoutText(value, row.valueWidth);
        }
        juce::AttributedString text;
        text.setWordWrap(juce::AttributedString::byWord);
        appendMarkedText(text, line.text, bodyFont(), ActiveTheme::getTextColour());
        row.text = layoutText(text, available - (row.valueWidth > 0 ? row.valueWidth + 10 : 0));
        row.textHeight = juce::jmax(heightOf(row.text), heightOf(row.value));
        row.height = kRowPad * 2 + row.textHeight + 1;
        if (!line.notes.empty())
            row.height += kNotesHeight + kRowPad;
        return row;
    }

    void paintRow(juce::Graphics& g, const ChangeLine& line, const Row& row, int y) const {
        auto area = juce::Rectangle<int>(0, y, getWidth(), row.height)
                        .reduced(kPad, kRowPad)
                        .withTrimmedBottom(1);
        const auto [mark, colour] = markFor(line.kind);
        g.setColour(colour);
        g.setFont(bodyFont().boldened());
        g.drawText(mark, area.removeFromLeft(kMarkWidth).withHeight(bodyFontHeight()),
                   juce::Justification::centredLeft, false);
        auto words = area.removeFromTop(row.textHeight);
        if (row.valueWidth > 0)
            row.value.draw(g, words.removeFromRight(row.valueWidth).toFloat());
        row.text.draw(g, words.toFloat());
        if (!line.notes.empty())
            paintNotes(g, area.removeFromBottom(kNotesHeight).toFloat(), line);
    }

    static int bodyFontHeight() {
        return juce::roundToInt(std::ceil(bodyFont().getHeight()));
    }

    std::vector<ChangeLine> lines_;
    juce::String signature_;
};

ProposalControls::ProposalControls() : rows_(std::make_unique<Rows>()) {
    setLookAndFeel(&DialogLookAndFeel::getInstance());

    viewport_.setViewedComponent(rows_.get(), false);
    viewport_.setScrollBarsShown(true, false);
    viewport_.setScrollBarThickness(6);
    addChildComponent(viewport_);

    apply_.setButtonText(tr("proposal.apply"));
    apply_.setTooltip(tr("proposal.tooltip.apply"));
    apply_.onClick = [] {
        if (auto* host = remote::activeHost())
            host->service().applyProposal();
    };
    addChildComponent(apply_);

    discard_.setButtonText(tr("proposal.discard"));
    discard_.setTooltip(tr("proposal.tooltip.discard"));
    discard_.onClick = [] {
        if (auto* host = remote::activeHost())
            host->service().declineProposal();
    };
    addChildComponent(discard_);
    applyColours();

    auto& board = remote::ProposalBoard::getInstance();
    if (const auto& last = board.lastOutcome())
        settledId_ = last->id;
    board.addChangeListener(this);
    refresh();
}

ProposalControls::~ProposalControls() {
    stopTimer();
    remote::ProposalBoard::getInstance().removeChangeListener(this);
    setLookAndFeel(nullptr);
}

bool ProposalControls::hasProposal() const {
    return present_;
}

void ProposalControls::applyColours() {
    const auto accent = ActiveTheme::getAccentColour();
    apply_.setColour(juce::TextButton::buttonColourId, accent);
    apply_.setColour(juce::TextButton::textColourOffId, accent.contrasting(0.85f));
    discard_.setColour(juce::TextButton::buttonColourId,
                       ActiveTheme::getColour(ActiveTheme::SURFACE));
    discard_.setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
}

void ProposalControls::lookAndFeelChanged() {
    applyColours();
    repaint();
}

void ProposalControls::changeListenerCallback(juce::ChangeBroadcaster*) {
    refresh();
    const auto& last = remote::ProposalBoard::getInstance().lastOutcome();
    if (!last || last->id == settledId_)
        return;
    settledId_ = last->id;
    if (onSettled)
        onSettled(remote::ProposalOutcome(*last));
}

void ProposalControls::timerCallback() {
    if (isShowing() && updatePreview() && onLayoutChanged)
        onLayoutChanged();
}

bool ProposalControls::updatePreview() {
    const auto& pending = remote::ProposalBoard::getInstance().pending();
    auto* host = remote::activeHost();
    if (!pending || host == nullptr)
        return false;
    auto preview = host->service().previewProposal(pending->steps);

    const int count = static_cast<int>(preview.lines.size());
    const bool own = pending->client.clientId.startsWith("agent:");
    const auto one = own ? "proposal.changes_one" : "proposal.from_one";
    const auto many = own ? "proposal.changes_many" : "proposal.from_many";
    const auto problem = preview.problem;
    // The lines stop at the problem, so their number says nothing then.
    const auto detail = own && problem.isNotEmpty()
                            ? juce::String()
                            : tr(count == 1 ? one : many)
                                  .replace(own ? "{0}" : "{1}", juce::String(count))
                                  .replace("{0}", remote::undoAuthor(pending->client));
    const bool sameProblem = std::exchange(problem_, problem) == problem;
    const bool sameDetail = std::exchange(detail_, detail) == detail;
    const bool changed = rows_->setLines(std::move(preview.lines)) || !sameProblem || !sameDetail;
    if (changed) {
        apply_.setEnabled(problem_.isEmpty());
        resized();
        repaint();
        rows_->repaint();
    }
    return changed;
}

void ProposalControls::refresh() {
    const auto& board = remote::ProposalBoard::getInstance();
    const auto& pending = board.pending();
    present_ = pending.has_value();
    if (present_) {
        title_ = pending->name;
        updatePreview();
        startTimer(1000);
    } else {
        stopTimer();
        problem_.clear();
        detail_.clear();
        rows_->setLines({});
        title_ = tr("proposal.none");
        if (const auto& last = board.lastOutcome(); last && last->status == "failed") {
            title_ = last->name;
            detail_ = tr("proposal.failed").replace("{0}", last->message);
        }
    }
    viewport_.setVisible(present_);
    apply_.setVisible(present_);
    discard_.setVisible(present_);
    resized();
    repaint();
    if (onLayoutChanged)
        onLayoutChanged();
}

int ProposalControls::titleHeight(int width) const {
    return heightOf(layoutText(plain(title_, bodyFont().boldened(), {}), width - kPad * 2));
}

int ProposalControls::headerHeight(int width) const {
    return kTitlePad * 2 + titleHeight(width) + kDetailHeight;
}

int ProposalControls::problemHeight(int width) const {
    if (problem_.isEmpty())
        return 0;
    const auto text = tr("proposal.stale").replace("{0}", problem_);
    return heightOf(layoutText(plain(text, smallFont(), {}), width - kPad * 2)) + kRowPad * 2;
}

int ProposalControls::getIdealHeight(int width) const {
    if (!present_)
        return kIdleHeight;
    return headerHeight(width) + juce::jmin(kMaxListHeight, rows_->heightFor(width)) +
           problemHeight(width) + kFooterHeight;
}

void ProposalControls::paint(juce::Graphics& g) {
    const auto dim = ActiveTheme::getSecondaryTextColour();
    if (!present_) {
        auto area = getLocalBounds();
        g.setFont(smallFont());
        g.setColour(detail_.isEmpty() ? ActiveTheme::getColour(ActiveTheme::TEXT_DIM)
                                      : ActiveTheme::getTextColour());
        g.drawText(title_, area.removeFromTop(kIdleHeight / 2), juce::Justification::centredLeft,
                   true);
        g.setColour(dim);
        g.drawText(detail_, area, juce::Justification::centredLeft, true);
        return;
    }

    const auto box = getLocalBounds().toFloat().reduced(0.5f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
    g.fillRoundedRectangle(box, 6.0f);
    g.setColour(ActiveTheme::getAccentColour().withAlpha(0.45f));
    g.drawRoundedRectangle(box, 6.0f, 1.0f);

    auto header = getLocalBounds().removeFromTop(headerHeight(getWidth()));
    g.setColour(ActiveTheme::getColour(ActiveTheme::HAIRLINE));
    g.fillRect(1, header.getBottom() - 1, getWidth() - 2, 1);
    header = header.reduced(kPad, kTitlePad);
    layoutText(plain(title_, bodyFont().boldened(), ActiveTheme::getTextColour()),
               header.getWidth())
        .draw(g, header.toFloat());
    g.setFont(smallFont());
    g.setColour(dim);
    g.drawText(detail_, header.removeFromBottom(kDetailHeight), juce::Justification::bottomLeft,
               true);

    auto footer = getLocalBounds().removeFromBottom(kFooterHeight).reduced(kPad, 10);
    g.drawText(tr("proposal.undo_step"), footer.withTrimmedLeft(kButtonWidth * 2 + 16),
               juce::Justification::centredRight, true);

    if (problem_.isNotEmpty()) {
        const auto area = getLocalBounds()
                              .withTrimmedBottom(kFooterHeight)
                              .removeFromBottom(problemHeight(getWidth()))
                              .reduced(kPad, kRowPad);
        layoutText(plain(tr("proposal.stale").replace("{0}", problem_), smallFont(),
                         ActiveTheme::getColour(ActiveTheme::STATUS_WARNING)),
                   area.getWidth())
            .draw(g, area.toFloat());
    }
}

void ProposalControls::resized() {
    if (!present_ || getWidth() <= 0)
        return;
    auto area = getLocalBounds();
    area.removeFromTop(headerHeight(getWidth()));
    auto footer = area.removeFromBottom(kFooterHeight).reduced(kPad, 10);
    apply_.setBounds(footer.removeFromLeft(kButtonWidth));
    footer.removeFromLeft(8);
    discard_.setBounds(footer.removeFromLeft(kButtonWidth));
    area.removeFromBottom(problemHeight(getWidth()));
    viewport_.setBounds(area.reduced(1, 0));
    const int width = viewport_.getMaximumVisibleWidth();
    rows_->setSize(width, rows_->heightFor(width));
}

}  // namespace magda::daw::ui
