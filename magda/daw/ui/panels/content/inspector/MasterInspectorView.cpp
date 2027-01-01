// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MasterInspectorView.hpp"

#include <algorithm>
#include <cmath>

#include "../../../components/common/MasterSpeakerButton.hpp"
#include "../../../components/mixer/LevelMeterScale.hpp"
#include "../../../components/mixer/RoutingSyncHelper.hpp"
#include "../../../themes/ActiveTheme.hpp"
#include "../../../themes/FontManager.hpp"
#include "audio/TrackMeters.hpp"
#include "audio/io/AudioIOControl.hpp"
#include "core/RackInfo.hpp"
#include "core/StringTable.hpp"
#include "core/TrackManager.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/UndoManager.hpp"
#include "engine/AudioEngine.hpp"

namespace magda::daw::ui {

namespace {

constexpr int kPad = 12;
constexpr int kCaption = 18;
constexpr int kField = 28;
constexpr int kRowGap = 10;
constexpr int kContributorRow = 26;
constexpr int kMaxContributors = 5;

void caption(juce::Label& label, const juce::String& text) {
    label.setText(text, juce::dontSendNotification);
    label.setFont(FontManager::getInstance().getUIFont(12.0f));
    label.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
    label.setBorderSize({});
    label.setInterceptsMouseClicks(false, false);
}

juce::String formatTruePeak(float gain) {
    if (magda::level_meter_scale::gainToDb(gain) <= magda::level_meter_scale::minDb + 0.05f)
        return juce::String::fromUTF8("\xe2\x80\x93inf");
    return magda::level_meter_scale::peakText(gain) + " dBTP";
}

}  // namespace

MasterInspectorView::MasterInspectorView() {
    setOpaque(true);

    nameLabel_.setText("Master", juce::dontSendNotification);
    nameLabel_.setFont(FontManager::getInstance().getUIFontMedium(16.0f));
    nameLabel_.setBorderSize({});
    addAndMakeVisible(nameLabel_);

    summaryLabel_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    summaryLabel_.setBorderSize({});
    addAndMakeVisible(summaryLabel_);

    muteButton_ = magda::makeMasterSpeakerButton();
    muteButton_->setIconPadding(5.0f);
    muteButton_->setTooltip("Mute master");
    muteButton_->onClick = [this]() {
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetMasterMuteCommand>(muteButton_->getToggleState()));
    };
    addAndMakeVisible(*muteButton_);

    correctionButton_.setIconPadding(4.5f);
    addAndMakeVisible(correctionButton_);

    for (auto* header : {&outputHeader_, &routingHeader_, &fxHeader_, &latencyHeader_}) {
        header->onCollapsedChanged = [this]() { resized(); };
        addAndMakeVisible(*header);
    }

    // The device pair the master plays to (#3424).
    routingHeader_.setText(tr("inspector.routing"));
    addAndMakeVisible(audioColumnLabel_);
    deviceOutput_ =
        std::make_unique<magda::RoutingSelector>(magda::RoutingSelector::Type::AudioOut);
    deviceOutput_->setFieldStyle(true);
    deviceOutput_->setTooltip(tr("tracks.master_output.tooltip"));
    deviceOutput_->onSelectionChanged = [this](int selectedId) {
        // Copied: the change notification repopulates the map.
        const auto it = outputChannelMapping_.find(selectedId);
        if (it != outputChannelMapping_.end())
            magda::TrackManager::getInstance().setTrackAudioOutput(magda::MASTER_TRACK_ID,
                                                                   juce::String(it->second));
    };
    addAndMakeVisible(*deviceOutput_);

