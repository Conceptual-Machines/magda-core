// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/ParameterInfo.hpp"
#include "core/ParameterUtils.hpp"
#include "devices/keys/KeysTelemetry.hpp"
#include "plugins/MpeChannelState.hpp"
#include "plugins/compiled/CompiledFaustInterface.hpp"

// mydsp_poly (Faust's polyphonic voice allocator) and the single-voice dsp are
// forward-declared via their Faust base so the header doesn't pull in the Faust
// SDK; the .cpp owns them.
class dsp;
class dsp_poly;

namespace magda::daw::audio::compiled {

/**
 * @brief Shared base for the compiled-Faust polyphonic instruments (FM, the
 *        drum-machine voices, ...).
 *
 * Holds everything identical across these devices: the mydsp_poly voice engine,
 * the per-voice [idx:N] macro fan-out, MIDI-driven voice allocation, and the
 * output gain + safety limiter.
 *
 * Host slots are laid out as [voice macros ...][Gain]:
 *  - Voice macros (0 .. voiceSlotCount-1) map 1:1 to the dsp's [idx:N] zones and
 *    are fanned out to every voice each block. A concrete device defines them in
 *    voiceSlotInfos().
 *  - Gain (the single control slot) has no dsp zone; it is applied in C++.
 *
 * A concrete device is a thin subclass: it supplies the voice dsp factory, the
 * voice-macro table, the id prefix and the name strings, then calls
 * initInstrument() from its constructor.
 *
 * Note: this is a plain instrument - chord strumming / arpeggiation lives in the
 * standalone Strum MIDI effect (MidiStrumPlugin), which can drive this or any
 * other instrument.
 */
class MagdaCompiledPolyInstrument : public CompiledFaustDevice {
  public:
    MagdaCompiledPolyInstrument();
    ~MagdaCompiledPolyInstrument() override;

    void prepare(const DevicePrepareContext& context) override;
    void release() override;
    void reset() override;
    void process(DeviceProcessContext& context) override;

    DeviceProperties properties() const override {
        return {
            .pluginId = devicePluginId().toStdString(),
            .name = deviceName().toStdString(),
            .shortName = deviceShortName().toStdString(),
            .takesMidiInput = true,
            .takesAudioInput = false,
            .isSynth = true,
            .producesAudioWithoutInput = true,
        };
    }

    using HostSlotInfo = CompiledHostSlotInfo;

    enum VoiceMode { Poly = 0, Mono = 1, Legato = 2 };

    int voiceSlotCount() const {
        return static_cast<int>(voiceSlotInfos_.size());
    }
    // Where the control slots sit. The defaults put them after the voice macros
    // -- Gain always, then Voice Mode when the device supports mono/legato --
    // which is the layout slotInfos() composes for a drum voice. A device with
    // a panel of its own overrides slotInfos() and says where they went.
    virtual int gainSlot() const {
        return voiceSlotCount();
    }
    virtual int voiceModeSlot() const {
        return hasVoiceModes() ? voiceSlotCount() + 1 : -1;
    }
    int hostSlotCountValue() const {
        return static_cast<int>(hostSlotInfo_.size());
    }

    DeviceParameterHandle getSlotParameter(int slotIndex) const;
    float displayValueToNativeValue(int slotIndex, float displayValue) const;
    float nativeValueToDisplayValue(int slotIndex, float nativeValue) const;
    const HostSlotInfo& getSlotInfo(int slotIndex) const;

    // Monotonic note-on counter, bumped on every voice trigger. A device UI polls
    // it (on a timer) to flash a strike animation; RT-safe relaxed atomic.
    std::uint32_t strikePulse() const {
        return strikePulse_.load(std::memory_order_relaxed);
    }

