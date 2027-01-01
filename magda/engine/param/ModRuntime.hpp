// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_dsp/juce_dsp.h>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "core/CurveClock.hpp"
#include "core/ModulatorType.hpp"
#include "exec/RenderContext.hpp"
#include "param/ModBridge.hpp"
#include "param/ModSources.hpp"
#include "param/ParamBlock.hpp"
#include "param/ParamKey.hpp"

/**
 * @file ModRuntime.hpp
 * @brief The modifiers of one plan, and where each of them has got to.
 *
 * The table says what a modifier is; this says where it is. Apart because
 * they live at different speeds: a table is republished on every knob move,
 * and an LFO restarting each time would never finish a cycle. State is
 * carried from one epoch to the next by the modifier's own address, shared
 * rather than copied -- the executor being replaced is still rendering while
 * the next one is prepared, so an LFO surviving a device insert keeps turning
 * through the swap rather than resuming from wherever it was read at.
 *
 * Prepared off the audio thread, advanced on it, once per modifier per block,
 * from inside the table's resolution order so anything a modifier reads has
 * already been resolved (ParamResolve.hpp).
 *
 * ## Triggers (#2120)
 *
 * Note-triggered: driven by MIDI reaching the modifier's scope, known before
 * the block resolves (PlanExecutor's MIDI prefix runs first), so the notes in
 * a block reach that block's modifiers. Each note takes effect at its own
 * sample (#3530): the modifier advances up to it, takes it, and runs on, and
 * the stretches it ran are its shape over the block.
 *
 * Audio-triggered: driven by the level of the track it watches, which is not
 * known before the block resolves since it's what that block's ops are about
 * to produce -- arrives exactly one block late, a property of resolving
 * parameters at the top of a block (ModFollower.hpp weighs the alternative).
 *
 * Transport: needs nothing, a timeline-locked modifier is a function of
 * where the block is.
 *
 * What a trigger means depends on the kind: an LFO restarts its phase (and
 * gates too if the model asked); an envelope is nothing but a gate, opened by
 * a trigger and shut when the last note lifts; a random walk restarts with no
 * gate; a follower has neither, since its input is a level with nothing to
 * retrigger.
 */

namespace magda::engine {

struct ParamTable;
struct ParamModifier;

/**
 * @brief Where one modifier has got to.
 *
 * All four kinds side by side, matching ParamModifier's four settings
 * structs: only one is ever live, so the padding buys a flat struct carried
 * by address with no discriminant to check.
 */
/** @brief A note edge a modifier hears. */
enum class ModNote : std::uint8_t {
    On,
    Off,
    AllOff,
    Trigger,
    State,  ///< a state select, its key the state; only an extension's modulator takes one
};

/** @brief The notes that reached one modifier at one sample of a block. */
struct ModNoteEvent {
    int sample = 0;
    std::uint16_t ons = 0;
    std::uint16_t offs = 0;
    /// Applied before the ons and offs, which arrived after it.
    bool allOff = false;
    /// A cross-track trigger (ModRuntime::trigger).
    bool trigger = false;
    /// The loudest note-on or trigger at this sample, 0 to 1.
    float velocity = 0.0f;
};

/**
 * @brief Notes waiting for their sample in the modifier's next advance.
 *
 * Sorted by sample, one entry per sample. A full queue folds a note into its neighbour, so a
 * dense burst lands a little late rather than losing a note-off and latching the gate.
 */
struct ModNoteQueue {
    static constexpr int kCapacity = 16;
    std::array<ModNoteEvent, kCapacity> events{};
    int count = 0;
};

/** @brief A note-on waiting out its modifier's start delay (#3531). */
struct ModPendingStart {
    /// From the start of the next block to advance.
    double samplesLeft = 0.0;
    /// Channel and note, so that note's note-off cancels it; -1 for a cross-track trigger.
    int key = -1;
    bool trigger = false;
    float velocity = 1.0f;
};

/** @brief The starts a modifier's delay holds back, possibly across several blocks. */
struct ModStartQueue {
    static constexpr int kCapacity = 16;
    std::array<ModPendingStart, kCapacity> starts{};
    int count = 0;
};

/** @brief The notes an extension modulator hears before its next advance (#3638). */
struct ModulatorNoteQueue {
    static constexpr int kCapacity = 64;
    std::array<magda::ModulatorNote, kCapacity> notes{};
    int count = 0;
};

struct ModState {
    LfoState lfo;
    AdsrState adsr;
    RandomState random;
    FollowerState follower;

