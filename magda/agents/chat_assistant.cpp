// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "chat_assistant.hpp"

#include <algorithm>
#include <chrono>
#include <expected>
#include <utility>

#include "../daw/api/remote_api.hpp"
#include "../daw/core/StringTable.hpp"
#include "agent_tool_bridge.hpp"

namespace magda::agent {
namespace {

using llm::agents::Tool;
using llm::agents::ToolError;
using llm::agents::ToolOutcome;

/// Above any id a project hands out, and inside the int32 the API's ids are.
constexpr int kFirstPlaceholder = 900'000'001;

/// What most requests need, whatever the view.
const std::vector<std::string>& commonOperations() {
    static const std::vector<std::string> operations{
        "project.get",     "tracks.list",   "clips.list",      "clips.get",
        "devices.list",    "selection.get", "transport.get",   "transport.play",
        "transport.stop",  "tracks.update", "tracks.create",   "clips.createMidi",
        "clips.transpose", "devices.add",   "devices.catalog", "clips.addMidiEvents",
    };
    return operations;
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [name, value] : fields)
        result->setProperty(name, value);
    return result;
}

ToolOutcome refusal(juce::String code, juce::String message) {
    return {.result = std::unexpected(ToolError{std::move(code), std::move(message), {}}),
            .revision = {}};
}

// ---- schemas --------------------------------------------------------------

/// Note expression lanes are a third of the MIDI schemas and nothing the chat writes.
bool dropped(const juce::String& property) {
    return property.endsWith("Expression");
}

juce::String typeOf(const juce::var& schema) {
    const auto& type = schema["type"];
    if (const auto* options = type.getArray())
        for (const auto& option : *options)
            if (option.toString() != "null")
                return option.toString();
    return type.toString();
}

juce::var mergedUnion(const juce::Array<juce::var>& options) {
    juce::Array<juce::var> objects;
    for (const auto& option : options)
        if (option["properties"].isObject())
            objects.add(option);
    if (objects.isEmpty()) {
        for (const auto& option : options)
            if (!option["const"].isInt() && typeOf(option) != "null" && typeOf(option).isNotEmpty())
                return simplifiedToolSchema(option);
        return {};
    }

    auto* properties = new juce::DynamicObject();
    const juce::var owner(properties);
    std::map<juce::String, int> requiredBy;
    juce::StringArray needs;
    for (const auto& option : objects) {
        for (const auto& [name, schema] :
             option["properties"].getDynamicObject()->getProperties()) {
            if (dropped(name.toString()))
                continue;
            const auto& fixed = schema["const"];
            if (!properties->hasProperty(name))
                properties->setProperty(name, simplifiedToolSchema(schema));
            // The field that tells the options apart lists what each one calls itself.
            if (fixed.isString())
                if (auto* names = properties->getProperty(name)["enum"].getArray())
                    names->addIfNotAlreadyThere(fixed);
        }
        juce::String kind;
        for (const auto& [name, schema] : option["properties"].getDynamicObject()->getProperties())
            if (kind.isEmpty() && schema["const"].isString())
                kind = schema["const"].toString();
        if (const auto* required = option["required"].getArray()) {
            juce::StringArray fields;
            for (const auto& name : *required) {
                ++requiredBy[name.toString()];
                if (!option["properties"][name.toString().toRawUTF8()]["const"].isString())
                    fields.add(name.toString());
            }
            if (kind.isNotEmpty() && !fields.isEmpty())
                needs.add(kind + ": " + fields.joinIntoString(", "));
        }
    }
    juce::Array<juce::var> required;
    for (const auto& [name, count] : requiredBy)
        if (count == objects.size() && !dropped(name))
            required.add(name);
    auto result = object({{"type", "object"}, {"properties", owner}});
    if (!required.isEmpty())
        result.getDynamicObject()->setProperty("required", required);
    // The fields each option needs, which one flat object cannot require.
    if (needs.size() > 1)
        result.getDynamicObject()->setProperty("description",
                                               "Needs, for " + needs.joinIntoString("; for "));
    return result;
}

// ---- device paths ---------------------------------------------------------

/// Fills the path fields a model leaves out with what a plain path holds.
juce::var withWholePaths(const juce::var& value) {
    if (const auto* items = value.getArray()) {
        juce::Array<juce::var> copy;
        for (const auto& item : *items)
            copy.add(withWholePaths(item));
        return copy;
    }
    const auto* source = value.getDynamicObject();
    if (source == nullptr)
        return value;
    auto* copy = new juce::DynamicObject();
    const juce::var owner(copy);
    static const juce::StringArray pathFields{"devicePath", "parentPath", "rackPath",
                                              "chainPath",  "ownerPath",  "gridPath"};
    for (const auto& [name, item] : source->getProperties()) {
        auto whole = withWholePaths(item);
        if (auto* path = whole.getDynamicObject();
            path != nullptr && pathFields.contains(name.toString())) {
            const auto fill = [path](const char* field, const juce::var& fallback) {
                if (!path->hasProperty(field))
                    path->setProperty(field, fallback);
            };
            fill("section", "fx");
            fill("topLevelDeviceId", juce::var());
            fill("steps", juce::Array<juce::var>());
            fill("trackLevel", path->getProperty("topLevelDeviceId").isVoid() &&
                                   path->getProperty("steps").size() == 0);
        }
        copy->setProperty(name, whole);
    }
    return owner;
}

// ---- prompt ---------------------------------------------------------------

juce::String section(const char* title, const std::string& text) {
    return text.empty() ? juce::String()
                        : "\n\n## " + juce::String(title) + "\n" + juce::String(text).trimEnd();
}

}  // namespace

