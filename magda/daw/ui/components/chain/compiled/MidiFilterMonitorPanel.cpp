// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compiled/MidiFilterMonitorPanel.hpp"

#include <BinaryData.h>

#include <array>

#include "ui/components/common/SvgButton.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
using Filter = daw::audio::MidiFilterPlugin;

constexpr int kInset = 8;
constexpr int kTitleHeight = 18;
constexpr int kColumnHeaderHeight = 16;
constexpr int kRowHeight = 14;
constexpr std::array<int, 3> kColumnWidths{110, 40, 90};  // Type, Ch, Data; Value takes the rest

juce::String noteName(int note) {
    return juce::MidiMessage::getMidiNoteName(note, true, true, 3);
}

/// Draws @p cells across @p row in the monitor's columns.
void drawCells(juce::Graphics& g, juce::Rectangle<int> row,
               const std::array<juce::String, 4>& cells) {
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const auto cell = i < kColumnWidths.size() ? row.removeFromLeft(kColumnWidths[i]) : row;
        g.drawText(cells[i], cell, juce::Justification::centredLeft, true);
    }
}
}  // namespace

MidiFilterMonitorPanel::Row MidiFilterMonitorPanel::describe(const Entry& entry) {
    if (entry.numBytes == 0)
        return {"SysEx", {}, {}, juce::String(static_cast<int>(entry.longSize)) + " bytes"};
    const int status = entry.bytes[0];
    const int data1 = entry.numBytes > 1 ? entry.bytes[1] : 0;
    const int data2 = entry.numBytes > 2 ? entry.bytes[2] : 0;
    const auto channel = juce::String((status & 0x0F) + 1);
    switch (status & 0xF0) {
        case 0x80:
            return {"Note off", channel, noteName(data1), juce::String(data2)};
        case 0x90:
            return {data2 > 0 ? "Note on" : "Note off", channel, noteName(data1),
                    juce::String(data2)};
        case 0xA0:
            return {"Aftertouch", channel, noteName(data1), juce::String(data2)};
        case 0xB0:
            return {"CC", channel, juce::String(data1), juce::String(data2)};
        case 0xC0:
            return {"Program", channel, juce::String(data1), {}};
        case 0xD0:
            return {"Pressure", channel, {}, juce::String(data1)};
        case 0xE0: {
            const int bend = ((data2 << 7) | data1) - 8192;
            return {"Pitch bend", channel, {}, (bend > 0 ? "+" : "") + juce::String(bend)};
        }
        default:
            break;
    }
    switch (status) {
        case 0xF8:
            return {"Clock", {}, {}, {}};
        case 0xFA:
            return {"Start", {}, {}, {}};
        case 0xFB:
            return {"Continue", {}, {}, {}};
        case 0xFC:
            return {"Stop", {}, {}, {}};
        case 0xF2:
            return {"Song position", {}, {}, juce::String((data2 << 7) | data1)};
        default:
            return {"System", {}, {}, juce::String::toHexString(status).toUpperCase()};
    }
}

MidiFilterMonitorPanel::MidiFilterMonitorPanel() {
    pauseButton_ = std::make_unique<magda::SvgButton>("Pause", BinaryData::pause_glyph_svg,
                                                      BinaryData::pause_glyph_svgSize);
    pauseButton_->setTooltip("Pause the monitor");
    pauseButton_->setNormalColor(ActiveTheme::TEXT_SECONDARY);
    pauseButton_->setActiveColor(ActiveTheme::DEVICE_BLUE);
    pauseButton_->onClick = [this] {
        paused_ = !paused_;
        pauseButton_->setActive(paused_);
    };
    addAndMakeVisible(*pauseButton_);

    clearButton_ = std::make_unique<magda::SvgButton>("Clear", BinaryData::delete_svg,
                                                      BinaryData::delete_svgSize);
    clearButton_->setTooltip("Clear the monitor");
    clearButton_->setNormalColor(ActiveTheme::TEXT_SECONDARY);
    clearButton_->onClick = [this] {
        rows_.clear();
        repaint();
    };
    addAndMakeVisible(*clearButton_);
}

MidiFilterMonitorPanel::~MidiFilterMonitorPanel() = default;

void MidiFilterMonitorPanel::bindDevice(std::shared_ptr<daw::audio::MagdaDevice> device) {
    auto* filter = dynamic_cast<Filter*>(device.get());
    const bool rebound = device_.lock() != device;
    device_ = device;
    if (filter == nullptr)
        return;

    std::array<Entry, Filter::kMonitorCapacity> entries{};
    const int count = filter->readMonitor(entries);
    // What waited in the queue before this panel looked, or while it was paused, is not shown.
    if (rebound || paused_ || count == 0)
        return;
    for (int i = 0; i < count; ++i)
        rows_.push_front(entries[static_cast<std::size_t>(i)]);
    while (static_cast<int>(rows_.size()) > kMaxRows)
        rows_.pop_back();
    repaint();
}

void MidiFilterMonitorPanel::resized() {
    auto title = getLocalBounds().reduced(kInset, 0).withTrimmedTop(6).removeFromTop(kTitleHeight);
    clearButton_->setBounds(title.removeFromRight(kTitleHeight).reduced(2));
    title.removeFromRight(4);
    pauseButton_->setBounds(title.removeFromRight(kTitleHeight).reduced(2));
}

void MidiFilterMonitorPanel::paint(juce::Graphics& g) {
    auto area = getLocalBounds().reduced(kInset, 0).withTrimmedTop(6);
    auto& fonts = FontManager::getInstance();

    g.setFont(fonts.getUIFont(11.0f));
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    g.drawText("Monitor", area.removeFromTop(kTitleHeight), juce::Justification::centredLeft,
               false);

    auto header = area.removeFromTop(kColumnHeaderHeight);
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    drawCells(g, header, {"Type", "Ch", "Data", "Value"});
    g.setColour(ActiveTheme::getColour(ActiveTheme::HAIRLINE));
    g.drawHorizontalLine(header.getBottom() - 1, static_cast<float>(header.getX()),
                         static_cast<float>(header.getRight()));

    area.removeFromTop(2);
    g.setFont(fonts.getMonoFont(11.0f));
    const auto text = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);
    for (const auto& entry : rows_) {
        if (area.getHeight() < kRowHeight)
            break;
        const auto row = describe(entry);
        g.setColour(entry.passed ? text : text.withAlpha(0.35f));
        drawCells(g, area.removeFromTop(kRowHeight), {row.type, row.channel, row.data, row.value});
    }
}

const CompiledPresentationSpec& getMidiFilterPresentation() {
    // The ranges and channel above, the message kinds' switches below.
    static constexpr int kKnobSlots[] = {
        Filter::kNoteLow,     Filter::kNoteHigh,     Filter::kChannel,
        Filter::kVelocityLow, Filter::kVelocityHigh, -1,
        Filter::kNotes,       Filter::kControllers,  Filter::kPitchBend,
        Filter::kPressure,    Filter::kProgram,      Filter::kOther};
    static const CompiledPresentationSpec kSpec{
        .pluginId = Filter::xmlTypeName,
        .layoutCellCount = Filter::kNumParams,
        .layoutCellsPerRow = 3,
        .createPanel = [](juce::String) -> std::unique_ptr<CompiledDevicePanel> {
            return std::make_unique<MidiFilterMonitorPanel>();
        },
        .knobSlots = kKnobSlots,
        .knobColumns = 3,
        .keepsSlotsInGrid = true,
    };
    return kSpec;
}

}  // namespace magda::daw::ui
