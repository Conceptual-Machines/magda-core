// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/MonitorCorrectionUI.hpp"

#include <algorithm>
#include <cmath>

#include "BinaryData.h"
#include "core/StringTable.hpp"
#include "custom_ui/SamplerTiles.hpp"
#include "ui/components/common/InternalFileDrag.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/themes/SmallButtonLookAndFeel.hpp"

namespace magda::daw::ui {

namespace monitor = magda::daw::audio::monitor;
using monitor::ImportProblem;
using monitor::ImportTarget;

namespace {

constexpr int kPanelGap = 8;
constexpr int kPanelPadX = 12;
constexpr int kPanelPadY = 8;
constexpr int kTitleH = 18;
constexpr int kRowH = 28;
constexpr int kRowGap = 6;
constexpr int kButtonH = 24;
constexpr int kSpeakersW = 270;
constexpr int kResponseW = 300;
constexpr int kCurvePoints = 256;
constexpr float kCurveRangeDb = 24.0f;
constexpr float kFrequencyLabelH = 12.0f;
constexpr const char* kFilePatterns = "*.wav;*.wave;*.txt;*.req";

constexpr ColourRole kSpeakerColours[] = {ActiveTheme::DEVICE_BLUE, ActiveTheme::DEVICE_AMBER};

juce::Colour colour(ColourRole role) {
    return ActiveTheme::getColour(role);
}

void paintPanel(juce::Graphics& g, juce::Rectangle<int> panel) {
    g.setColour(colour(ActiveTheme::DEVICE_PANEL));
    g.fillRoundedRectangle(panel.toFloat(), 6.0f);
    g.setColour(colour(ActiveTheme::DEVICE_LINE));
    g.drawRoundedRectangle(panel.toFloat().reduced(0.5f), 6.0f, 1.0f);
}

/// Names the graph's frequencies, 20 Hz to 20 kHz across @p row.
void paintFrequencyLabels(juce::Graphics& g, juce::Rectangle<float> row) {
    constexpr float kLabelW = 28.0f;
    for (const int hz : {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000}) {
        const float x = row.getX() + (row.getWidth() * std::log10(hz / 20.0f) / 3.0f);
        const auto label = juce::Rectangle<float>(kLabelW, row.getHeight())
                               .withCentre({x, row.getCentreY()})
                               .constrainedWithin(row);
        const auto justification = hz == 20      ? juce::Justification::centredLeft
                                   : hz == 20000 ? juce::Justification::centredRight
                                                 : juce::Justification::centred;
        g.drawText(hz < 1000 ? juce::String(hz) : juce::String(hz / 1000) + "k", label,
                   justification, false);
    }
}

void paintTitle(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& title,
                const juce::String& detail) {
    const auto font = FontManager::getInstance().getUIFontBold(10.5f);
    g.setColour(colour(ActiveTheme::DEVICE_VALUE_TEXT));
    g.setFont(font);
    g.drawText(title, area, juce::Justification::topLeft, true);
    g.setColour(colour(ActiveTheme::DEVICE_DIM));
    g.setFont(FontManager::getInstance().getUIFont(9.5f));
    const int titleWidth = juce::GlyphArrangement::getStringWidthInt(font, title) + 12;
    g.drawText(detail, area.withTrimmedLeft(titleWidth), juce::Justification::topRight, true);
}

const std::vector<float>& curveFrequencies() {
    static const std::vector<float> frequencies = [] {
        std::vector<float> values;
        for (int i = 0; i < kCurvePoints; ++i)
            values.push_back(20.0f * std::pow(1000.0f, static_cast<float>(i) / (kCurvePoints - 1)));
        return values;
    }();
    return frequencies;
}

/// "Device name, 1-2", with channels counted from one.
juce::String outputText(const monitor::MonitorOutput& output) {
    if (!output.isValid())
        return tr("monitor_correction.no_output");
    juce::StringArray channels;
    for (const int channel : output.channels)
        channels.add(juce::String(channel + 1));
    return output.device + "  " + channels.joinIntoString("-");
}

const char* messageKey(ImportProblem problem) {
    switch (problem) {
        case ImportProblem::Unreadable:
            return "monitor_correction.error.unreadable";
        case ImportProblem::NoFilters:
            return "monitor_correction.error.no_filters";
        case ImportProblem::UnsupportedFilter:
            return "monitor_correction.error.unsupported_filter";
        case ImportProblem::IncompleteFilter:
            return "monitor_correction.error.incomplete_filter";
        case ImportProblem::TooManyChannels:
            return "monitor_correction.error.too_many_channels";
        case ImportProblem::StereoForOneSpeaker:
            return "monitor_correction.error.stereo_for_one";
        case ImportProblem::TooLong:
            return "monitor_correction.error.too_long";
        case ImportProblem::Silent:
            return "monitor_correction.error.silent";
        case ImportProblem::InvalidSamples:
            return "monitor_correction.error.invalid_samples";
        case ImportProblem::NoOutput:
            return "monitor_correction.error.no_output";
        case ImportProblem::NotSaved:
            return "monitor_correction.error.not_saved";
    }
    return "monitor_correction.error.unreadable";
}

const char* speakerKey(std::size_t speaker) {
    return speaker == 0 ? "monitor_correction.left" : "monitor_correction.right";
}

ImportTarget targetFor(std::size_t speaker) {
    return speaker == 0 ? ImportTarget::Left : ImportTarget::Right;
}

}  // namespace

MonitorCorrectionUI::MonitorCorrectionUI(monitor::CorrectionProfiles& profiles)
    : profiles_(profiles) {
    for (std::size_t speaker = 0; speaker < rows_.size(); ++speaker) {
        auto& remove = rows_[speaker].remove;
        remove = std::make_unique<magda::SvgButton>("Remove", BinaryData::close_svg,
                                                    BinaryData::close_svgSize);
        remove->setTooltip(tr("monitor_correction.remove.tooltip"));
        remove->onClick = [this, speaker] { removeSpeaker(speaker); };
        addChildComponent(*remove);
    }
    loadBoth_.setButtonText(trEllipsis("monitor_correction.load_both"));
    loadBoth_.setTooltip(tr("monitor_correction.load_both.tooltip"));
    loadBoth_.onClick = [this] { chooseFile(ImportTarget::Both); };
    loadBoth_.setLookAndFeel(&SmallButtonLookAndFeel::getInstance());
    addAndMakeVisible(loadBoth_);

    profiles_.addListener(this);
    monitorCorrectionChanged();
}

MonitorCorrectionUI::~MonitorCorrectionUI() {
    profiles_.removeListener(this);
}

int MonitorCorrectionUI::preferredWidth() const {
    return sampler_tiles::kSlotFrame + (3 * kPanelGap) + kSpeakersW + kResponseW;
}

void MonitorCorrectionUI::monitorCorrectionChanged() {
    error_.clear();
    const auto correction = profiles_.current();
    for (std::size_t speaker = 0; speaker < rows_.size(); ++speaker) {
        const bool corrected = correction && !correction->speakers[speaker].isEmpty();
        rows_[speaker].responseDb =
            corrected ? monitor::responseDb(correction->speakers[speaker], curveFrequencies())
                      : std::vector<float>{};
        rows_[speaker].remove->setVisible(corrected);
    }
    loadBoth_.setEnabled(profiles_.currentOutput().isValid());
    repaint();
}

void MonitorCorrectionUI::load(const juce::File& file, ImportTarget target) {
    const auto problem = profiles_.import(file, target);
    error_ = problem ? tr(messageKey(problem->problem))
                           .replace("{0}", file.getFileName())
                           .replace("{1}", problem->detail)
                     : juce::String();
    repaint();
}

void MonitorCorrectionUI::removeSpeaker(std::size_t speaker) {
    if (const auto correction = profiles_.current()) {
        auto changed = *correction;
        changed.speakers[speaker] = {};
        if (const auto problem = profiles_.setCorrection(changed)) {
            error_ = tr(messageKey(problem->problem)).replace("{1}", problem->detail);
            repaint();
        }
    }
}

void MonitorCorrectionUI::chooseFile(ImportTarget target) {
    if (!profiles_.currentOutput().isValid())
        return;
    // Owned here, so closing the panel closes the chooser and never calls back.
    chooser_ = std::make_unique<juce::FileChooser>(tr("monitor_correction.choose_title"),
                                                   juce::File(), kFilePatterns);
    chooser_->launchAsync(juce::FileBrowserComponent::openMode |
                              juce::FileBrowserComponent::canSelectFiles,
                          [this, target](const juce::FileChooser& chooser) {
                              if (const auto file = chooser.getResult(); file.existsAsFile())
                                  load(file, target);
                          });
}

void MonitorCorrectionUI::resized() {
    auto area = getLocalBounds().reduced(kPanelGap, 0);
    speakersPanel_ = area.removeFromLeft(kSpeakersW);
    area.removeFromLeft(kPanelGap);
    responsePanel_ = area;

    auto speakers = speakersPanel_.reduced(kPanelPadX, kPanelPadY);
    speakersTitle_ = speakers.removeFromTop(kTitleH);
    for (auto& row : rows_) {
        row.tile = speakers.removeFromTop(kRowH);
        row.remove->setBounds(row.tile.reduced(6).removeFromRight(kRowH - 12));
        speakers.removeFromTop(kRowGap);
    }
    loadBoth_.setBounds(speakers.removeFromTop(kButtonH));
    speakers.removeFromTop(kRowGap);
    message_ = speakers;

    auto response = responsePanel_.reduced(kPanelPadX, kPanelPadY);
    responseTitle_ = response.removeFromTop(kTitleH);
    curveArea_ = response;
}

void MonitorCorrectionUI::paint(juce::Graphics& g) {
    paintPanel(g, speakersPanel_);
    paintPanel(g, responsePanel_);
    paintTitle(g, speakersTitle_, tr("monitor_correction.speakers"),
               outputText(profiles_.currentOutput()));
    paintTitle(g, responseTitle_, tr("monitor_correction.response"), {});

    for (std::size_t speaker = 0; speaker < rows_.size(); ++speaker)
        paintSpeaker(g, speaker);
    paintResponse(g);

    g.setColour(colour(error_.isEmpty() ? ActiveTheme::DEVICE_DIM : ActiveTheme::STATUS_ERROR));
    g.setFont(FontManager::getInstance().getUIFont(10.5f));
    g.drawFittedText(error_.isEmpty() ? tr("monitor_correction.hint") : error_, message_,
                     juce::Justification::topLeft, 4, 1.0f);
}

void MonitorCorrectionUI::paintSpeaker(juce::Graphics& g, std::size_t speaker) const {
    const auto& row = rows_[speaker];
    sampler_tiles::paint(g, row.tile, 4.0f);
    if (dropTarget_ && (*dropTarget_ == ImportTarget::Both || *dropTarget_ == targetFor(speaker))) {
        g.setColour(colour(ActiveTheme::DEVICE_BLUE));
        g.drawRoundedRectangle(row.tile.toFloat().reduced(0.75f), 4.0f, 1.5f);
    }

    auto area = row.tile.reduced(8, 0);
    const auto correction = profiles_.current();
    const bool corrected = !row.responseDb.empty() && correction != nullptr;
    g.setColour(colour(kSpeakerColours[speaker]));
    g.setFont(FontManager::getInstance().getUIFontBold(11.0f));
    g.drawText(tr(speakerKey(speaker)), area.removeFromLeft(44), juce::Justification::centredLeft);
    if (corrected)
        area.removeFromRight(kRowH - 6);
    g.setColour(colour(corrected ? ActiveTheme::DEVICE_VALUE_TEXT : ActiveTheme::DEVICE_DIM));
    g.setFont(FontManager::getInstance().getUIFont(11.0f));
    g.drawText(corrected ? correction->speakers[speaker].source
                         : trEllipsis("monitor_correction.load"),
               area, juce::Justification::centredLeft, true);
}

void MonitorCorrectionUI::paintResponse(juce::Graphics& g) const {
    if (curveArea_.isEmpty())
        return;
    const auto field = curveArea_.toFloat();
    g.setColour(colour(ActiveTheme::DEVICE_FIELD));
    g.fillRoundedRectangle(field, 4.0f);
    g.setColour(colour(ActiveTheme::DEVICE_FIELD_BORDER));
    g.drawRoundedRectangle(field.reduced(0.5f), 4.0f, 1.0f);

    auto plot = field.reduced(4.0f, 3.0f);
    const auto frequencyRow = plot.removeFromBottom(kFrequencyLabelH);
    const auto xFor = [&plot](float hz) {
        return plot.getX() + (plot.getWidth() * std::log10(hz / 20.0f) / 3.0f);
    };
    const auto yFor = [&plot](float db) {
        const float limited = juce::jlimit(-kCurveRangeDb, kCurveRangeDb, db);
        return plot.getCentreY() - (limited / kCurveRangeDb * plot.getHeight() * 0.5f);
    };

    g.setColour(colour(ActiveTheme::DEVICE_LINE).withAlpha(0.5f));
    for (const float hz : {50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f})
        g.drawVerticalLine(juce::roundToInt(xFor(hz)), plot.getY(), plot.getBottom());
    for (const float db : {-12.0f, 0.0f, 12.0f})
        g.drawHorizontalLine(juce::roundToInt(yFor(db)), plot.getX(), plot.getRight());
    g.setColour(colour(ActiveTheme::DEVICE_DIM));
    g.setFont(FontManager::getInstance().getUIFont(9.0f));
    for (const float db : {-12.0f, 12.0f})
        g.drawText((db > 0 ? "+" : "") + juce::String(juce::roundToInt(db)) + " dB",
                   juce::Rectangle<float>(plot.getX() + 2.0f, yFor(db) - 11.0f, 40.0f, 10.0f),
                   juce::Justification::centredLeft);
    paintFrequencyLabels(g, frequencyRow);

    const auto& frequencies = curveFrequencies();
    for (std::size_t speaker = 0; speaker < rows_.size(); ++speaker) {
        const auto& response = rows_[speaker].responseDb;
        if (response.empty())
            continue;
        juce::Path curve;
        for (std::size_t i = 0; i < response.size(); ++i) {
            const juce::Point<float> point(xFor(frequencies[i]), yFor(response[i]));
            i == 0 ? curve.startNewSubPath(point) : curve.lineTo(point);
        }
        g.setColour(colour(kSpeakerColours[speaker]));
        g.strokePath(curve, juce::PathStrokeType(1.5f));
    }
}

ImportTarget MonitorCorrectionUI::targetAt(juce::Point<int> position) const {
    for (std::size_t speaker = 0; speaker < rows_.size(); ++speaker)
        if (rows_[speaker].tile.contains(position))
            return targetFor(speaker);
    return ImportTarget::Both;
}

void MonitorCorrectionUI::mouseDown(const juce::MouseEvent& e) {
    if (const auto target = targetAt(e.getPosition()); target != ImportTarget::Both)
        chooseFile(target);
}

void MonitorCorrectionUI::mouseMove(const juce::MouseEvent& e) {
    setMouseCursor(targetAt(e.getPosition()) != ImportTarget::Both
                       ? juce::MouseCursor::PointingHandCursor
                       : juce::MouseCursor::NormalCursor);
}

juce::String MonitorCorrectionUI::getTooltip() {
    const auto position = getMouseXYRelative();
    if (targetAt(position) != ImportTarget::Both)
        return tr("monitor_correction.speaker.tooltip");
    if (curveArea_.contains(position))
        return tr("monitor_correction.response.tooltip");
    return {};
}

void MonitorCorrectionUI::setDropTarget(std::optional<ImportTarget> target) {
    if (target != dropTarget_) {
        dropTarget_ = target;
        repaint();
    }
}

bool MonitorCorrectionUI::isInterestedInFileDrag(const juce::StringArray& files) {
    return files.size() == 1 && profiles_.currentOutput().isValid();
}

void MonitorCorrectionUI::fileDragEnter(const juce::StringArray&, int x, int y) {
    setDropTarget(targetAt({x, y}));
}

void MonitorCorrectionUI::fileDragMove(const juce::StringArray&, int x, int y) {
    setDropTarget(targetAt({x, y}));
}

void MonitorCorrectionUI::fileDragExit(const juce::StringArray&) {
    setDropTarget(std::nullopt);
}

void MonitorCorrectionUI::filesDropped(const juce::StringArray& files, int x, int y) {
    setDropTarget(std::nullopt);
    if (!files.isEmpty())
        load(juce::File(files[0]), targetAt({x, y}));
}

bool MonitorCorrectionUI::isInterestedInDragSource(const SourceDetails& details) {
    return magda::dnd::acceptsFilesDrag(*this, details);
}

void MonitorCorrectionUI::itemDragEnter(const SourceDetails& details) {
    magda::dnd::forwardFilesDragEnter(*this, details);
}

void MonitorCorrectionUI::itemDragMove(const SourceDetails& details) {
    magda::dnd::forwardFilesDragMove(*this, details);
}

void MonitorCorrectionUI::itemDragExit(const SourceDetails& details) {
    magda::dnd::forwardFilesDragExit(*this, details);
}

void MonitorCorrectionUI::itemDropped(const SourceDetails& details) {
    magda::dnd::forwardFilesDrop(*this, details);
}

}  // namespace magda::daw::ui