    // ICompiledFaustPlugin
    int hostSlotCount() const override {
        return hostSlotCountValue();
    }
    const CompiledHostSlotInfo& hostSlotInfo(int slotIndex) const override {
        return getSlotInfo(slotIndex);
    }
    DeviceParameterHandle hostSlotParameter(int slotIndex) const override {
        return getSlotParameter(slotIndex);
    }
    juce::String hostSlotId(int slotIndex) const override {
        if (slotIndex < 0 || slotIndex >= hostSlotCountValue())
            return {};
        return juce::String(slotIdPrefix()) +
               hostSlotInfo_[static_cast<size_t>(slotIndex)].name.toLowerCase().replace(" ", "_");
    }
    float displayToNormalized(int slotIndex, float displayValue) const override {
        return displayValueToNativeValue(slotIndex, displayValue);
    }
    float normalizedToDisplay(int slotIndex, float normalizedValue) const override {
        return nativeValueToDisplayValue(slotIndex, normalizedValue);
    }

    /**
     * @brief One hit of a fresh voice at @p realSlotValues, gate held, mixed to mono.
     *
     * For a faceplate's preview, off the audio thread. The voice is its own, so nothing the
     * device renders with is touched; its class tables are the ones the device built.
     */
    std::vector<float> renderPreviewHit(const std::vector<float>& realSlotValues,
                                        int numSamples) const;
    double previewSampleRate() const {
        return sampleRate_;
    }

  protected:
    // ---- Hooks a concrete device implements -------------------------------
    // Allocate one single-voice dsp instance (e.g. `new MagdaKickDsp()`). The
    // base wraps it in mydsp_poly.
    virtual ::dsp* createVoiceDsp() const = 0;
    // The voice-macro slots, in [idx:0..N-1] order. Their count defines where
    // the Gain control slot begins. A device that overrides slotInfos()
    // outright has no use for this and returns nothing.
    virtual std::vector<HostSlotInfo> voiceSlotInfos() const {
        return {};
    }
    /// The whole slot table. The default is the voice macros followed by Gain,
    /// and Voice Mode where the device has one, which is what a struck voice
    /// wants. A device whose dsp pins controls the host does not own -- a synth
    /// with a filter section and its own output stage -- returns its own table
    /// and names the control slots through gainSlot() / voiceModeSlot().
    ///
    /// Any slot the dsp declares an [idx:N] for is fanned out to the voices;
    /// the rest are wrapper-only. Return -1 from gainSlot() when the dsp
    /// applies the output gain itself.
    virtual std::vector<HostSlotInfo> slotInfos() const;
    // Parameter-id prefix, e.g. "magda_kick_". Must be stable (it keys state).
    virtual const char* slotIdPrefix() const = 0;
    virtual juce::String devicePluginId() const = 0;
    virtual juce::String deviceName() const = 0;
    virtual juce::String deviceShortName() const {
        return deviceName();
    }
    // Voice-allocator size.
    virtual int numVoices() const {
        return 32;
    }
    // Override to add a Voice Mode (Poly/Mono/Legato) control slot, a dedicated
    // mono voice and glide. Default off (plain poly instrument).
    virtual bool hasVoiceModes() const {
        return false;
    }
    // The voice-macro slot carrying portamento Glide - forced to 0 on the poly
    // voices, driven on the mono voice. -1 if the dsp has no glide zone.
    virtual int glideVoiceSlot() const {
        return -1;
    }

    /**
     * @brief A stereo dsp run once over the summed voices, ahead of the Gain slot.
     *
     * Its [idx:N] controls read the same slots as the voices'. Null for none.
     */
    virtual ::dsp* createMixDsp() const {
        return nullptr;
    }
    // The 0..1 slot the sustain pedal (CC 64) also drives, whichever is higher;
    // -1 if the pedal does nothing.
    virtual int sustainSlot() const {
        return -1;
    }

    /// Reports each key held or ringing, and the pedal, after a block of @p numSamples. Audio
    /// thread.
    void reportKeys(devices::keys::KeysTelemetry& telemetry, int numSamples);

    // Concrete constructors call this once, after their config hooks are valid.
    void initInstrument();

  private:
    void buildHostParameters();
    void rebuildEngineState(int sampleRate);
    magda::ParameterInfo infoForSlot(int slotIndex) const;
    /// The slot's conversion domain, cached when the table was built. What the
    /// audio thread converts through: a ParameterInfo built per slot per block
    /// copies the slot's choice list, which allocates, and a synth fans out
    /// forty of them every callback.
    const magda::ParameterUtils::ParameterDomain& domainForSlot(int slotIndex) const;
    float slotRealValue(int slotIndex) const;