juce::var simplifiedToolSchema(const juce::var& schema) {
    for (const auto* keyword : {"oneOf", "anyOf"})
        if (const auto* options = schema[keyword].getArray();
            options != nullptr && !schema["properties"].isObject())
            if (auto merged = mergedUnion(*options); merged.isObject()) {
                if (schema["description"].isString() && !merged["description"].isString())
                    merged.getDynamicObject()->setProperty("description", schema["description"]);
                return merged;
            }

    auto* result = new juce::DynamicObject();
    const juce::var owner(result);
    const auto& fixed = schema["const"];
    auto type = typeOf(schema);
    if (type.isEmpty())
        type = schema["properties"].isObject() ? "object"
               : schema["items"].isObject()    ? "array"
                                               : "string";
    result->setProperty("type", type);
    if (schema["description"].isString())
        result->setProperty("description", schema["description"]);

    if (type == "string") {
        if (fixed.isString())
            result->setProperty("enum", juce::Array<juce::var>{fixed});
        else if (const auto* names = schema["enum"].getArray()) {
            juce::Array<juce::var> kept;
            for (const auto& name : *names)
                if (name.isString())
                    kept.add(name);
            result->setProperty("enum", kept);
        }
    } else if (type == "array") {
        result->setProperty("items", simplifiedToolSchema(schema["items"]));
    } else if (type == "object") {
        auto* properties = new juce::DynamicObject();
        result->setProperty("properties", juce::var(properties));
        if (const auto* source = schema["properties"].getDynamicObject())
            for (const auto& [name, property] : source->getProperties())
                if (!dropped(name.toString()))
                    properties->setProperty(name, simplifiedToolSchema(property));
        if (const auto* required = schema["required"].getArray())
            if (!required->isEmpty())
                result->setProperty("required", schema["required"].clone());
    }
    return owner;
}

// ===========================================================================
// ChatToolset
// ===========================================================================

