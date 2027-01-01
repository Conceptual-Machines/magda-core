// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <bitset>
#include <memory>
#include <optional>
#include <vector>

#include "core/DeviceInfo.hpp"
#include "core/DeviceUiContext.hpp"
#include "core/SelectionManager.hpp"
#include "custom_ui/RenderedDeviceQuery.hpp"

namespace magda::daw::audio {
class ArpeggiatorPlugin;
class MagdaDevice;
class MidiChordEnginePlugin;
class MidiStrumPlugin;
class OscilloscopePlugin;
class PolyStepSequencerPlugin;
class SpectrumAnalyzerPlugin;
class StepSequencerPlugin;
}  // namespace magda::daw::audio

namespace magda::daw::ui {

class ChordPanelContent;
class DeviceFaceplate;
class DrumGridUI;
class ImpulseResponseUI;
class LevelsUI;
class LinkableTextSlider;
class OscilloscopeUI;
class OscilloscopeTelemetrySource;
class PolyStepSequencerUI;
class PolySynthUI;
class FMUI;
class MateriaUI;
class NimbusUI;
class StruckInstrumentUI;
class SpectrumAnalyzerUI;
class SpectrumTelemetrySource;
class SamplerUI;
class GainEnvelopeUI;
class SpectralFxUI;
class SpectralFxTelemetrySource;
class StepSequencerUI;
class LevelsTelemetrySource;
class NimbusTelemetrySource;

}  // namespace magda::daw::ui

namespace magda {
class MidiNoteStrip;
}

namespace magda::daw::ui {

/**
 * @brief Manages all custom UI instances for a DeviceSlotComponent.
 *
 * This is a plain (non-JUCE-Component) manager class that owns the unique_ptrs
 * for all internal-device custom UIs.  DeviceSlotComponent owns one of these
 * and delegates creation / update to it.
 *
 * The manager calls parent->addAndMakeVisible() for whatever UI is created, so
 * the parent (DeviceSlotComponent) remains the JUCE owner of the child components.
 */
class DeviceCustomUIManager {
  public:
    // -------------------------------------------------------------------------
    // Callbacks provided by DeviceSlotComponent so the custom UIs can call back
    // -------------------------------------------------------------------------
    struct Callbacks {
        // Called when a parameter value changes (paramIndex, normalizedValue)
        std::function<void(int, float)> onParameterChanged;
        // Called when the layout needs updating (e.g. drum grid chains toggled)
        std::function<void()> onLayoutChanged;
        // Called when the mod panel should expand/select a mod
        std::function<void()> onExpandModPanel;
        // Called when the macro panel should expand/select a macro
        std::function<void()> onExpandMacroPanel;
        // Called to trigger a full updateParamModulation() on the parent
        std::function<void()> onParamModulationChanged;
        // Called to trigger updateModsPanel() on the parent
        std::function<void()> onUpdateModsPanel;
        // Called to trigger updateMacroPanel() on the parent
        std::function<void()> onUpdateMacroPanel;
        // Returns the current node path of the parent (queried at callback time, not capture time)
        std::function<magda::ChainNodePath()> getNodePath;
        // Optional live-plugin resolver for embedded device contexts that do
        // not have an AudioBridge-resolvable ChainNodePath, such as DrumGrid pad chains.
        // Optional stable UI context. If omitted, DeviceCustomUIManager creates
        // a BasicDeviceUiContext so migrations can adopt the context gradually.
        std::shared_ptr<magda::DeviceUiContext> deviceUiContext;
    };

    DeviceCustomUIManager();
    ~DeviceCustomUIManager();

    // -------------------------------------------------------------------------
    // Lifecycle
    // -------------------------------------------------------------------------

    /**
     * Create the appropriate custom UI for the given device and add it as a
     * visible child of @p parent.  Must be called once when the device slot is
     * constructed (or when updateFromDevice discovers a new internal device).
     */
    void create(const magda::DeviceInfo& device, juce::Component* parent,
                const Callbacks& callbacks);