    // ---- Voice-mode (Mono/Legato/glide) handling, active only when
    //      hasVoiceModes() is true ----------------------------------------
    int readVoiceModeIndex() const;
    void resetAllVoices();
    /** @brief Writes a slot's real value to its zones, in the voices and the mix stage. */
    void writeSlotZones(int slot, float real);
    void setSustainPedal(float position);
    /** @brief Runs the mix stage over @p samples of scratchOut_, in place. */
    void runMixStage(int samples);
    void clearMixStage();
    // Mono/Legato note handling on the dedicated single voice. Returns true when
    // a one-sample gate edge is needed to retrigger (Mono only).
    bool handleMonoNoteOn(int note, int velocity, int channel, int mode);
    void handleMonoNoteOff(int note);
    // Releases EVERY poly voice currently sounding (or legato-targeting) the
    // given pitch. Used both before a re-trigger (one voice per pitch) and on
    // note-off. Unlike mydsp_poly::keyOff — which releases only the oldest
    // matching voice and logs "Playing pitch not found" to stderr when there is
    // none — this is a silent no-op for unmatched note-offs and self-heals
    // orphaned voices. Duplicate on/off streams for the same pitch are
    // legitimate (e.g. a freshly recorded clip playing back merged with the
    // still-monitored live input that fed it), so unbalanced deliveries must
    // never strand a sounding voice.
    void releasePolyVoicesForPitch(int pitch);
    /// keyOn, then the struck voice takes its channel and that channel's MPE dimensions.
    void strikePolyVoice(int channel, int pitch, int velocity);

    /// Let go of everything, in either voice mode. What an all-notes-off has
    /// to do: the note-offs for what is sounding are not coming.
    void releaseAllVoices();

    /// Whether this block would render silence and change nothing: every poly voice free, no
    /// MIDI arriving, and the output stage's limiter settled.
    bool isIdle(const DeviceProcessContext& context) const;

    /// Records what each voice was before a compute() call, so a voice the
    /// engine frees inside the window can be put back until the window closes.
    void snapshotVoiceStates();
    /// Folds one compute() call's voice levels into the open window.
    void foldVoiceLevels(int samples);
    /// Ends the window: a released voice whose level over the whole of it is
    /// under the engine's stop level goes back to the free pool.
    void closeVoiceLevelWindow();

    /// The stretch of the timeline a released voice's level is judged over.
    ///
    /// mydsp_poly frees a released voice inside compute() when the RMS of that
    /// one call is under VOICE_STOP_LEVEL, so which voice is free -- and
    /// therefore which voice the next note-on lands on, and what phase its
    /// oscillators are at -- was a function of how the host cut the render up.
    /// Judging the level over a fixed window of the timeline makes it a
    /// function of the render instead (#2436).
    ///
    /// 64 samples: the shortest window a host asks for today, so no voice is
    /// held longer than one already is at that buffer size.
    static constexpr std::int64_t kVoiceLevelWindowSamples = 64;

    /// One voice's level over the open window, and what it was before the last
    /// compute() call.
    struct VoiceLevel {
        double sumSquares = 0.0;
        int samples = 0;
        int noteBeforeCompute = 0;
    };
    std::vector<VoiceLevel> voiceLevels_;
    /// Samples rendered since prepare(), which is what the window grid counts.
    /// Never re-anchored on a transport edge: those are found per block, and a
    /// grid moved by one would be a grid the host's buffer size decides.
    std::int64_t renderPosition_ = 0;
    /// Takes the held-note stack's storage, off the audio thread.
    void reserveHeldNotes();
    /// One entry per MIDI pitch, which handleMonoNoteOn() keeps it to.
    static constexpr int kMaxHeldNotes = 128;

    std::unique_ptr<::dsp_poly> poly_;
    // Dedicated single voice for Mono/Legato (the poly allocator skips idle
    // voices, so it cannot be driven zone-only). Allocated only with voice modes.
    std::unique_ptr<::dsp> monoVoice_;
    /// The shared stage after the voices (createMixDsp()), with its zones by slot.
    std::unique_ptr<::dsp> mixDsp_;
    std::vector<std::vector<float*>> mixZonesBySlot_;
    juce::AudioBuffer<float> mixOut_;
    /// Samples since the mix stage was last above kMixStageFloor or fed by a voice.
    std::int64_t mixQuietSamples_ = 0;
    float mixWindowPeak_ = 0.0f;
    bool mixRinging_ = false;
    float sustainPedal_ = 0.0f;
    int numOutputs_ = 0;
    double sampleRate_ = 44100.0;