    /// With the state rather than the runtime, so a plan swap between a note and its advance
    /// carries the note too.
    ModNoteQueue notes;
    ModStartQueue delayed;

    /// Triggers taken, for the display's flash (kLfoTriggers).
    std::uint32_t triggers = 0;

    /// The last note's velocity, 0 to 1, which scales the output until the next note (#3532).
    float velocity = 1.0f;

    /// The LFO as this block found it, so a trigger heard later in the block can play it again.
    LfoState blockStart;
    LfoRate blockRate;
    /// The sample this block's last trigger restarted it at, or -1.
    int restart = -1;
    /// How long its key has been under the trigger threshold.
    std::int64_t quietSamples = std::numeric_limits<std::int64_t>::max();

    /// An extension modulator's voice, and the rate it was built for.
    std::shared_ptr<magda::ModulatorVoice> voice;
    double voiceRate = 0.0;
    ModulatorNoteQueue heard;
};

/**
 * @brief The modifier engines behind one plan.
 *
 * Indexed the way ParamTable::modifiers is: a link names a modifier by that
 * index and the block has no time to look one up.
 */
class ModRuntime {
  public:
    /**
     * @brief Size for @p table and adopt what @p previous already had.
     *
     * Off the audio thread, when a plan is prepared. A modifier @p previous
     * holds at the same address and kind keeps its state, shared rather than
     * copied; everything else starts fresh. @p previous may be null (a
     * session's first plan).
     */
    void prepare(const ParamTable& table, const RenderContext& context,
                 const ModRuntime* previous = nullptr);

    /// Forget everything. Off the audio thread; every prepare starts here.
    void reset();

    int size() const {
        return static_cast<int>(states_.size());
    }

    /// Modifiers carried over from the runtime this replaced rather than
    /// restarted -- every one is an LFO that didn't reset on the edit.
    int carried() const {
        return carried_;
    }

    /**
     * @brief Identity of the modifier list this was sized for.
     *
     * What ParamTable::layoutFingerprint is to the parameters: a table with a
     * different one puts different modifiers at the same indices, so state
     * kept here would be another LFO's phase.
     */
    std::uint64_t fingerprint() const {
        return fingerprint_;
    }

    /// Settle what this block is, before any modifier is advanced. On the
    /// audio thread, once per block.
    void beginBlock(const BlockInfo& block);

    /**
     * @brief Advance modifier @p index over the block beginBlock settled and publish its output.
     *
     * On the audio thread, from the table's resolution order. @p rate is
     * what its Rate parameter resolved to (a frequency or division ordinal,
     * per tempo sync); only the two kinds with a rate read it.
     */
    void advance(int index, const ParamTable& table, const LfoRate& rate);

    /**
     * @brief Hand modifier @p index the block its source just rendered.
     *
     * On the audio thread, after the source's ops run and before the next
     * block resolves. Only a follower does anything with it, so a caller can
     * offer a track's output to every modifier listening to it without
     * asking what kind each is. @p mono is the source's block downmixed to
     * one channel; detection happens here because the buffer is only valid
     * until the next block overwrites it.
     */
    void detectSource(int index, const ParamTable& table, std::span<const float> mono);

    /// Every modifier listening to track @p track. Off the audio thread:
    /// built at prepare and read by index on the block path.
    std::span<const int> listenersOf(magda::TrackId track) const;

    /// The tracks anything in this runtime listens to.
    std::span<const magda::TrackId> listenedTracks() const {
        return listened_;
    }