    /**
     * Update the custom UI to reflect new device state (parameter values, etc.).
     */
    void update(const magda::DeviceInfo& device);

    /**
     * Push cached parameter values into lightweight controls without heavier
     * plugin-state reads such as waveforms or drum-pad chain snapshots.
     */
    void refreshParameterValues(const magda::DeviceInfo& device);

    /**
     * Set the chain path of the device this custom UI is bound to. Once set,
     * internal plugin lookups (Sampler, Faust, etc.) go through the
     * path rather than a bare DeviceId — required for section-scoped ids.
     * Callable repeatedly; latest value wins.
     *
     * Also re-binds the analyzer UIs (oscilloscope / spectrum): create() runs
     * before the slot knows its path, so those UIs are built while devicePath_
     * is still invalid and would otherwise never resolve their plugin.
     */
    void setDevicePath(const magda::ChainNodePath& path);

    // -------------------------------------------------------------------------
    // Queries
    // -------------------------------------------------------------------------

    /** Returns the single active custom UI component, or nullptr if none. */
    juce::Component* getActiveUI() const;
    /// What expanding into the arrangement lends: the sequencers' keyboard or grid alone, the
    /// whole faceplate for the rest (#3205).
    juce::Component* getExpandableUI() const;
    /// Controls the custom UI shows in the slot's header, right to left: an analyzer's gear and
    /// the spectrum's overlay picker.
    std::vector<juce::Component*> getHeaderControls() const;
    /// Takes back a part getExpandableUI() lent; false when it was the whole faceplate.
    bool expandablePartReturned();

    /**
     * Returns the linkable sliders for the currently active custom UI.
     * Returns an empty vector if no custom UI is active or the active UI has no linkable sliders.
     */
    std::vector<LinkableTextSlider*> getLinkableSliders() const;

    /**
     * Returns true if any custom UI has been created.
     * Used to decide whether to show the parameter grid or the custom UI.
     */
    bool hasAnyUI() const;

    /**
     * Returns true if any custom UI has been created, checking all known types.
     * Same as hasAnyUI() but explicit — kept for parity with old code patterns.
     */
    bool hasCustomUI() const {
        return hasAnyUI();
    }

    /** Preferred content width for layout calculations (matches old per-type if-chains). */
    int getPreferredContentWidth(int drumGridFallback = 0) const;
    /** The height a faceplate that gains from more room is designed for, 0 for the rest. */
    int getPreferredContentHeight() const;

    std::shared_ptr<magda::DeviceUiContext> getDeviceUiContext() const {
        return deviceUiContext_;
    }

    /// Whether a faceplate that polls a live device is bound to something other
    /// than what renders now: nothing yet, because the slot is built before the
    /// plan that holds the device, or an instance a rebuild retired (#2585).
    bool needsDeviceRebind() const;

    // Re-resolve path-bound plugin pointers for UIs that depend on a live
    // rendered device. Safe to call before the device exists.
    void refreshLivePluginBindings();

    // Invalidate the current UI context and clear live plugin bindings before
    // the owning slot is destroyed, removed, or rebound to another plugin.
    void detachFromLivePlugin();

    bool randomizeSequencerPattern(bool polyphonic);
    std::optional<bool> toggleSequencerStepRecording(bool polyphonic);
    void copySequencerPatternToClipboard(bool polyphonic);
    bool handleSequencerPatternExternalDrag(bool polyphonic, juce::Component* exportButton,
                                            juce::Component* dragOwner,
                                            const juce::MouseEvent& event);
    bool getSequencerStepRecordingState(bool polyphonic, int& position, int& maxSteps) const;
    void refreshArpeggiatorMidiActivity(magda::MidiNoteStrip& strip, int& lastNote) const;
    void refreshStrumMidiActivity(magda::MidiNoteStrip& strip, int& lastNote) const;
    void refreshStepSequencerMidiActivity(magda::MidiNoteStrip& strip, int& lastNote) const;
    void refreshPolyStepSequencerMidiActivity(magda::MidiNoteStrip& strip, int& lastNote) const;
    void refreshChordEngineMidiActivity(magda::MidiNoteStrip& strip,
                                        std::array<int, 32>& lastChordNotes,
                                        int& lastChordCount) const;
    void refreshSentNotes(magda::MidiNoteStrip& strip, std::bitset<128>& lastNotes) const;