    caption(volumeCaption_, "Volume");
    addAndMakeVisible(volumeCaption_);
    volume_ =
        std::make_unique<magda::DraggableValueLabel>(magda::DraggableValueLabel::Format::Decibels);
    volume_->setRange(-60.0, 6.0, 0.0);
    volume_->setFillProportionMapper(magda::level_meter_scale::dbFillProportion);
    volume_->onValueChange = [this]() {
        const double db = volume_->getValue();
        const float gain = db <= -60.0 ? 0.0f : std::pow(10.0f, static_cast<float>(db) / 20.0f);
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetMasterVolumeCommand>(gain));
    };
    volume_->setTooltip(tr("tracks.master_volume.tooltip"));
    addAndMakeVisible(*volume_);

    meter_.setOrientation(magda::LevelMeter::Orientation::Horizontal);
    meter_.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(meter_);

    peakLabel_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    peakLabel_.setJustificationType(juce::Justification::centred);
    peakLabel_.setBorderSize({});
    peakLabel_.setTooltip("True peak hold; click to reset");
    peakLabel_.addMouseListener(this, false);
    addAndMakeVisible(peakLabel_);

    fxHeader_.setText(tr("inspector.fx"));
    noFxLabel_.setText(tr("inspector.no_fx"), juce::dontSendNotification);
    noFxLabel_.setFont(FontManager::getInstance().getUIFont(12.0f));
    noFxLabel_.setBorderSize({});
    addChildComponent(noFxLabel_);
    fxViewport_.setViewedComponent(&fxList_, false);
    fxViewport_.setScrollBarsShown(true, false);
    fxViewport_.setScrollBarThickness(6);
    addChildComponent(fxViewport_);
    fxList_.onHeightChanged = [this]() { resized(); };

    modulation_.onPreferredHeightChanged = [this] { resized(); };
    addChildComponent(modulation_);

    applyColours();
}