    /// What modifier @p index listens to its source for, so a note reaches
    /// note-waiting modifiers and a level reaches level-waiting ones. One
    /// listener list per track plus this to sort them, rather than three
    /// lists that could disagree about who is on which.
    static ModListen listensFor(int index, const ParamTable& table);

    /**
     * @brief Whether modifier @p index is driven by a track other than its own.
     *
     * Two kinds of listener take a trigger through different doors: one
     * living on the source hears its own notes and counts them (gate shuts
     * on the last one); one living elsewhere is following that track rather
     * than playing it, so the note-counting path refuses it and @ref trigger
     * is the way in, and note-off is ignored. Exposed because the executor
     * holds the tap and cannot otherwise tell the two apart.
     */
    static bool drivenFromElsewhere(int index, const ParamTable& table);

    /// What modifier @p index published this block, or the model's own
    /// value for one nothing has advanced.
    float value(int index) const;

    /// Output @p output of an extension modifier, or value() for -1 or a built-in kind.
    float value(int index, int output) const;

    /// Segments one modifier's shape holds per block; a busier block coarsens its last one.
    static constexpr int kMaxShapeSegments = 32;

    /**
     * @brief Modifier @p index's output across this block, in this block's samples.
     *
     * Filled for a note-triggered modifier, whose notes land inside the block. Empty where the
     * modifier holds value() for the whole block.
     */
    std::span<const ParamSegment> shape(int index) const;

    /**
     * @brief A note reaching modifier @p index at @p sample of @p block.
     *
     * Taken by the next advance, at that sample. One that arrives after the block resolved
     * lands at the same sample of the next one. A note-on waits out the modifier's start delay
     * first, and a note-off for the same @p key before then cancels it.
     */
    void queueNote(int index, const ParamTable& table, const BlockInfo& block, int sample,
                   ModNote note, int key = -1, float velocity = 1.0f);

    /// The scale a note of @p velocity (0 to 1) gives @p modifier's output.
    static float velocityScaleFor(const ParamModifier& modifier, float velocity);

    /// Where modifier @p index has got to, for read-back taps and tests.
    /// Null for an index this runtime does not have.
    const ModState* state(int index) const;

    /// Whether @p modifier has @p reading, one of ParamKey.hpp's negative indices.
    static bool hasReading(const ParamModifier& modifier, int reading);

    /// What the last advance left @p reading of modifier @p index at; zero for one switched off.
    float reading(int index, const ParamTable& table, int reading) const;

    /// The modifier at @p key, or -1. Off the audio thread: a scan, for a
    /// caller holding an address rather than an index.
    int indexOf(const ParamKey& key) const;

    /**
     * @brief A trigger from where the modifier lives.
     *
     * A note-on on the stream the modifier's own scope plays. Restarts the
     * phase and opens the gate where the modifier has one that its trigger
     * owns (a gated LFO, an envelope); a random walk restarts ungated, a
     * follower does neither.
     *
     * Refused when the modifier belongs to another track's monitor
     * (LfoSettings::skipNativeResync): a cross-track sidechain modifier
     * follows its source and must not be retriggered by whatever the track
     * it ducks happens to be playing.
     */
    void noteOn(int index, const ParamTable& table);

    /// The other half: the gate shuts when the last held note lifts.
    /// Refused on the same terms, or a gate only one half could reach would
    /// latch open on the first note it heard.
    void noteOff(int index, const ParamTable& table);

    /// Every held note at once, i.e. an all-notes-off. Refused on the same terms.
    void allNotesOff(int index, const ParamTable& table);

    /**
     * @brief A trigger from somewhere else.
     *
     * What the source track's level detector does to a cross-track
     * sidechain modifier -- the one path skipNativeResync does not refuse,
     * since it is the trigger the modifier exists to follow.
     *
     * @p forceZero publishes a zero for the trigger block so the device sees
     * the gap a gated retrigger would have left. Never for a level curve,
     * where zero output is full level and forcing one would pop the gain up
     * mid-duck.
     */
    void trigger(int index, const ParamTable& table, bool forceZero = true);

    /// Shut or open the gate directly, as an audio trigger does between
    /// hits. Ignored by kinds with no gate.
    void setGated(int index, const ParamTable& table, bool gated);