ChatToolset::ChatToolset(AgentSurfaceId surface, bool onlySurface) : onlySurface_(onlySurface) {
    const auto& current = agentSurface(surface);
    if (onlySurface) {
        // The reads are open to every surface; the edits are the named one's alone.
        for (const auto& name : commonOperations())
            if (const auto* operation = remote::OperationRegistry::instance().find(name);
                operation != nullptr && operation->access == remote::OperationAccess::Read)
                include({name});
        include(current.toolAllowlist);
        for (const auto& tool : tools_)
            sent_.insert(tool.definition.name);
        return;
    }

    include(commonOperations());
    for (const auto& tool : tools_)
        sent_.insert(tool.definition.name);
    for (const auto& other : registeredAgentSurfaces())
        include(other.toolAllowlist);

    juce::Array<juce::var> names;
    juce::String description = "Get more tools. Areas:";
    for (const auto& other : registeredAgentSurfaces()) {
        names.add(juce::String(other.name));
        description +=
            "\n- " + juce::String(other.name) + ": " + juce::String(other.responsibility);
    }
    const auto area = object({{"type", "string"}, {"enum", names}});
    tools_.push_back({.definition = {kLoadTools, description,
                                     object({{"type", "object"},
                                             {"properties", object({{"area", area}})},
                                             {"required", juce::Array<juce::var>{"area"}}})},
                      .access = llm::agents::ToolAccess::Read});
    sent_.insert(kLoadTools);
    load(juce::String(current.name));
}

void ChatToolset::include(const std::vector<std::string>& operations) {
    for (auto& tool : agentToolsForOperations(operations)) {
        const bool known = std::ranges::any_of(tools_, [&](const Tool& existing) {
            return existing.definition.name == tool.definition.name;
        });
        if (known)
            continue;
        tool.definition.inputSchema = simplifiedToolSchema(tool.definition.inputSchema);
        // Names the new track's id, for copies of a project that follow each other.
        if (tool.definition.name == "tracks.create")
            tool.definition.inputSchema["properties"].getDynamicObject()->removeProperty("trackId");
        tools_.push_back(std::move(tool));
    }
}

std::vector<std::string> ChatToolset::operations() const {
    std::vector<std::string> names;
    for (const auto& tool : tools_)
        if (tool.definition.name != kLoadTools)
            names.push_back(tool.definition.name.toStdString());
    return names;
}

std::vector<Tool> ChatToolset::sent() const {
    std::vector<Tool> result;
    std::ranges::copy_if(tools_, std::back_inserter(result),
                         [this](const Tool& tool) { return sent_.contains(tool.definition.name); });
    return result;
}

std::optional<std::vector<juce::String>> ChatToolset::load(const juce::String& area) {
    if (onlySurface_)
        return std::nullopt;
    const auto* surface = agentSurfaceForAlias(area.toStdString());
    if (surface == nullptr)
        return std::nullopt;
    std::vector<juce::String> names;
    for (const auto& name : surface->toolAllowlist) {
        sent_.insert(juce::String(name));
        names.emplace_back(name);
    }
    return names;
}

juce::StringArray ChatToolset::areas() const {
    juce::StringArray names;
    if (!onlySurface_)
        for (const auto& surface : registeredAgentSurfaces())
            names.add(juce::String(surface.name));
    return names;
}

// ===========================================================================
// ChatToolsModel
// ===========================================================================

llm::agents::ModelResult ChatToolsModel::generate(const llm::agents::ModelRequest& request,
                                                  const llm::CancellationToken& cancellation) {
    auto narrowed = request;
    narrowed.tools = toolset_.sent();
    return inner_.generate(narrowed, cancellation).transform([](llm::agents::ModelReply reply) {
        // Collected edits change nothing, so a batch that holds some is safe to run in order.
        reply.execution = llm::agents::ModelReply::Execution::Sequential;
        return reply;
    });
}

// ===========================================================================
// ChatEditCollector
// ===========================================================================

ChatEditCollector::ChatEditCollector(llm::agents::ToolExecutor& remote, ChatToolset& toolset,
                                     CheckSteps check)
    : remote_(remote), toolset_(toolset), check_(std::move(check)) {}

bool ChatEditCollector::runsAtOnce(const juce::String& name) {
    const auto* operation = remote::OperationRegistry::instance().find(name);
    if (operation == nullptr || operation->access == remote::OperationAccess::Read ||
        operation->requiredScope != remote::Scope::Edit)
        return true;
    static const juce::StringArray atOnce{
        "selection.set", "view.set",         "devices.openEditor",  "devices.closeEditor",
        "project.save",  "analysis.measure", "analysis.measurePass"};
    return atOnce.contains(name);
}