    // Direct accessors needed by DeviceSlotComponent for setNodePath() and getDrumPad*()
    DrumGridUI* getDrumGridUI() const {
        return drumGridUI_.get();
    }

    ChordPanelContent* getChordEngineUI() const {
        return chordEngineUI_.get();
    }
    /// A step sequencer's time bend shown beside its controls, or hidden.
    void setSequencerTimeBendShown(bool shown);
    /// The sampler's zone list beside its faceplate (#3098).
    void setSamplerZonesShown(bool shown);
    /// The faceplate panels the sidebar hides (#3201): the first panel (FM's OPS, Poly Synth's
    /// OSC, Materia's VOICE), FM's matrix, and the visualisation (Halo's spectrum, Nimbus's grain
    /// cloud, Materia's modal response, a struck instrument's body), Convolution's OUTPUT, and a
    /// struck instrument's columns.
    void setFaceplatePanelsShown(const magda::DeviceInfo& device);
    void setDrumGridViewsShown(bool panelShown, bool chainShown);
    bool hasSamplerUI() const {
        return samplerUI_ != nullptr;
    }
    bool hasFMUI() const {
        return fmUI_ != nullptr;
    }
    bool hasPolySynthUI() const {
        return polySynthUI_ != nullptr;
    }
    bool hasHaloUI() const;
    bool hasNimbusUI() const {
        return nimbusUI_ != nullptr;
    }
    bool hasMateriaUI() const {
        return materiaUI_ != nullptr;
    }
    bool hasImpulseResponseUI() const {
        return impulseResponseUI_ != nullptr;
    }
    bool hasStruckUI() const {
        return struckUI_ != nullptr;
    }
    StepSequencerUI* getStepSequencerUI() const {
        return stepSequencerUI_.get();
    }
    PolyStepSequencerUI* getPolyStepSequencerUI() const {
        return polyStepSequencerUI_.get();
    }
    SamplerUI* getSamplerUI() const {
        return samplerUI_.get();
    }

  private:
    /// The sampler faceplate from the model's parameter values, which an edit from anywhere
    /// updates.
    void updateSamplerUI(const magda::DeviceInfo& device);
    void refreshSequencerState(const magda::DeviceInfo& device);
    // Hand the oscilloscope / spectrum / levels / Nimbus / Spectral FX faceplates their
    // telemetry source. The device-backed ones re-resolve on every read, so one
    // per UI is built and published once (#2585).
    void bindAnalyzerPlugins();
    // Re-point the faceplates that poll a live MAGDA device at whatever the
    // engine renders for this slot now (#2585).
    void bindDeviceFaceplates();
    // The MAGDA device the rendering engine holds for this slot, or the one
    // inside the slot's own plugin override. Empty for a hosted external plugin.
    std::shared_ptr<daw::audio::MagdaDevice> liveDevice() const;
    /// The faceplate registered for the device's plugin id, if one is (#3535).
    /// The device the engine renders at this slot, following its path.
    RenderedDeviceQuery queryRenderedDevice() const;
    bool createRegisteredFaceplate(const magda::DeviceInfo& device, juce::Component& parent,
                                   const Callbacks& callbacks);
    bool createSamplerUI(const magda::DeviceInfo& device, juce::Component& parent,
                         const Callbacks& callbacks);
    /// Show @p pad, the model's chain for @p padIndex, on the Drum Grid faceplate. Null clears it.
    void showPad(int padIndex, const magda::ChainInfo* pad);
    bool createDrumGridUI(const magda::DeviceInfo& device, juce::Component& parent,
                          const Callbacks& callbacks);
    bool createAnalyzerUI(const magda::DeviceInfo& device, juce::Component& parent);
    bool createMidiUtilityUI(const magda::DeviceInfo& device, juce::Component& parent,
                             const Callbacks& callbacks);
    bool createCustomInstrumentUI(const magda::DeviceInfo& device, juce::Component& parent,
                                  const Callbacks& callbacks);
    bool createSimpleEffectUI(const magda::DeviceInfo& device, juce::Component& parent,
                              const Callbacks& callbacks);
    bool createImpulseResponseUI(const magda::DeviceInfo& device, juce::Component& parent,
                                 const Callbacks& callbacks);
    juce::var executeCustomUiCommand(const juce::Identifier& command, const juce::var& arguments);
    juce::var executeSamplerCommand(const juce::Identifier& command, const juce::var& arguments);
    bool executeImpulseResponseLoadCommand(const juce::var& arguments);
    juce::var executeSequencerCommand(const juce::Identifier& command, const juce::var& arguments,
                                      bool polyphonic);