    // Mono voice's reserved freq/gain/gate zones + its copy of each voice-macro
    // zone (so glide etc. can be driven on it independently of the poly voices).
    float* monoFreqZone_ = nullptr;
    float* monoGainZone_ = nullptr;
    float* monoGateZone_ = nullptr;
    std::vector<float*> monoZonesBySlot_;
    // Every voice's pitch-bend zone, plus the mono voice's. Driven from the
    // wheel rather than from a slot: bend is a performance input, not a
    // parameter, and a dsp that declares no `bend` control simply has none.
    std::vector<float*> voiceBendZones_;
    float* monoBendZone_ = nullptr;
    float currentBend_ = 0.0f;

    /// One voice's per-note MPE inputs (`mpe_bend` in semitones, `timbre`, `pressure`), any of
    /// them null when the dsp declares none (#1569).
    struct ExpressionZones {
        float* bend = nullptr;
        float* timbre = nullptr;
        float* pressure = nullptr;
        void write(const MpeChannelState::Dimensions& dims) const;
    };
    /// Hands the voices on @p channel, and the mono voice when it plays from it, their
    /// channel's dimensions.
    void followMpeChannel(int channel);
    MpeChannelState mpeChannels_;
    /// Parallel to the allocator's voice table, with the channel each voice was struck on.
    std::vector<ExpressionZones> voiceExpression_;
    std::vector<int> voiceChannel_;
    /// The pitch each voice was struck at, which the allocator forgets on release, and the level
    /// reportKeys() last gave it.
    std::vector<int> voicePitch_;
    std::vector<float> voiceShownLevel_;
    ExpressionZones monoExpression_;
    int monoChannel_ = 1;

    struct HeldNote {
        int note = 0;
        float gain = 0.0f;
        int channel = 1;
    };
    std::vector<HeldNote> heldNotes_;
    // reset() may be called from the message thread (e.g. AudioBridge::
    // resetSynthsOnTrack after a record pass) while the audio thread is inside
    // compute()/keyOn()/keyOff(). Walking the Faust voice table from two
    // threads is a data race, so reset() only raises this flag and the flush
    // itself runs at the top of the next applyToBuffer() on the audio thread.
    std::atomic<bool> pendingVoiceFlush_{false};
    int lastVoiceMode_ = 0;
    // Transport play state from the previous block. On the playing->stopped edge
    // we flush all voices: clip playback doesn't send note-offs when the user
    // hits Stop mid-note, so the Faust voice would stay gated on and keep
    // sounding (the graph runs continuously for live monitoring).
    bool wasPlaying_ = false;

    // Voice macros only (0 .. voiceSlotCount-1): that control's zone in EVERY
    // voice (group=false), so a single host value fans out to all voices.
    std::vector<std::vector<float*>> voiceZonesBySlot_;
    /// The normalised value each slot's zones were last handed, and the bend the
    /// bend zones were; NaN until the next fan-out writes them.
    std::vector<float> fannedNormalized_;
    float fannedBend_ = 0.0f;

    std::vector<HostSlotInfo> voiceSlotInfos_;  // cached from the hook
    std::vector<HostSlotInfo> hostSlotInfo_;    // voice macros + Gain
    std::vector<magda::ParameterUtils::ParameterDomain> slotDomains_;
    // Individually allocated so every DeviceParameterHandle remains stable
    // even if the slot container is extended in a future migration.
    std::vector<std::unique_ptr<CompiledParameterValue>> hostParams_;

    float limEnv_ = 0.0f;  // output limiter peak envelope

    std::atomic<std::uint32_t> strikePulse_{0};  // note-on counter for UI strike flash

    juce::AudioBuffer<float> scratchOut_;
    std::vector<float*> outPtrs_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MagdaCompiledPolyInstrument)
};

}  // namespace magda::daw::audio::compiled