ToolOutcome ChatEditCollector::execute(const llm::agents::ToolCallRequest& original,
                                       const llm::CancellationToken& cancellation) {
    auto request = original;
    request.call.arguments = withWholePaths(original.call.arguments);
    if (request.call.name == ChatToolset::kLoadTools)
        return loadTools(request.call.arguments);
    if (!runsAtOnce(request.call.name))
        return collect(request);
    if (namesPlaceholder(request.call.arguments))
        return refusal("not_applied_yet",
                       "That id is an object on the card, which exists once the user applies it. "
                       "Only other edits can use it.");
    auto outcome = remote_.execute(request, cancellation);
    // Left out so the loop counts collected edits as changes, which the revision does not show.
    outcome.revision.reset();
    return withCollected(std::move(outcome));
}

ToolOutcome ChatEditCollector::withCollected(ToolOutcome outcome) const {
    if (steps_.isEmpty() || !outcome.result)
        return outcome;
    juce::StringArray made;
    for (int i = 0; i < steps_.size(); ++i) {
        auto line = steps_[i]["method"].toString();
        if (const auto name = steps_[i]["params"]["name"].toString(); name.isNotEmpty())
            line << " \"" << name << "\"";
        for (const auto& [id, reference] : placeholders_)
            if (reference.upToFirstOccurrenceOf(".", false, false).getIntValue() == i)
                line << ", " << reference.fromFirstOccurrenceOf(".", false, false) << " " << id;
        made.add(line);
    }
    outcome.result =
        object({{"project", *outcome.result},
                {"alreadyOnCard", "These edits wait on the card and are not in the project above. "
                                  "Do not make them again: " +
                                      made.joinIntoString("; ")}});
    return outcome;
}

ToolOutcome ChatEditCollector::loadTools(const juce::var& arguments) {
    const auto loaded = toolset_.load(arguments["area"].toString());
    if (!loaded)
        return refusal("not_found",
                       "No such area. Use one of: " + toolset_.areas().joinIntoString(", "));
    juce::Array<juce::var> names;
    for (const auto& name : *loaded)
        names.add(name);
    juce::Array<juce::var> notes;
    if (const auto* surface = agentSurfaceForAlias(arguments["area"].toString().toStdString()))
        for (const auto& fragment : surface->promptFragments)
            notes.add(juce::String(fragment));
    return {.result = object({{"tools", names}, {"notes", notes}}), .revision = {}};
}

ToolOutcome ChatEditCollector::collect(const llm::agents::ToolCallRequest& request) {
    const auto params = withReferences(request.call.arguments);
    auto candidate = steps_;
    candidate.add(object({{"method", request.call.name}, {"params", params}}));
    if (const auto problem = check_(candidate); problem.isNotEmpty())
        return refusal("validation_failed", problem);

    // Ids first: a placeholder names the step by the index it is about to take.
    auto created = createdBy(request.call.name, request.call.arguments);
    steps_ = std::move(candidate);
    created.getDynamicObject()->setProperty("onCard", true);
    if (request.call.name == "clips.createMidi")
        created.getDynamicObject()->setProperty(
            "next", "The clip is empty. Put its notes in with clips.addMidiEvents.");
    return {.result = created, .revision = {}};
}

juce::var ChatEditCollector::placeholder(const char* field) {
    const int id = kFirstPlaceholder + static_cast<int>(placeholders_.size());
    placeholders_[id] = juce::String(steps_.size()) + "." + field;
    return id;
}