    // Path of the device this manager is bound to. Used by every internal
    // plugin lookup; the bare device.id is no longer sufficient under
    // section-scoped device ids.
    magda::ChainNodePath devicePath_;
    /// devicePath_ as the faceplate's query reads it: a copied query outliving this reads null.
    std::shared_ptr<magda::ChainNodePath> renderedPath_ = std::make_shared<magda::ChainNodePath>();
    std::shared_ptr<magda::DeviceUiContext> deviceUiContext_;
    /// Holds open the instance the raw device pointers below read (#2585).
    std::shared_ptr<daw::audio::MagdaDevice> boundDevice_;
    /// Which device the analyser faceplates last read their settings off.
    /// Compared only (#2663).
    const daw::audio::MagdaDevice* analyzerDevice_ = nullptr;
    std::shared_ptr<OscilloscopeTelemetrySource> oscilloscopeTelemetry_;
    std::shared_ptr<SpectrumTelemetrySource> spectrumTelemetry_;
    std::shared_ptr<LevelsTelemetrySource> levelsTelemetry_;
    std::shared_ptr<NimbusTelemetrySource> nimbusTelemetry_;
    std::shared_ptr<SpectralFxTelemetrySource> spectralFxTelemetry_;

    // Custom UI unique_ptrs
    std::unique_ptr<DeviceFaceplate> faceplate_;
    std::unique_ptr<SamplerUI> samplerUI_;
    std::unique_ptr<DrumGridUI> drumGridUI_;
    std::unique_ptr<PolySynthUI> polySynthUI_;
    std::unique_ptr<FMUI> fmUI_;
    std::unique_ptr<MateriaUI> materiaUI_;
    std::unique_ptr<NimbusUI> nimbusUI_;
    std::unique_ptr<StruckInstrumentUI> struckUI_;
    std::unique_ptr<GainEnvelopeUI> gainEnvelopeUI_;
    std::unique_ptr<SpectralFxUI> spectralFxUI_;
    std::unique_ptr<ImpulseResponseUI> impulseResponseUI_;
    std::unique_ptr<ChordPanelContent> chordEngineUI_;
    std::unique_ptr<StepSequencerUI> stepSequencerUI_;
    std::unique_ptr<PolyStepSequencerUI> polyStepSequencerUI_;
    std::unique_ptr<OscilloscopeUI> oscilloscopeUI_;
    std::unique_ptr<SpectrumAnalyzerUI> spectrumAnalyzerUI_;
    std::unique_ptr<LevelsUI> levelsUI_;

    // Plugin raw pointers for timer polling / setNodePath updates
    daw::audio::StepSequencerPlugin* stepSeqPlugin_ = nullptr;
    daw::audio::PolyStepSequencerPlugin* polyStepSeqPlugin_ = nullptr;
    daw::audio::MidiChordEnginePlugin* chordPlugin_ = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DeviceCustomUIManager)
};

}  // namespace magda::daw::ui