void MasterInspectorView::applyColours() {
    nameLabel_.setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    summaryLabel_.setColour(juce::Label::textColourId,
                            ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    peakLabel_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
    for (auto* label : {&volumeCaption_, &noFxLabel_})
        label->setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
}

void MasterInspectorView::lookAndFeelChanged() {
    applyColours();
    repaint();
}

void MasterInspectorView::mouseUp(const juce::MouseEvent& e) {
    if (e.eventComponent == &peakLabel_) {
        meter_.resetPeak();
        truePeak_ = 0.0f;
        timerCallback();
    }
}

MasterInspectorView::~MasterInspectorView() {
    stopTimer();
    peakLabel_.removeMouseListener(this);
}

void MasterInspectorView::refresh() {
    auto& tm = magda::TrackManager::getInstance();
    const auto& master = tm.getMasterChannel();

    const float db = master.volume <= 0.0f ? -60.0f : 20.0f * std::log10(master.volume);
    volume_->setValue(db, juce::dontSendNotification);
    muteButton_->setToggleState(master.muted, juce::dontSendNotification);

    if (const auto* track = tm.getTrack(magda::MASTER_TRACK_ID)) {
        fxList_.sync(*track, audioEngine_);
        magda::RoutingSyncHelper::syncSelectorsFromTrack(
            *track, nullptr, nullptr, deviceOutput_.get(), nullptr,
            audioEngine_ != nullptr ? audioEngine_->getAudioIO() : nullptr, magda::MASTER_TRACK_ID,
            outputTrackMapping_, midiOutputTrackMapping_, nullptr, nullptr, nullptr,
            &outputChannelMapping_);
    }
    const auto dot = juce::String::fromUTF8(" \xc2\xb7 ");
    summaryLabel_.setText("Master" + dot + "stereo", juce::dontSendNotification);

    refreshLatency();
    resized();
    repaint();
}

void MasterInspectorView::refreshLatency() {
    auto& tm = magda::TrackManager::getInstance();
    totalMs_ = tm.getTrackLatencySeconds(magda::MASTER_TRACK_ID) * 1000.0;

    sampleRate_ = 0.0;
    if (audioEngine_ != nullptr)
        if (auto* io = audioEngine_->getAudioIO())
            sampleRate_ = io->status().sampleRate;
    totalSamples_ = juce::roundToInt(totalMs_ * 0.001 * sampleRate_);

    contributors_.clear();
    if (const auto* track = tm.getTrack(magda::MASTER_TRACK_ID)) {
        for (const auto& element : track->chain.fxChainElements) {
            if (!magda::isDevice(element))
                continue;
            const auto& device = magda::getDevice(element);
            const double ms = tm.getDeviceLatencySeconds(magda::ChainNodePath::topLevelDevice(
                                  magda::MASTER_TRACK_ID, device.id)) *
                              1000.0;
            if (ms > 0.0)
                contributors_.push_back({device.name, ms});
        }
    }
    std::ranges::sort(contributors_, [](const auto& a, const auto& b) { return a.ms > b.ms; });
    if (contributors_.size() > kMaxContributors)
        contributors_.resize(kMaxContributors);

    latencyHeader_.setCaption(contributors_.empty() ? juce::String() : "master chain");
}

void MasterInspectorView::visibilityChanged() {
    if (isVisible())
        startTimerHz(30);
    else
        stopTimer();
}

void MasterInspectorView::timerCallback() {
    if (audioEngine_ == nullptr || !isShowing())
        return;
    auto& meters = audioEngine_->meters();
    if (const auto take = magda::LevelMeter::currentTake(); take != take_) {
        take_ = take;
        truePeak_ = 0.0f;
    }
    if (magda::MasterLevels reading; meters.master.read(masterCursor_, reading)) {
        meter_.setLevels(reading.levels);
        truePeak_ = std::max(truePeak_, reading.truePeak);
    }
    const auto peak = formatTruePeak(truePeak_);
    if (peakLabel_.getText() != "peak " + peak)
        peakLabel_.setText("peak " + peak, juce::dontSendNotification);
}

void MasterInspectorView::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));

    // Neutral swatch: the master has no track colour.
    const auto swatch = juce::Rectangle<float>(static_cast<float>(headerArea_.getX()),
                                               static_cast<float>(headerArea_.getY() + 2), 4.0f,
                                               static_cast<float>(headerArea_.getHeight() - 4));
    g.setColour(ActiveTheme::getTextColour().withAlpha(0.85f));
    g.fillRoundedRectangle(swatch, 2.0f);

    g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
    for (const int y : separatorYs_)
        g.drawHorizontalLine(y, 0.0f, static_cast<float>(getWidth()));

    const auto dim = ActiveTheme::getColour(ActiveTheme::TEXT_DIM);
    const auto mono = FontManager::getInstance().getMonoFont(11.0f);

    if (!meterScaleArea_.isEmpty()) {
        g.setFont(mono);
        g.setColour(dim);
        g.drawText(juce::String::fromUTF8("\xe2\x80\x93inf"), meterScaleArea_,
                   juce::Justification::centredLeft, false);
        g.drawText("+6", meterScaleArea_, juce::Justification::centredRight, false);
    }

    if (!latencyTotalArea_.isEmpty()) {
        auto row = latencyTotalArea_;
        juce::AttributedString total;
        total.append(juce::String(totalMs_, 1), FontManager::getInstance().getMonoFont(24.0f),
                     ActiveTheme::getTextColour());
        total.append(" ms total", FontManager::getInstance().getMonoFont(12.0f), dim);
        total.setJustification(juce::Justification::bottomLeft);
        total.draw(g, row.toFloat());

        if (sampleRate_ > 0.0) {
            const auto widthOf = [](const juce::AttributedString& text) {
                juce::TextLayout layout;
                layout.createLayout(text, 10000.0f);
                return layout.getWidth();
            };
            const auto khz = sampleRate_ / 1000.0;
            const auto rate = std::abs(khz - std::round(khz)) < 0.05
                                  ? juce::String(juce::roundToInt(khz))
                                  : juce::String(khz, 1);
            // The rate, then the whole sample count, give way on a narrow inspector (#3117).
            const float room = static_cast<float>(row.getWidth()) - widthOf(total) - 8.0f;
            for (const auto& suffix : {" smp @ " + rate + "k", juce::String(" smp")}) {
                juce::AttributedString samples;
                samples.append(juce::String(totalSamples_),
                               FontManager::getInstance().getMonoFont(15.0f),
                               ActiveTheme::getSecondaryTextColour());
                samples.append(suffix, mono, dim);
                if (widthOf(samples) > room)
                    continue;
                samples.setJustification(juce::Justification::bottomRight);
                samples.draw(g, row.toFloat().withTrimmedBottom(2.0f));
                break;
            }
        }
    }

    if (!contributorsArea_.isEmpty()) {
        const auto box = contributorsArea_.toFloat();
        g.setColour(ActiveTheme::getBorderColour());
        g.drawRoundedRectangle(box.reduced(0.5f), 5.0f, 1.0f);

        if (contributors_.empty()) {
            g.setFont(FontManager::getInstance().getUIFont(12.0f));
            g.setColour(dim);
            g.drawFittedText("No plugin latency on the master chain",
                             contributorsArea_.reduced(8, 0), juce::Justification::centred, 2,
                             1.0f);
            return;
        }

        const double maxMs = contributors_.front().ms;
        auto rows = contributorsArea_;
        for (size_t i = 0; i < contributors_.size(); ++i) {
            auto row = rows.removeFromTop(kContributorRow);
            if (i > 0) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR).withAlpha(0.6f));
                g.drawHorizontalLine(row.getY(), box.getX() + 1.0f, box.getRight() - 1.0f);
            }
            row.reduce(10, 0);
            const auto& c = contributors_[i];
            // A fifth of the row, so the device name keeps room on a narrow inspector (#3117).
            const int barWidth = juce::jmin(110, row.getWidth() / 5);
            auto bar = row.removeFromRight(barWidth).withSizeKeepingCentre(barWidth, 4);
            g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
            g.fillRoundedRectangle(bar.toFloat(), 2.0f);
            g.setColour(i == 0 ? ActiveTheme::getColour(ActiveTheme::STATUS_WARNING)
                               : ActiveTheme::getSecondaryTextColour());
            g.fillRoundedRectangle(
                bar.toFloat().withWidth(static_cast<float>(bar.getWidth() * (c.ms / maxMs))), 2.0f);
            row.removeFromRight(10);
            g.setFont(mono);
            g.setColour(ActiveTheme::getTextColour());
            g.drawText(juce::String(c.ms, 1) + " ms", row.removeFromRight(56),
                       juce::Justification::centredRight, false);
            g.setFont(FontManager::getInstance().getUIFont(12.5f));
            g.drawText(c.name, row, juce::Justification::centredLeft, true);
        }
    }
}