juce::var ChatEditCollector::createdBy(const juce::String& method, const juce::var& arguments) {
    auto* result = new juce::DynamicObject();
    const juce::var owner(result);
    static const juce::StringArray withId{
        "tracks.create",    "tracks.group",          "clips.createMidi",     "clips.duplicate",
        "devices.add",      "racks.create",          "chains.create",        "markers.create",
        "clips.loadSample", "automation.createLane", "automation.createClip"};
    static const juce::StringArray withTrackId{"tracks.duplicate", "tracks.createFromPreset"};
    if (withTrackId.contains(method))
        result->setProperty("trackId", placeholder("trackId"));
    else if (method == "mods.create")
        result->setProperty("modId", placeholder("modId"));
    else if (withId.contains(method))
        result->setProperty("id", placeholder("id"));

    const int id = result->getProperty("id");
    const auto pathUnder = [](const juce::var& parent,
                              const juce::var& trackId) -> std::optional<ChainNodePath> {
        if (parent.isObject())
            return remote::toChainNodePath(remote::devicePathFromJson(parent));
        return ChainNodePath::trackLevel(static_cast<int>(trackId));
    };
    std::optional<ChainNodePath> path;
    const char* field = "devicePath";
    if (method == "devices.add") {
        if (const auto parent = pathUnder(arguments["parentPath"], arguments["trackId"]))
            path = parent->isPostFx() ? ChainNodePath::postFxDevice(parent->trackId, id)
                   : parent->getType() == ChainNodeType::Track
                       ? ChainNodePath::topLevelDevice(parent->trackId, id)
                       : parent->withDevice(id);
    } else if (method == "racks.create") {
        field = "rackPath";
        if (const auto parent = pathUnder(arguments["parentPath"], arguments["trackId"]))
            path = parent->getType() == ChainNodeType::Track
                       ? ChainNodePath::rack(parent->trackId, id)
                       : parent->withRack(id);
    } else if (method == "chains.create") {
        field = "chainPath";
        if (const auto parent = pathUnder(arguments["rackPath"], {}))
            path = parent->withChain(id);
    }
    if (path)
        result->setProperty(field, remote::toJson(remote::makeDevicePathDto(*path)));
    return owner;
}

juce::var ChatEditCollector::withReferences(const juce::var& value) const {
    if (const auto* items = value.getArray()) {
        juce::Array<juce::var> copy;
        for (const auto& item : *items)
            copy.add(withReferences(item));
        return copy;
    }
    if (const auto* source = value.getDynamicObject()) {
        auto* copy = new juce::DynamicObject();
        const juce::var owner(copy);
        for (const auto& [name, item] : source->getProperties())
            copy->setProperty(name, withReferences(item));
        return owner;
    }
    if (value.isInt() || value.isInt64() || value.isDouble())
        if (const auto found = placeholders_.find(static_cast<int>(value));
            found != placeholders_.end())
            return object({{"$ref", found->second}});
    return value;
}

bool ChatEditCollector::namesPlaceholder(const juce::var& value) const {
    if (const auto* items = value.getArray())
        return std::ranges::any_of(*items,
                                   [this](const auto& item) { return namesPlaceholder(item); });
    if (const auto* source = value.getDynamicObject())
        return std::ranges::any_of(source->getProperties(), [this](const auto& property) {
            return namesPlaceholder(property.value);
        });
    return (value.isInt() || value.isInt64() || value.isDouble()) &&
           placeholders_.contains(static_cast<int>(value));
}

// ===========================================================================
// Prompt, limits and messages
// ===========================================================================

