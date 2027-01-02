// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_proposals.hpp"

#include "magda_api.hpp"
#include "remote_handlers.hpp"

namespace magda::remote {

ProposalBoard& ProposalBoard::getInstance() {
    static ProposalBoard board;
    return board;
}

std::optional<std::uint64_t> ProposalBoard::post(const juce::String& name, const juce::var& steps,
                                                 const RequestContext& client) {
    if (pending_)
        return std::nullopt;
    RequestContext identity;
    identity.clientId = client.clientId;
    identity.clientName = client.clientName;
    identity.transport = client.transport;
    identity.scopes = client.scopes;
    pending_ = Proposal{nextId_++, name, steps, std::move(identity)};
    sendChangeMessage();
    return pending_->id;
}

std::optional<std::uint64_t> ProposalBoard::postOrReplace(const juce::String& name,
                                                          const juce::var& steps,
                                                          const RequestContext& client) {
    if (pending_ && pending_->client.clientId == client.clientId)
        pending_.reset();
    return post(name, steps, client);
}

std::optional<Proposal> ProposalBoard::take() {
    auto taken = std::move(pending_);
    pending_.reset();
    if (taken)
        sendChangeMessage();
    return taken;
}

void ProposalBoard::settle(ProposalOutcome outcome) {
    lastOutcome_ = std::move(outcome);
    sendChangeMessage();
}

void ProposalBoard::clear() {
    pending_.reset();
    lastOutcome_.reset();
    sendChangeMessage();
}

namespace handlers {
namespace {

juce::var pendingJson(const ProposalBoard& board) {
    const auto& pending = board.pending();
    if (!pending)
        return {};
    auto* object = new juce::DynamicObject();
    object->setProperty("id", static_cast<juce::int64>(pending->id));
    object->setProperty("name", pending->name);
    object->setProperty("author", undoAuthor(pending->client));
    object->setProperty("steps", pending->steps.size());
    return juce::var(object);
}

juce::var outcomeJson(const ProposalBoard& board) {
    const auto& outcome = board.lastOutcome();
    if (!outcome)
        return {};
    auto* object = new juce::DynamicObject();
    object->setProperty("id", static_cast<juce::int64>(outcome->id));
    object->setProperty("name", outcome->name);
    object->setProperty("status", outcome->status);
    object->setProperty("message",
                        outcome->message.isEmpty() ? juce::var() : juce::var(outcome->message));
    return juce::var(object);
}

juce::var boardJson(const ProposalBoard& board) {
    auto* object = new juce::DynamicObject();
    object->setProperty("pending", pendingJson(board));
    object->setProperty("last", outcomeJson(board));
    return juce::var(object);
}

}  // namespace

HandlerResult proposalsPropose(MagdaApi& api, const juce::var& input,
                               const RequestContext& context) {
    juce::ignoreUnused(api);
    auto& board = ProposalBoard::getInstance();
    if (board.pending())
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "a proposal is already waiting for the user");
    if (auto error = checkBatchSteps(input["steps"], context))
        return HandlerResult::fail(std::move(*error));
    board.post(input["name"].toString(), input["steps"], context);
    return HandlerResult::ok(boardJson(board));
}

HandlerResult proposalsGet(MagdaApi&, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(boardJson(ProposalBoard::getInstance()));
}

}  // namespace handlers
}  // namespace magda::remote