    /**
     * @brief Audio thread, after advance(): triggers a sample-accurate modifier where @p key
     *        crosses its threshold and plays the block again from those samples.
     *
     * @return whether its output changed, so what it drives has to resolve again.
     */
    bool playWithKey(int index, const ParamTable& table,
                     const juce::dsp::AudioBlock<const float>& key, int numSamples);

    /// Where LFO @p index's cycle was over the block it last advanced.
    magda::CurveClock curveClock(int index, const ParamTable& table) const;

  private:
    ModState* mutableState(int index);
    void advanceExtension(int index, ModState& state, const ParamModifier& modifier);

    /// Take what @p event says, now.
    void applyNote(int index, const ParamTable& table, const ModNoteEvent& event);

    /// Take every queued note at once, and the delayed starts due within @p numSamples, for a
    /// modifier that has no shape to put them in.
    void drainNotes(int index, const ParamTable& table, int numSamples);

    /// Advance a note-triggered modifier through its block, taking each note at its sample.
    float advanceShaped(int index, const ParamTable& table, const ParamModifier& modifier,
                        const LfoRate& rate);

    /// Advance modifier @p index over the whole block, or the stretch @p block names.
    float advanceOver(ModState& state, int index, const ParamTable& table,
                      const ParamModifier& modifier, const LfoRate& rate,
                      const sdk::ModBlock& block);

    void pushShape(int index, int startSample, float startValue, float endValue);

    /// Move the delayed starts due inside a block of @p numSamples into the note queue.
    static void releaseDelayed(ModState& state, int numSamples);

    /// Modifier @p modifier's start delay, in samples from @p sample of @p block.
    double startDelaySamples(const ParamModifier& modifier, const BlockInfo& block,
                             int sample) const;

    /// Work out which modifiers listen to which track, once per prepare.
    void buildListenerRouting(const ParamTable& table);

    /// Send @p state back to the top, whatever kind it is. @p fromZero is
    /// what a cross-track trigger asks for; only the envelope has anywhere
    /// to put it (an LFO's gap is a latch, a walk has none).
    static void restart(ModState& state, const ParamModifier& modifier, bool fromZero);

    /// Shared rather than owned outright, so an epoch being replaced and the
    /// one replacing it are the same LFO, not two copies. Only one epoch
    /// renders at a time, so there's one owner and no concurrent use to guard.
    std::vector<std::shared_ptr<ModState>> states_;

    /// What each modifier published this block. Filled by advance(), or by
    /// the table's own value for a kind with no engine yet.
    std::vector<float> values_;

    /// kMaxShapeSegments per modifier, and how many of each this block filled.
    std::vector<ParamSegment> shapes_;
    std::vector<int> shapeCounts_;

    /// The addresses the states are held at, for the carry and for indexOf.
    std::vector<ParamKey> keys_;
    std::vector<ModKind> kinds_;
    /// Each modifier's extension type, empty for a built-in kind.
    std::vector<juce::String> types_;
    /// Extension outputs: modifier i's are outputs_[outputOffsets_[i], outputOffsets_[i + 1]).
    std::vector<float> outputs_;
    std::vector<int> outputOffsets_;

    /// Which modifiers listen to which track: listeners_[listenerOffsets_[t],
    /// listenerOffsets_[t + 1]) listen to listened_[t]. One arena plus a
    /// parallel track list, since almost no project has a listening modifier
    /// at all and a map keyed by track would cost a lookup per block.
    std::vector<magda::TrackId> listened_;
    std::vector<int> listeners_;
    std::vector<int> listenerOffsets_;

    /// Room for one block of band-limited detection, shared by every
    /// follower since they run one at a time. Sized at prepare, so the block
    /// path never allocates.
    std::vector<float> detectScratch_;

    std::uint64_t fingerprint_ = 0;
    double sampleRate_ = 44100.0;
    ModTiming timing_;
    sdk::ModBlock modBlock_;
    int carried_ = 0;
};

}  // namespace magda::engine