juce::String chatSystemPrompt(const ChatContext& context) {
    juce::String prompt =
        "You are the assistant in MAGDA, a digital audio workstation with an arrangement, a "
        "session view with clips and scenes, a mixer, devices in racks and chains, macros, "
        "modulators and automation. You answer questions about MAGDA, the open project and music "
        "production, and you edit the project when asked.\n"
        "\n"
        "Decide first what the message wants:\n"
        "- A question or a chat message: answer it in plain text. Make no edit. Read the project "
        "with tools only when the answer depends on it.\n"
        "- \"How do I...\" or \"how can I...\": explain it and make no edit. First call load_tools "
        "for the area: its notes say how MAGDA does it. End by offering to do it.\n"
        "- A request for advice, or a problem such as a muddy bass: say what you would change and "
        "offer to do it. Make no edit until the user says yes.\n"
        "- A clear instruction to change something, such as \"make this clip an octave higher\": "
        "call the edit tools at once. Never describe the edit first or ask whether to go ahead. "
        "\"This clip\" or \"this track\" is the selected one. When the message names a track or "
        "clip, work on that one, whatever is selected. Read a clip's notes before you answer about "
        "them or build on them.\n"
        "\n"
        "When there are ways to do it that differ in sound or workflow, for a how-to question or "
        "an open request, list them as short options, recommend one, and offer to set up the one "
        "the user picks. List only what works in this project: look for third-party plug-ins in "
        "devices.catalog and name the installed ones that fit. Do not offer options when the "
        "request says which way, and do not ask about details such as names or notes: choose "
        "them.\n"
        "If you are not sure how something in MAGDA works, say so.\n"
        "Positions and lengths are in beats, and a beat is a quarter note: a bar of 4/4 is 4 "
        "beats, four bars are 16. MIDI events in a clip "
        "count from the clip's start. Note 60 is middle C. A track "
        "of type audio holds MIDI clips too, and a new MIDI part needs an instrument on its track: "
        "find one in devices.catalog and add it with devices.add, unless the track has one.\n"
        "Look up ids with the listing tools; never guess one. Copy a devicePath whole.\n"
        "Put many notes in one call. Ask for more tools with load_tools when none of yours does "
        "the job.\n";
    prompt += context.appliesEdits
                  ? "Your edits are collected and made together as one undo step when you finish. "
                  : "Your edits are not made yet: they are collected on one card, and the user "
                    "applies or discards it. Never say an edit is done. ";
    prompt += "Reading tools show the project without them. An edit that creates something "
              "returns an id that only your later edits can use.\n"
              "Finish with a short answer. After edits, one or two sentences on what they do: the "
              "user sees the list of changes. Use names, never ids.\n"
              "Write plain sentences. The chat shows **bold** and simple lists, but no headings, "
              "tables or code blocks.";
    if (context.onlySurface)
        prompt += "\nThe user limited this request to " +
                  juce::String(agentSurface(context.surface).name) +
                  " tools. If it needs others, say so.";

    prompt += section("View", context.view);
    juce::String guidance;
    for (const auto& fragment : agentSurface(context.surface).promptFragments)
        guidance += "- " + juce::String(fragment) + "\n";
    prompt += section("For edits in this view", guidance.toStdString());
    prompt += section("Selection", context.selection);
    prompt += section("Drum kit of the selected track", context.drums);
    prompt += section("Latest mix analysis", context.mixAnalysis);
    prompt += section("Your last card", context.lastCard);
    return prompt;
}

llm::agents::AgentDefinition chatDefinition(const ChatContext& context, const ChatToolset& toolset,
                                            bool localServer) {
    llm::agents::AgentDefinition definition;
    definition.id = "console-chat";
    definition.systemPrompt = chatSystemPrompt(context);
    definition.tools = toolset.all();
    definition.budget = {.maxSteps = 24,
                         .maxTokens = 300'000,
                         .maxMutations = 200,
                         .maxIdenticalCalls = 3,
                         // A model on this computer may take a minute for one reply.
                         .maxWallTime = std::chrono::minutes(localServer ? 15 : 5)};
    return definition;
}

bool refusesTools(const juce::String& error) {
    return error.containsIgnoreCase("does not support tools") ||
           error.containsIgnoreCase("does not support function") ||
           error.containsIgnoreCase("tools is not supported") ||
           error.containsIgnoreCase("tool use is not supported") ||
           error.containsIgnoreCase("support tool use") || error.containsIgnoreCase("--jinja");
}

juce::String chatStopMessage(const llm::agents::RunResult& result, bool localServer) {
    using Reason = llm::agents::TerminalReason;
    switch (result.reason) {
        case Reason::Completed:
        case Reason::Cancelled:
            return {};
        case Reason::StepLimit:
        case Reason::MutationLimit:
            return tr("ai_chat.stopped_steps");
        case Reason::TokenLimit:
            return tr("ai_chat.stopped_tokens");
        case Reason::TimeLimit:
            return tr("ai_chat.stopped_time");
        case Reason::RepeatedToolCall:
            return tr("ai_chat.stopped_repeating");
        case Reason::InvalidModelResponse:
            return tr(localServer ? "ai_chat.empty_answer_local" : "ai_chat.empty_answer");
        case Reason::UnsafeParallelMutation:
        case Reason::ModelError:
            break;
    }
    if (refusesTools(result.detail))
        return tr("ai_chat.no_tools");
    return tr("ai_chat.model_error").replace("{0}", result.detail);
}

}  // namespace magda::agent
