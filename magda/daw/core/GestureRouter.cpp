// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "GestureRouter.hpp"

#include <unordered_set>

#include "Config.hpp"

namespace magda {

// ----------------------------------------------------------------------------
// Default tuning. These replace the magic-number sensitivities scattered across
// the ~20 ad-hoc mouseWheelMove handlers (e.g. scrollSpeed=50.0f). The
// arrangement consumer (#26) calibrates against real pixel/beat units; until a
// site migrates it keeps its own constants.
// ----------------------------------------------------------------------------
namespace {
// Horizontal scroll: magnitude is a pixel delta, so sensitivity scales the raw
// wheel delta (~0.195 per mouse tick on X11) into a sensible pixel step. Set a
// bit above the vertical viewport step (kViewportScrollSensitivity) so a mouse
// wheel covers timeline distance briskly; the old value of 50 left horizontal
// scroll ~4x slower than vertical. User-overridable in the gesture prefs (#22).
constexpr float kScrollSensitivity = 300.0f;
// Vertical track scroll matches juce::Viewport's default wheel formula
// (deltaY * 14 * singleStepSize=16), the same factor TrackHeadersPanel uses,
// so the arrangement body and the headers scroll in lockstep.
constexpr float kViewportScrollSensitivity = 14.0f * 16.0f;
// Zoom: magnitude is a power-of-two exponent (the consumer applies
// newZoom = oldZoom * 2^magnitude), so sensitivity is the zoom feel per wheel
// unit. ~0.5 gives roughly a 7% zoom step per mouse tick.
constexpr float kZoomSensitivity = 0.5f;
// Waveform editor horizontal scroll: preserves the editor's original
// raw-delta * 800 sample step.
constexpr float kWaveformScrollSensitivity = 800.0f;
// MIDI editors historically used raw wheel delta * 100 for both axes.
constexpr float kMidiEditorScrollSensitivity = 100.0f;
// MIDI editor wheel zoom previously used 1 + deltaY * 0.1. Expressed as a
// power-of-two exponent, this is roughly 0.14 for JUCE's normal wheel delta.
constexpr float kMidiEditorZoomSensitivity = 0.14f;
// Row-height zoom is an integer-pixel operation. At JUCE's usual 0.195 wheel
// delta this reproduces the historical two-pixel step while making the step
// user-tunable instead of sign-only.
constexpr float kMidiRowZoomSensitivity = 10.0f;
// Editor rulers historically scrolled horizontally by raw delta * 800.
constexpr float kEditorRulerScrollSensitivity = 800.0f;
// Parameter curves keep their domain mapping in the component; the router
// contributes a configurable normalized input scale.
constexpr float kCurveAdjustSensitivity = 1.0f;
// EQ Q editing historically used separate discrete/smooth multipliers. Its
// logarithmic range is two decades, so the old 0.15/0.5 multipliers become
// final log-domain sensitivities of 0.3 and 1.0 respectively.
constexpr float kEqCurveAdjustSensitivity = 0.3f;
constexpr float kEqCurveSmoothAdjustSensitivity = 1.0f;
// Chain zoom previously stepped by roughly 0.1 for JUCE's usual 0.195 delta.
constexpr float kChainZoomSensitivity = 0.5f;
// Sampler zoom used 1 + raw delta * 0.15.
constexpr float kSamplerZoomSensitivity = 0.15f;
// Sequencer wheels move roughly one row for a normal JUCE wheel event.
constexpr float kSequencerScrollSensitivity = 5.0f;
// Drag zoom sensitivity: pixels per power-of-two zoom step. Existing ruler and
// zoom-strip drag paths mostly used 30 px per double/halve, while "turbo" shift
// zoom used 8 px.
constexpr float kDragZoomSensitivity = 30.0f;
constexpr float kFastDragZoomSensitivity = 8.0f;
constexpr float kFineDragZoomSensitivity = 90.0f;

GestureBinding retuneLearnedDragBinding(
    GestureContext context, GestureInput input, GestureBinding binding,
    const std::unordered_map<uint64_t, GestureBinding>& defaults) {
    if (input.kind != GestureInputKind::Drag ||
        (binding.action != GestureActionType::ZoomHorizontal &&
         binding.action != GestureActionType::ZoomVertical)) {
        return binding;
    }

    auto findMatchingDefault = [&](const GestureInput& candidate) {
        const auto it = defaults.find(GestureRouter::makeKey(context, candidate));
        return it != defaults.end() && it->second.action == binding.action ? &it->second : nullptr;
    };

    if (const auto* exact = findMatchingDefault(input)) {
        if (binding.sensitivity < 2.0f || input.axis != GestureAxis::Vertical) {
            binding.sensitivity = exact->sensitivity;
            binding.invert = exact->invert;
        }
        return binding;
    }

    auto alternateAxis = input;
    alternateAxis.axis =
        input.axis == GestureAxis::Vertical ? GestureAxis::Horizontal : GestureAxis::Vertical;
    if (const auto* alternate = findMatchingDefault(alternateAxis)) {
        binding.sensitivity = alternate->sensitivity;
        binding.invert = alternate->invert;
        return binding;
    }

    auto unmodifiedAlternate = alternateAxis;
    unmodifiedAlternate.modifiers = GestureMod_None;
    if (const auto* unmodified = findMatchingDefault(unmodifiedAlternate)) {
        binding.sensitivity = unmodified->sensitivity;
        binding.invert = unmodified->invert;
        return binding;
    }

    binding.sensitivity = kDragZoomSensitivity;
    return binding;
}
}  // namespace

uint8_t gestureModifierMaskFrom(const juce::ModifierKeys& mods) {
    uint8_t mask = GestureMod_None;
    if (mods.isShiftDown())
        mask |= GestureMod_Shift;
    if (mods.isCommandDown())  // Cmd on macOS, Ctrl on Windows/Linux
        mask |= GestureMod_Command;
    if (mods.isAltDown())
        mask |= GestureMod_Alt;
    return mask;
}

GestureRouter& GestureRouter::getInstance() {
    static GestureRouter instance;
    return instance;
}

GestureRouter::GestureRouter() {
    installDefaults();
}

std::unique_ptr<GestureRouter> GestureRouter::createDetached() {
    return std::unique_ptr<GestureRouter>(new GestureRouter());
}

uint64_t GestureRouter::makeKey(GestureContext context, const GestureInput& input) {
    auto normalized = input;
    if (normalized.kind == GestureInputKind::Drag)
        normalized.axis = GestureAxis::Vertical;

    // Pack each enum into 8 bits. This keeps old wheel rows compact while
    // leaving room for more input kinds/areas without changing persistence.
    return (static_cast<uint64_t>(context) << 32) | (static_cast<uint64_t>(normalized.kind) << 24) |
           (static_cast<uint64_t>(normalized.area) << 16) |
           (static_cast<uint64_t>(normalized.axis) << 8) |
           static_cast<uint64_t>(normalized.modifiers);
}

GestureInput GestureRouter::makeWheelInput(GestureAxis axis, uint8_t modifierMask) {
    return {GestureInputKind::Wheel, GestureArea::Main, axis, modifierMask};
}

void GestureRouter::installDefaults() {
    bindings_.clear();

    const auto setWheelBinding = [this](GestureContext context, GestureArea area, GestureAxis axis,
                                        uint8_t modifiers, GestureBinding binding) {
        setBinding(context, {GestureInputKind::Wheel, area, axis, modifiers}, binding);
    };
    const auto setSmoothWheelBinding = [this](GestureContext context, GestureArea area,
                                              GestureAxis axis, uint8_t modifiers,
                                              GestureBinding binding) {
        setBinding(context, {GestureInputKind::SmoothWheel, area, axis, modifiers}, binding);
    };
    constexpr uint8_t kAllModifierMasks[] = {
        GestureMod_None,
        GestureMod_Shift,
        GestureMod_Command,
        GestureMod_Alt,
        static_cast<uint8_t>(GestureMod_Shift | GestureMod_Command),
        static_cast<uint8_t>(GestureMod_Shift | GestureMod_Alt),
        static_cast<uint8_t>(GestureMod_Command | GestureMod_Alt),
        static_cast<uint8_t>(GestureMod_Shift | GestureMod_Command | GestureMod_Alt),
    };

    // Arrangement defaults. A plain wheel scrolls the tracks vertically, the
    // same as the headers and as every system default, so it never surprises a
    // trackpad or a mouse user. A trackpad horizontal swipe (deltaX) scrolls
    // the timeline horizontally, preserving that workflow. The real gap this
    // addresses is horizontal scroll on a vertical-only mouse, which has no
    // deltaX at all: Shift+wheel is a sensible default for it, but it is just a
    // default. Every one of these is user-overridable (#22), because there is
    // no universal convention for mouse horizontal scroll. Command zooms the
    // timeline about the cursor; Alt zooms track height.
    setBinding(GestureContext::Arrangement, GestureAxis::Vertical, GestureMod_None,
               {GestureActionType::ScrollVertical, kViewportScrollSensitivity, false});
    setBinding(GestureContext::Arrangement, GestureAxis::Horizontal, GestureMod_None,
               {GestureActionType::ScrollHorizontal, kScrollSensitivity, false});
    setBinding(GestureContext::Arrangement, GestureAxis::Vertical, GestureMod_Shift,
               {GestureActionType::ScrollHorizontal, kScrollSensitivity, false});
    setBinding(GestureContext::Arrangement, GestureAxis::Vertical, GestureMod_Command,
               {GestureActionType::ZoomHorizontal, kZoomSensitivity, false});
    setBinding(GestureContext::Arrangement, GestureAxis::Vertical, GestureMod_Alt,
               {GestureActionType::ZoomVertical, kZoomSensitivity, false});
    // The arrangement's ruler wheels as the tracks do until it is bound on its own (#3706).
    for (const auto axis : {GestureAxis::Vertical, GestureAxis::Horizontal})
        for (const auto modifiers : kAllModifierMasks)
            if (const auto* tracks = findBinding(GestureContext::Arrangement, axis, modifiers))
                setWheelBinding(GestureContext::Arrangement, GestureArea::Ruler, axis, modifiers,
                                *tracks);

    // MIDI editors share the same navigation vocabulary as arrangement:
    // ordinary wheel scrolls vertically, Shift+wheel scrolls horizontally,
    // trackpad deltaX scrolls horizontally, Command+wheel zooms the timebase,
    // and Alt+wheel zooms note/row height.
    setBinding(GestureContext::PianoRoll, GestureAxis::Vertical, GestureMod_None,
               {GestureActionType::ScrollVertical, kMidiEditorScrollSensitivity, false});
    setBinding(GestureContext::PianoRoll, GestureAxis::Horizontal, GestureMod_None,
               {GestureActionType::ScrollHorizontal, kMidiEditorScrollSensitivity, false});
    setBinding(GestureContext::PianoRoll, GestureAxis::Vertical, GestureMod_Shift,
               {GestureActionType::ScrollHorizontal, kMidiEditorScrollSensitivity, false});
    setBinding(GestureContext::PianoRoll, GestureAxis::Vertical, GestureMod_Command,
               {GestureActionType::ZoomHorizontal, kMidiEditorZoomSensitivity, false});
    setBinding(GestureContext::PianoRoll, GestureAxis::Vertical, GestureMod_Alt,
               {GestureActionType::ZoomVertical, kMidiRowZoomSensitivity, false});

    setBinding(GestureContext::DrumGrid, GestureAxis::Vertical, GestureMod_None,
               {GestureActionType::ScrollVertical, kMidiEditorScrollSensitivity, false});
    setBinding(GestureContext::DrumGrid, GestureAxis::Horizontal, GestureMod_None,
               {GestureActionType::ScrollHorizontal, kMidiEditorScrollSensitivity, false});
    setBinding(GestureContext::DrumGrid, GestureAxis::Vertical, GestureMod_Shift,
               {GestureActionType::ScrollHorizontal, kMidiEditorScrollSensitivity, false});
    setBinding(GestureContext::DrumGrid, GestureAxis::Vertical, GestureMod_Command,
               {GestureActionType::ZoomHorizontal, kMidiEditorZoomSensitivity, false});
    setBinding(GestureContext::DrumGrid, GestureAxis::Vertical, GestureMod_Alt,
               {GestureActionType::ZoomVertical, kMidiRowZoomSensitivity, false});

    // Waveform editor: the wheel scrolls the sample view horizontally. The
    // sensitivity preserves the editor's original step (raw delta * 800).
    setBinding(GestureContext::Waveform, GestureAxis::Vertical, GestureMod_None,
               {GestureActionType::ScrollHorizontal, kWaveformScrollSensitivity, false});
    setBinding(GestureContext::Waveform, GestureAxis::Horizontal, GestureMod_None,
               {GestureActionType::ScrollHorizontal, kWaveformScrollSensitivity, false});
    setBinding(GestureContext::Waveform, GestureAxis::Vertical, GestureMod_Command,
               {GestureActionType::ZoomHorizontal, kZoomSensitivity, false});

    // A ruler consumes a wheel as horizontal navigation regardless of the
    // editor body's vertical-scroll default. This replaces TimeRuler's local
    // *800 constant and makes ruler behavior independently bindable.
    for (auto context : {GestureContext::PianoRoll, GestureContext::DrumGrid,
                         GestureContext::CurveEditor, GestureContext::Waveform}) {
        for (auto modifiers : kAllModifierMasks) {
            setWheelBinding(
                context, GestureArea::Ruler, GestureAxis::Vertical, modifiers,
                {GestureActionType::ScrollHorizontal, kEditorRulerScrollSensitivity, false});
            setWheelBinding(
                context, GestureArea::Ruler, GestureAxis::Horizontal, modifiers,
                {GestureActionType::ScrollHorizontal, kEditorRulerScrollSensitivity, false});
        }
    }

    // Parameter editors use one normalized adjustment action. Components own
    // the target selection and parameter-domain conversion, while modifiers,
    // inversion, natural scrolling and input scale come from the router.
    for (auto modifiers : kAllModifierMasks) {
        const bool secondary = (modifiers & GestureMod_Shift) != 0;
        const bool fine = (modifiers & GestureMod_Alt) != 0;
        const auto action = secondary && fine ? GestureActionType::AdjustSecondaryValueFine
                            : secondary       ? GestureActionType::AdjustSecondaryValue
                            : fine            ? GestureActionType::AdjustValueFine
                                              : GestureActionType::AdjustValue;
        setBinding(GestureContext::CurveEditor, GestureAxis::Vertical, modifiers,
                   {action, kCurveAdjustSensitivity, false});
        setBinding(GestureContext::EqCurveEditor, GestureAxis::Vertical, modifiers,
                   {action, kEqCurveAdjustSensitivity, false});
        setSmoothWheelBinding(GestureContext::EqCurveEditor, GestureArea::Main,
                              GestureAxis::Vertical, modifiers,
                              {action, kEqCurveSmoothAdjustSensitivity, false});
    }

    // Both modifiers worked across the nested chain components before this
    // migration (Alt on panels/racks, Command on viewports/nodes).
    for (auto modifiers : kAllModifierMasks) {
        if ((modifiers & (GestureMod_Alt | GestureMod_Command)) != 0) {
            setBinding(GestureContext::Chain, GestureAxis::Vertical, modifiers,
                       {GestureActionType::ZoomHorizontal, kChainZoomSensitivity, false});
        }

        setBinding(GestureContext::Sampler, GestureAxis::Vertical, modifiers,
                   {GestureActionType::ZoomHorizontal, kSamplerZoomSensitivity, false});

        const bool zoomSequencer = (modifiers & GestureMod_Command) != 0;
        setBinding(
            GestureContext::StepSequencer, GestureAxis::Vertical, modifiers,
            {zoomSequencer ? GestureActionType::ZoomVertical : GestureActionType::ScrollVertical,
             kSequencerScrollSensitivity, false});
    }

    // Drag zoom defaults. These make the existing ruler/body/keyboard/strip
    // click-drag zoom paths visible to preferences and routeable through the
    // same binding model as wheel gestures.
    setBinding(GestureContext::Arrangement,
               {GestureInputKind::Drag, GestureArea::Ruler, GestureAxis::Vertical, GestureMod_None},
               {GestureActionType::ZoomHorizontal, kDragZoomSensitivity, false});
    setBinding(
        GestureContext::Arrangement,
        {GestureInputKind::Drag, GestureArea::Ruler, GestureAxis::Vertical, GestureMod_Shift},
        {GestureActionType::ZoomHorizontal, kFastDragZoomSensitivity, false});
    setBinding(GestureContext::Arrangement,
               {GestureInputKind::Drag, GestureArea::Ruler, GestureAxis::Vertical, GestureMod_Alt},
               {GestureActionType::ZoomHorizontal, kFineDragZoomSensitivity, false});

    // Copy-on-drag: holding Alt while dragging a clip body duplicates it
    // instead of moving it. Applies identically to single and multi-clip
    // drags; the modifier is user-customisable like every other gesture.
    setBinding(GestureContext::Arrangement,
               {GestureInputKind::Drag, GestureArea::Body, GestureAxis::Vertical, GestureMod_Alt},
               {GestureActionType::DuplicateOnDrag, 1.0f, false});

    // Ghost-copy-on-drag: Alt+Shift drags off a ghost copy — the duplicate
    // joins the source's link group and mirrors its content.
    setBinding(GestureContext::Arrangement,
               {GestureInputKind::Drag, GestureArea::Body, GestureAxis::Vertical,
                static_cast<uint8_t>(GestureMod_Alt | GestureMod_Shift)},
               {GestureActionType::DuplicateAsGhostOnDrag, 1.0f, false});

    for (auto context : {GestureContext::PianoRoll, GestureContext::DrumGrid}) {
        setBinding(
            context,
            {GestureInputKind::Drag, GestureArea::Ruler, GestureAxis::Vertical, GestureMod_None},
            {GestureActionType::ZoomHorizontal, kDragZoomSensitivity, false});
        setBinding(context,
                   {GestureInputKind::Drag, GestureArea::ZoomStrip, GestureAxis::Vertical,
                    GestureMod_None},
                   {GestureActionType::ZoomVertical, kDragZoomSensitivity, false});
    }
    setBinding(GestureContext::CurveEditor,
               {GestureInputKind::Drag, GestureArea::Ruler, GestureAxis::Vertical, GestureMod_None},
               {GestureActionType::ZoomHorizontal, kDragZoomSensitivity, false});

    setBinding(GestureContext::Waveform,
               {GestureInputKind::Drag, GestureArea::Ruler, GestureAxis::Vertical, GestureMod_None},
               {GestureActionType::ZoomHorizontal, kDragZoomSensitivity, false});
    setBinding(
        GestureContext::Waveform,
        {GestureInputKind::Drag, GestureArea::Header, GestureAxis::Vertical, GestureMod_None},
        {GestureActionType::ZoomHorizontal, kDragZoomSensitivity, false});
    setBinding(GestureContext::Waveform,
               {GestureInputKind::Drag, GestureArea::Body, GestureAxis::Vertical, GestureMod_None},
               {GestureActionType::ZoomHorizontal, kDragZoomSensitivity, false});

    // Snapshot the defaults so toVar() can emit only the user's overrides.
    defaults_ = bindings_;
}

void GestureRouter::setBinding(GestureContext context, GestureAxis axis, uint8_t modifierMask,
                               const GestureBinding& binding) {
    setBinding(context, makeWheelInput(axis, modifierMask), binding);
}

void GestureRouter::setBinding(GestureContext context, const GestureInput& input,
                               const GestureBinding& binding) {
    bindings_[makeKey(context, input)] = binding;
}

void GestureRouter::clearBinding(GestureContext context, GestureAxis axis, uint8_t modifierMask) {
    clearBinding(context, makeWheelInput(axis, modifierMask));
}

void GestureRouter::clearBinding(GestureContext context, const GestureInput& input) {
    bindings_.erase(makeKey(context, input));
}

const GestureBinding* GestureRouter::findBinding(GestureContext context, GestureAxis axis,
                                                 uint8_t modifierMask) const {
    return findBinding(context, makeWheelInput(axis, modifierMask));
}

const GestureBinding* GestureRouter::findBinding(GestureContext context,
                                                 const GestureInput& input) const {
    auto it = bindings_.find(makeKey(context, input));
    return it != bindings_.end() ? &it->second : nullptr;
}

const GestureBinding* GestureRouter::findDefaultBinding(GestureContext context, GestureAxis axis,
                                                        uint8_t modifierMask) const {
    return findDefaultBinding(context, makeWheelInput(axis, modifierMask));
}

const GestureBinding* GestureRouter::findDefaultBinding(GestureContext context,
                                                        const GestureInput& input) const {
    auto it = defaults_.find(makeKey(context, input));
    return it != defaults_.end() ? &it->second : nullptr;
}

ResolvedGesture GestureRouter::resolve(GestureContext context, const juce::MouseWheelDetails& wheel,
                                       const juce::ModifierKeys& mods,
                                       juce::Point<int> position) const {
    return resolve(context, GestureArea::Main, wheel, mods, position);
}

ResolvedGesture GestureRouter::resolve(GestureContext context, GestureArea area,
                                       const juce::MouseWheelDetails& wheel,
                                       const juce::ModifierKeys& mods,
                                       juce::Point<int> position) const {
    // Pick the dominant input axis. A plain mouse wheel only carries deltaY
    // (X11 never sets deltaX); a trackpad may carry both, so the larger
    // magnitude wins.
    const bool horizontalInput = std::abs(wheel.deltaX) > std::abs(wheel.deltaY);
    const GestureAxis axis = horizontalInput ? GestureAxis::Horizontal : GestureAxis::Vertical;
    const float rawDelta = horizontalInput ? wheel.deltaX : wheel.deltaY;

    GestureInput input{wheel.isSmooth ? GestureInputKind::SmoothWheel : GestureInputKind::Wheel,
                       area, axis, gestureModifierMaskFrom(mods)};
    const auto* binding = findBinding(context, input);
    // Existing contexts intentionally need no duplicate smooth rows. They use
    // the ordinary wheel binding unless a context provides a distinct smooth
    // default/override (currently the EQ curve editor).
    if (binding == nullptr && input.kind == GestureInputKind::SmoothWheel) {
        input.kind = GestureInputKind::Wheel;
        binding = findBinding(context, input);
    }
    if (binding == nullptr || binding->action == GestureActionType::None)
        return {};

    ResolvedGesture out;
    out.type = binding->action;
    out.magnitude = rawDelta * binding->sensitivity * (binding->invert ? -1.0f : 1.0f);
    if (wheel.isReversed)
        out.magnitude = -out.magnitude;

    // Cursor-anchored actions (zoom) carry the anchor; scroll/pan do not.
    if (binding->action == GestureActionType::ZoomHorizontal ||
        binding->action == GestureActionType::ZoomVertical) {
        out.anchor = position;
        out.hasAnchor = true;
    }

    return out;
}

ResolvedGesture GestureRouter::resolveDrag(GestureContext context, GestureArea area,
                                           GestureAxis axis, const juce::ModifierKeys& mods,
                                           float rawDelta, juce::Point<int> anchor) const {
    const GestureInput input{GestureInputKind::Drag, area, axis, gestureModifierMaskFrom(mods)};
    const auto* binding = findBinding(context, input);
    if (binding == nullptr || binding->action == GestureActionType::None)
        return {};

    ResolvedGesture out;
    out.type = binding->action;
    const float divisor = juce::jmax(0.01f, binding->sensitivity);
    out.magnitude = (rawDelta / divisor) * (binding->invert ? -1.0f : 1.0f);
    if (binding->action == GestureActionType::ZoomHorizontal ||
        binding->action == GestureActionType::ZoomVertical) {
        out.anchor = anchor;
        out.hasAnchor = true;
    }
    return out;
}

void GestureRouter::resetToDefaults() {
    bindings_ = defaults_;
}

// ----------------------------------------------------------------------------
// Persistence (#22)
// ----------------------------------------------------------------------------

bool GestureRouter::isDuplicateOnDrag(GestureContext context,
                                      const juce::ModifierKeys& mods) const {
    const GestureInput input{GestureInputKind::Drag, GestureArea::Body, GestureAxis::Vertical,
                             gestureModifierMaskFrom(mods)};
    const auto* binding = findBinding(context, input);
    return binding != nullptr && binding->action == GestureActionType::DuplicateOnDrag;
}

bool GestureRouter::isDuplicateAsGhostOnDrag(GestureContext context,
                                             const juce::ModifierKeys& mods) const {
    const GestureInput input{GestureInputKind::Drag, GestureArea::Body, GestureAxis::Vertical,
                             gestureModifierMaskFrom(mods)};
    const auto* binding = findBinding(context, input);
    return binding != nullptr && binding->action == GestureActionType::DuplicateAsGhostOnDrag;
}

namespace {

/// An entry naming the blob's format instead of a binding. Format 2 binds the arrangement
/// ruler's wheel apart from the tracks' (#3706); a blob without it predates that.
constexpr const char* kFormatProperty = "format";
constexpr int kRulerSplitFormat = 2;

}  // namespace

juce::var GestureRouter::toVar() const {
    // Emit only bindings that differ from (or are absent in) the defaults, so
    // config.json stores user overrides and code stays the source of truth.
    juce::Array<juce::var> overrides;
    for (const auto& [key, binding] : bindings_) {
        auto def = defaults_.find(key);
        if (def != defaults_.end() && def->second == binding)
            continue;

        auto* obj = new juce::DynamicObject();
        obj->setProperty("context", static_cast<int>((key >> 32) & 0xFF));
        obj->setProperty("kind", static_cast<int>((key >> 24) & 0xFF));
        obj->setProperty("area", static_cast<int>((key >> 16) & 0xFF));
        obj->setProperty("axis", static_cast<int>((key >> 8) & 0xFF));
        obj->setProperty("mods", static_cast<int>(key & 0xFF));
        obj->setProperty("action", static_cast<int>(binding.action));
        obj->setProperty("sensitivity", binding.sensitivity);
        obj->setProperty("invert", binding.invert);
        overrides.add(juce::var(obj));
    }
    if (!overrides.isEmpty()) {
        auto* format = new juce::DynamicObject();
        format->setProperty(kFormatProperty, kRulerSplitFormat);
        overrides.insert(0, juce::var(format));
    }
    return overrides;
}

void GestureRouter::loadFromVar(const juce::var& v) {
    resetToDefaults();

    auto* arr = v.getArray();
    if (arr == nullptr)
        return;

    auto decode = [](const juce::DynamicObject& obj) {
        const auto context =
            static_cast<GestureContext>(static_cast<int>(obj.getProperty("context")));
        const auto kindValue = obj.getProperty("kind");
        const auto areaValue = obj.getProperty("area");
        const GestureInput input{
            static_cast<GestureInputKind>(kindValue.isVoid() ? 0 : static_cast<int>(kindValue)),
            static_cast<GestureArea>(areaValue.isVoid() ? 0 : static_cast<int>(areaValue)),
            static_cast<GestureAxis>(static_cast<int>(obj.getProperty("axis"))),
            static_cast<uint8_t>(static_cast<int>(obj.getProperty("mods")))};
        return std::pair{context, input};
    };

    // Drag keys collapse the axis (makeKey), so a learned binding on one axis
    // and a disabled-legacy binding on the other land on the same key. Collect
    // the keys that a non-None override claims first, so a None override never
    // clobbers a sibling that maps to the same key. A None override whose key
    // no one else claims still applies — that is the user disabling a default
    // drag gesture (e.g. moving copy-on-drag off Alt).
    std::unordered_set<uint64_t> claimedKeys;
    bool rulerSplit = false;
    for (const auto& entry : *arr) {
        if (auto* obj = entry.getDynamicObject()) {
            if (obj->hasProperty(kFormatProperty)) {
                rulerSplit =
                    static_cast<int>(obj->getProperty(kFormatProperty)) >= kRulerSplitFormat;
                continue;
            }
            const auto action =
                static_cast<GestureActionType>(static_cast<int>(obj->getProperty("action")));
            if (action != GestureActionType::None) {
                const auto [context, input] = decode(*obj);
                claimedKeys.insert(makeKey(context, input));
            }
        }
    }

    for (const auto& entry : *arr) {
        auto* obj = entry.getDynamicObject();
        if (obj == nullptr || obj->hasProperty(kFormatProperty))
            continue;

        const auto [context, input] = decode(*obj);

        GestureBinding binding;
        binding.action =
            static_cast<GestureActionType>(static_cast<int>(obj->getProperty("action")));
        binding.sensitivity =
            static_cast<float>(static_cast<double>(obj->getProperty("sensitivity")));
        binding.invert = static_cast<bool>(obj->getProperty("invert"));
        binding = retuneLearnedDragBinding(context, input, binding, defaults_);

        if (input.kind == GestureInputKind::Drag && binding.action == GestureActionType::None &&
            claimedKeys.count(makeKey(context, input)) != 0) {
            continue;
        }
        setBinding(context, input, binding);

        // Saved before the split, a wheel set for the tracks was the ruler's too.
        auto ruler = input;
        ruler.area = GestureArea::Ruler;
        if (!rulerSplit && context == GestureContext::Arrangement &&
            input.area == GestureArea::Main && input.kind != GestureInputKind::Drag &&
            claimedKeys.count(makeKey(context, ruler)) == 0)
            setBinding(context, ruler, binding);
    }
}

void GestureRouter::loadFromConfig() {
    loadFromVar(Config::getInstance().getGestureBindings());
}

void GestureRouter::saveToConfig() const {
    auto& config = Config::getInstance();
    config.setGestureBindings(toVar());
    config.save();
}

}  // namespace magda