void MasterInspectorView::paintOverChildren(juce::Graphics& g) {
    // 0 dB mark on the volume field.
    if (volume_->isVisible()) {
        const auto field = volume_->getBounds();
        const auto x =
            field.getX() +
            juce::roundToInt(field.getWidth() * magda::level_meter_scale::dbFillProportion(0.0));
        g.setColour(ActiveTheme::getTextColour().withAlpha(0.6f));
        g.drawVerticalLine(x, static_cast<float>(field.getY() + 3),
                           static_cast<float>(field.getBottom() - 3));
    }
}

void MasterInspectorView::resized() {
    // Measured without a height limit and the FX list at its least; taller scrolls the panel.
    const int preferred = layoutSections(1 << 20, true);
    layoutSections(getHeight(), false);
    if (preferred != preferredHeight_) {
        preferredHeight_ = preferred;
        if (onPreferredHeightChanged)
            onPreferredHeightChanged();
    }
}

int MasterInspectorView::layoutSections(int areaHeight, bool fxAtLeast) {
    using magda::inspector_sections::isShown;
    using magda::inspector_sections::Section;
    separatorYs_.clear();
    meterScaleArea_ = latencyTotalArea_ = contributorsArea_ = {};
    auto bounds = juce::Rectangle<int>(getWidth(), areaHeight);

    // Header: swatch, name and summary, monitor correction, mute.
    auto header = bounds.removeFromTop(64).reduced(kPad, 12);
    headerArea_ = header;
    // 22px, as the track inspector's master glyph; the gap keeps the summary off it.
    muteButton_->setBounds(header.removeFromRight(22).withSizeKeepingCentre(22, 22));
    header.removeFromRight(4);
    correctionButton_.setBounds(header.removeFromRight(22).withSizeKeepingCentre(22, 22));
    header.removeFromRight(8);
    header.removeFromLeft(14);
    nameLabel_.setBounds(header.removeFromTop(22));
    summaryLabel_.setBounds(header);

    auto output = bounds.reduced(kPad, 0);
    // A rule and the header of a section the user shows; true when it is open.
    const auto beginSection = [&](CollapsibleSectionHeader& sectionHeader, Section section) {
        const bool shown = isShown(section);
        sectionHeader.setVisible(shown);
        if (!shown)
            return false;
        separatorYs_.push_back(output.getY());
        output.removeFromTop(6);
        sectionHeader.setBounds(output.removeFromTop(CollapsibleSectionHeader::kHeight));
        return !sectionHeader.isCollapsed();
    };

    // Output.
    const bool outputOpen = beginSection(outputHeader_, Section::MasterOutput);
    for (juce::Component* c : std::initializer_list<juce::Component*>{
             &volumeCaption_, volume_.get(), &meter_, &peakLabel_})
        c->setVisible(outputOpen);
    if (outputOpen) {
        output.removeFromTop(4);
        volumeCaption_.setBounds(output.removeFromTop(kCaption));
        volume_->setBounds(output.removeFromTop(kField));
        output.removeFromTop(kRowGap);
        meter_.setBounds(output.removeFromTop(kField));
        auto scale = output.removeFromTop(20);
        meterScaleArea_ = scale;
        peakLabel_.setBounds(
            scale.withSizeKeepingCentre(juce::jmin(160, scale.getWidth() / 2), scale.getHeight()));
        output.removeFromTop(kRowGap + 4);
    } else if (outputHeader_.isVisible()) {
        output.removeFromTop(6);
    }

    // Routing: the audio column and its output row, as on the track inspector.
    const bool routingOpen = beginSection(routingHeader_, Section::MasterRouting);
    audioColumnLabel_.setVisible(routingOpen);
    deviceOutput_->setVisible(routingOpen);
    if (routingOpen) {
        output.removeFromTop(4);
        audioColumnLabel_.setBounds(output.removeFromTop(14));
        output.removeFromTop(2);
        deviceOutput_->setBounds(output.removeFromTop(22));
        output.removeFromTop(kRowGap);
    } else if (routingHeader_.isVisible()) {
        output.removeFromTop(6);
    }

    // FX: the list takes what Latency leaves, at least three rows, and scrolls past that.
    const bool fxOpen = beginSection(fxHeader_, Section::MasterFx);
    noFxLabel_.setVisible(fxOpen && fxList_.isEmpty());
    fxViewport_.setVisible(fxOpen && !fxList_.isEmpty());
    if (fxOpen) {
        output.removeFromTop(4);
        if (fxList_.isEmpty()) {
            noFxLabel_.setBounds(output.removeFromTop(kCaption));
        } else {
            const int latencyRows = juce::jmax(1, static_cast<int>(contributors_.size()));
            const int latencyBody = 6 + 34 + kRowGap + latencyRows * kContributorRow + 2;
            const int latencyHeight = !isShown(Section::MasterLatency)
                                          ? 0
                                          : 6 + CollapsibleSectionHeader::kHeight +
                                                (latencyHeader_.isCollapsed() ? 0 : latencyBody);
            const int preferred = fxList_.preferredHeight();
            const int least = std::min(preferred, 3 * (magda::MiniChainRow::kCollapsedHeight +
                                                       magda::MiniChainList::kRowGap));
            const int modulationHeight =
                modulation_.hasContent() ? 12 + modulation_.getPreferredHeight() : 0;
            const int height =
                fxAtLeast
                    ? least
                    : std::clamp(output.getHeight() - kRowGap - latencyHeight - modulationHeight,
                                 least, preferred);
            fxViewport_.setBounds(output.removeFromTop(height));
            fxList_.setSize(fxViewport_.getWidth() -
                                (height < preferred ? fxViewport_.getScrollBarThickness() + 2 : 0),
                            preferred);
        }
        output.removeFromTop(kRowGap);
    } else if (fxHeader_.isVisible()) {
        output.removeFromTop(6);
    }

    // Latency.
    if (beginSection(latencyHeader_, Section::MasterLatency)) {
        output.removeFromTop(6);
        latencyTotalArea_ = output.removeFromTop(34);
        output.removeFromTop(kRowGap);
        const int rows = juce::jmax(1, static_cast<int>(contributors_.size()));
        contributorsArea_ = output.removeFromTop(rows * kContributorRow + 2);
    }

    // The master's own mods and macros.
    modulation_.setVisible(modulation_.hasContent());
    if (modulation_.isVisible()) {
        if (latencyHeader_.isVisible())
            output.removeFromTop(6);
        separatorYs_.push_back(output.getY());
        output.removeFromTop(6);
        modulation_.setBounds(output.removeFromTop(modulation_.getPreferredHeight()));
    }
    repaint();
    return output.getY() + kPad;
}

}  // namespace magda::daw::ui
