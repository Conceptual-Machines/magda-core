// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RemoteApiPopover.hpp"

#include <algorithm>
#include <ranges>

#include "../../api/remote_api_host.hpp"
#include "../../api/remote_audit.hpp"
#include "../../api/remote_clients.hpp"
#include "../themes/ActiveTheme.hpp"
#include "../themes/DialogLookAndFeel.hpp"
#include "../themes/FontManager.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"

namespace magda {

namespace {
constexpr int kWidth = 320;
constexpr int kPad = 12;
constexpr int kTitleHeight = 22;
constexpr int kLineHeight = 18;
constexpr int kSectionGap = 8;
constexpr int kButtonHeight = 24;
constexpr std::size_t kAuditWindow = 256;
/// Matches the MCP server's idle limit for a session.
constexpr juce::int64 kStatelessRecentMs = 300 * 1000;

juce::String transportName(const juce::String& transport) {
    return technicalText(transport == remote::TRANSPORT_MCP ? TechnicalTextToken::Mcp
                                                            : TechnicalTextToken::WebSocket);
}

/// The newest operation the connection ran, skipping its connect and disconnect lines.
juce::String lastOperation(const std::vector<remote::AuditEntry>& audit,
                           const juce::String& connectionId) {
    for (const auto& entry : std::views::reverse(audit))
        if (entry.connectionId == connectionId && !entry.operation.startsWith("connection."))
            return entry.operation;
    return {};
}
}  // namespace

std::vector<ActiveRemoteClient> activeRemoteClients(remote::RemoteApiHost& host) {
    const auto audit = host.audit().recent(kAuditWindow);
    std::vector<ActiveRemoteClient> active;
    for (const auto& connection : host.clients().connections())
        active.push_back(
            {connection.name, connection.transport, lastOperation(audit, connection.connectionId)});

    const auto since = juce::Time::currentTimeMillis() - kStatelessRecentMs;
    for (const auto& entry : std::views::reverse(audit)) {
        if (entry.connectionId != remote::MCP_STATELESS_CONNECTION || entry.timestampMs < since)
            continue;
        const bool listed = std::ranges::any_of(active, [&](const ActiveRemoteClient& client) {
            return client.name == entry.client && client.transport == entry.transport;
        });
        if (!listed)
            active.push_back({entry.client, entry.transport, entry.operation});
    }
    return active;
}

RemoteApiPopover::RemoteApiPopover() {
    setLookAndFeel(&daw::ui::DialogLookAndFeel::getInstance());
    proposal_.onLayoutChanged = [this] { layoutToFit(); };
    addAndMakeVisible(proposal_);

    settings_.setButtonText(tr("footer.remote.open_clients"));
    settings_.onClick = [this] {
        if (onOpenSettings)
            onOpenSettings();
        if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    };
    addAndMakeVisible(settings_);

    refresh();
    startTimerHz(1);
}

RemoteApiPopover::~RemoteApiPopover() {
    stopTimer();
    setLookAndFeel(nullptr);
}

void RemoteApiPopover::timerCallback() {
    refresh();
}

void RemoteApiPopover::refresh() {
    transports_.clear();
    clients_.clear();
    auto* host = remote::activeHost();
    for (const auto transport : {remote::Transport::Mcp, remote::Transport::WebSocket}) {
        const bool mcp = transport == remote::Transport::Mcp;
        const bool running = host != nullptr && host->isRunning(transport);
        const int port = running ? (mcp ? host->mcpPort() : host->boundPort()) : 0;
        transports_.push_back(
            {technicalText(mcp ? TechnicalTextToken::Mcp : TechnicalTextToken::WebSocket),
             running ? "127.0.0.1:" + juce::String(port) : tr("footer.remote.off"), running});
    }
    if (host != nullptr)
        for (const auto& client : activeRemoteClients(*host))
            clients_.push_back({client.name + "  (" + transportName(client.transport) + ")",
                                client.lastOperation, true});
    layoutToFit();
    repaint();
}

void RemoteApiPopover::layoutToFit() {
    const auto rows =
        static_cast<int>(transports_.size() + juce::jmax<std::size_t>(1, clients_.size()));
    const int height = kPad + kTitleHeight + rows * kLineHeight + kTitleHeight + kSectionGap * 3 +
                       proposal_.getIdealHeight(kWidth - kPad * 2) + kButtonHeight + kPad;
    if (getWidth() != kWidth || getHeight() != height)
        setSize(kWidth, height);
    else
        resized();
}

void RemoteApiPopover::paint(juce::Graphics& g) {
    auto area = getLocalBounds().reduced(kPad);
    const auto& fonts = FontManager::getInstance();

    const auto drawLines = [&](const std::vector<Line>& lines) {
        g.setFont(fonts.getUIFont(12.0f));
        for (const auto& line : lines) {
            auto row = area.removeFromTop(kLineHeight);
            auto dot = row.removeFromLeft(10).toFloat().withSizeKeepingCentre(6.0f, 6.0f);
            g.setColour(line.live ? ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE)
                                  : ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.fillEllipse(dot);
            g.setColour(ActiveTheme::getTextColour());
            g.drawText(line.left, row.withTrimmedRight(row.getWidth() / 2),
                       juce::Justification::centredLeft, true);
            g.setColour(ActiveTheme::getSecondaryTextColour());
            g.drawText(line.right, row.withTrimmedLeft(row.getWidth() / 2),
                       juce::Justification::centredRight, true);
        }
    };

    g.setFont(fonts.getUIFontMedium(13.0f));
    g.setColour(ActiveTheme::getTextColour());
    g.drawText(tr("footer.remote.title"), area.removeFromTop(kTitleHeight),
               juce::Justification::centredLeft, false);
    drawLines(transports_);

    area.removeFromTop(kSectionGap);
    g.setFont(fonts.getUIFontMedium(12.0f));
    g.setColour(ActiveTheme::getSecondaryTextColour());
    g.drawText(tr("footer.remote.clients"), area.removeFromTop(kTitleHeight),
               juce::Justification::centredLeft, false);
    if (clients_.empty()) {
        g.setFont(fonts.getUIFont(12.0f));
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        g.drawText(tr("footer.remote.no_clients"), area.removeFromTop(kLineHeight),
                   juce::Justification::centredLeft, true);
    } else {
        drawLines(clients_);
    }

    area.removeFromTop(kSectionGap);
    g.setColour(ActiveTheme::getColour(ActiveTheme::HAIRLINE));
    g.drawHorizontalLine(area.getY(), static_cast<float>(area.getX()),
                         static_cast<float>(area.getRight()));
}

void RemoteApiPopover::resized() {
    auto area = getLocalBounds().reduced(kPad);
    settings_.setBounds(area.removeFromBottom(kButtonHeight)
                            .removeFromRight(settings_.getBestWidthForHeight(kButtonHeight) + 16));
    area.removeFromBottom(kSectionGap);
    proposal_.setBounds(area.removeFromBottom(proposal_.getIdealHeight(kWidth - kPad * 2)));
}

}  // namespace magda
