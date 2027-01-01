// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "slot/DeviceCustomUIManager.hpp"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>

#include "audio/DeviceMeters.hpp"
#include "audio/plugins/ArpeggiatorPlugin.hpp"
#include "audio/plugins/DrumGridRoles.hpp"
#include "audio/plugins/GainEnvelopePlugin.hpp"
#include "audio/plugins/InternalPluginRegistry.hpp"
#include "audio/plugins/LevelsPlugin.hpp"
#include "audio/plugins/MagdaConvolutionPlugin.hpp"
#include "audio/plugins/MagdaSamplerPlugin.hpp"
#include "audio/plugins/MidiChordEnginePlugin.hpp"
#include "audio/plugins/MidiNoteDisplay.hpp"
#include "audio/plugins/MidiStrumPlugin.hpp"
#include "audio/plugins/OscilloscopePlugin.hpp"
#include "audio/plugins/PolyStepSequencerPlugin.hpp"
#include "audio/plugins/SpectralFxPlugin.hpp"
#include "audio/plugins/SpectrumAnalyzerPlugin.hpp"
#include "audio/plugins/StepSequencerPlugin.hpp"
#include "audio/plugins/compiled/CompiledPluginRegistry.hpp"
#include "audio/plugins/compiled/MagdaCompiledPolyInstrument.hpp"
#include "audio/plugins/compiled/MagdaPolySynthCompiledPlugin.hpp"
#include "audio/plugins/mutable/MutableCloudsPlugin.hpp"
#include "audio/sampling/SamplerModelEdits.hpp"
#include "compiled/CompiledPluginPresentation.hpp"
#include "core/ChainWalk.hpp"
#include "core/DeviceState.hpp"
#include "core/DeviceStateCommands.hpp"
#include "core/DrumGridPads.hpp"
#include "core/MidiFileWriter.hpp"
#include "core/PadCommands.hpp"
#include "core/PadSettings.hpp"
#include "core/PresetDrops.hpp"
#include "core/RackDevices.hpp"
#include "core/SelectionManager.hpp"
#include "core/StepPatternCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/UndoManager.hpp"
#include "custom_ui/DeviceTelemetrySources.hpp"
#include "custom_ui/FMUI.hpp"
#include "custom_ui/GainEnvelopeUI.hpp"
#include "custom_ui/HaloUI.hpp"
#include "custom_ui/ImpulseResponseUI.hpp"
#include "custom_ui/LevelsUI.hpp"
#include "custom_ui/MateriaUI.hpp"
#include "custom_ui/MonitorCorrectionUI.hpp"
#include "custom_ui/NimbusUI.hpp"
#include "custom_ui/OscilloscopeUI.hpp"
#include "custom_ui/PolyStepSequencerUI.hpp"
#include "custom_ui/PolySynthUI.hpp"
#include "custom_ui/SamplerUI.hpp"
#include "custom_ui/SpectralFxUI.hpp"
#include "custom_ui/SpectrumAnalyzerUI.hpp"
#include "custom_ui/StepSequencerUI.hpp"
#include "custom_ui/StruckInstrumentUI.hpp"
#include "custom_ui/TransientUI.hpp"
#include "drum_grid/DrumGridUI.hpp"
#include "engine/AudioEngine.hpp"
#include "engine/PluginService.hpp"
#include "media_db/ClapAudioEncoder.hpp"
#include "media_db/ClapTextEncoder.hpp"
#include "media_db/MediaDbContext.hpp"
#include "media_db/RobertaTokenizer.hpp"
#include "project/ProjectManager.hpp"
#include "slot/DeviceFaceplateRegistry.hpp"
#include "slot/StepSequencerClipExport.hpp"
#include "ui/components/common/LinkableTextSlider.hpp"
#include "ui/components/common/Toast.hpp"
#include "ui/components/mixer/MidiNoteStrip.hpp"
#include "ui/panels/content/ChordPanelContent.hpp"
#include "ui/panels/content/PluginBrowserContent.hpp"

namespace magda::daw::ui {

namespace {

const juce::Identifier kSamplerSetLoopEnabled{"samplerSetLoopEnabled"};
const juce::Identifier kSamplerSetRootNote{"samplerSetRootNote"};
const juce::Identifier kSamplerGetPlaybackPosition{"samplerGetPlaybackPosition"};
const juce::Identifier kSamplerLoadSample{"samplerLoadSample"};
const juce::Identifier kImpulseResponseLoadFile{"impulseResponseLoadFile"};
const juce::Identifier kStepSequencerRandomizePattern{"stepSequencerRandomizePattern"};
const juce::Identifier kPolyStepSequencerRandomizePattern{"polyStepSequencerRandomizePattern"};
const juce::Identifier kStepSequencerGetStepRecording{"stepSequencerGetStepRecording"};
const juce::Identifier kPolyStepSequencerGetStepRecording{"polyStepSequencerGetStepRecording"};
const juce::Identifier kStepSequencerSetStepRecording{"stepSequencerSetStepRecording"};
const juce::Identifier kPolyStepSequencerSetStepRecording{"polyStepSequencerSetStepRecording"};

struct RolePrompt {
    const char* roleId;
    const char* prompt;
};

constexpr std::array<RolePrompt, 20> kDrumRolePrompts{{
    {"kick", "kick drum"},
    {"kick", "bass drum"},
    {"snare", "snare drum"},
    {"snare-rim", "snare rimshot"},
    {"clap", "hand clap drum sample"},
    {"hh-closed", "closed hi hat"},
    {"hh-closed", "tight closed hihat"},
    {"hh-open", "open hi hat"},
    {"hh-pedal", "pedal hi hat"},
    {"ride", "ride cymbal"},
    {"ride-bell", "ride cymbal bell"},
    {"crash", "crash cymbal"},
    {"tom-high", "high tom drum"},
    {"tom-mid", "mid tom drum"},
    {"tom-low", "low tom floor tom"},
    {"perc-1", "percussion drum hit"},
    {"perc-2", "conga bongo percussion"},
    {"perc-3", "shaker tambourine percussion"},
    {"perc-4", "cowbell percussion"},
    {"perc-4", "woodblock percussion"},
}};

struct CachedRoleEmbedding {
    juce::String roleId;
    std::vector<float> embedding;
};

std::optional<std::vector<float>> loadMono48kRegion(const juce::File& file, double startSeconds,
                                                    double endSeconds) {
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
    if (!reader || reader->lengthInSamples <= 0 || reader->numChannels < 1 ||
        reader->sampleRate <= 0.0) {
        return std::nullopt;
    }

    const int srcSr = static_cast<int>(reader->sampleRate);
    const int srcChannels = static_cast<int>(reader->numChannels);
    const auto fullLen = reader->lengthInSamples;
    const auto startSample = juce::jlimit<juce::int64>(
        0, fullLen - 1, static_cast<juce::int64>(std::floor(startSeconds * srcSr)));

    juce::int64 endSample = fullLen;
    if (endSeconds > startSeconds) {
        endSample = juce::jlimit<juce::int64>(
            startSample + 1, fullLen, static_cast<juce::int64>(std::ceil(endSeconds * srcSr)));
    }

    const auto regionLen64 = endSample - startSample;
    if (regionLen64 <= 0 || regionLen64 > std::numeric_limits<int>::max()) {
        return std::nullopt;
    }
    const int regionLen = static_cast<int>(regionLen64);

    juce::AudioBuffer<float> multi(srcChannels, regionLen);
    multi.clear();
    reader->read(&multi, 0, regionLen, startSample, true, true);

    std::vector<float> mono(static_cast<size_t>(regionLen), 0.0F);
    const float gain = 1.0F / static_cast<float>(srcChannels);
    for (int ch = 0; ch < srcChannels; ++ch) {
        const float* src = multi.getReadPointer(ch);
        for (int i = 0; i < regionLen; ++i)
            mono[static_cast<size_t>(i)] += src[i] * gain;
    }

    if (srcSr == 48000)
        return mono;

    const double ratio = static_cast<double>(srcSr) / 48000.0;
    const int dstLen = std::max(1, static_cast<int>(static_cast<double>(regionLen) / ratio));
    std::vector<float> dst(static_cast<size_t>(dstLen), 0.0F);
    juce::LagrangeInterpolator interp;
    interp.process(ratio, mono.data(), dst.data(), dstLen);
    return dst;
}

float dotProduct(const std::vector<float>& a, const std::vector<float>& b) {
    const auto n = std::min(a.size(), b.size());
    float sum = 0.0F;
    for (size_t i = 0; i < n; ++i)
        sum += a[i] * b[i];
    return sum;
}

std::vector<CachedRoleEmbedding> roleTextEmbeddings(magda::media::ClapTextEncoder& textEncoder,
                                                    magda::media::RobertaTokenizer& tokenizer) {
    static std::mutex cacheMutex;
    static const magda::media::ClapTextEncoder* cachedTextEncoder = nullptr;
    static const magda::media::RobertaTokenizer* cachedTokenizer = nullptr;
    static std::vector<CachedRoleEmbedding> cached;

    std::scoped_lock lock(cacheMutex);
    if (cachedTextEncoder == &textEncoder && cachedTokenizer == &tokenizer && !cached.empty())
        return cached;

    std::vector<CachedRoleEmbedding> next;
    next.reserve(kDrumRolePrompts.size());
    for (const auto& prompt : kDrumRolePrompts) {
        auto encoded = tokenizer.encode(prompt.prompt);
        next.push_back(
            {prompt.roleId, textEncoder.embedTokens(encoded.inputIds, encoded.attentionMask)});
    }

    cachedTextEncoder = &textEncoder;
    cachedTokenizer = &tokenizer;
    cached = std::move(next);
    return cached;
}

struct RoleAnalysisResult {
    bool ok = false;
    juce::String roleId;
    float score = 0.0F;
    juce::String error;
};

RoleAnalysisResult classifyDrumRole(const juce::File& file, double startSeconds, double endSeconds,
                                    magda::media::ClapAudioEncoder& audioEncoder,
                                    magda::media::ClapTextEncoder& textEncoder,
                                    magda::media::RobertaTokenizer& tokenizer) {
    try {
        auto mono = loadMono48kRegion(file, startSeconds, endSeconds);
        if (!mono || mono->empty())
            return {false, {}, 0.0F, "Could not read the pad sample."};

        auto audioEmbedding = audioEncoder.embed(mono->data(), static_cast<int>(mono->size()));
        if (audioEmbedding.empty())
            return {false, {}, 0.0F, "The sample analyzer returned an empty embedding."};

        auto roleEmbeddings = roleTextEmbeddings(textEncoder, tokenizer);
        juce::String bestRole;
        float bestScore = -1.0F;
        for (const auto& role : roleEmbeddings) {
            const float score = dotProduct(audioEmbedding, role.embedding);
            if (score > bestScore) {
                bestScore = score;
                bestRole = role.roleId;
            }
        }

        if (bestRole.isEmpty())
            return {false, {}, 0.0F, "Could not infer a drum role for this sample."};

        return {true, bestRole, bestScore, {}};
    } catch (const std::exception& e) {
        return {false, {}, 0.0F, juce::String("Sample role analysis failed: ") + e.what()};
    }
}

bool isDrumGridPluginId(const juce::String& pluginId) {
    return pluginId.equalsIgnoreCase("drumgrid");
}

bool isInstrumentDrop(const juce::DynamicObject& obj) {
    if (obj.hasProperty("browserIsInstrument"))
        return static_cast<bool>(obj.getProperty("browserIsInstrument"));
    return static_cast<bool>(obj.getProperty("isInstrument"));
}

bool isMidiFxDrop(const juce::DynamicObject& obj) {
    return obj.getProperty("categoryOverride").toString().equalsIgnoreCase("MIDI FX") ||
           obj.getProperty("subcategory").toString().equalsIgnoreCase("MIDI") ||
           obj.getProperty("rawSubcategory").toString().equalsIgnoreCase("MIDI");
}

bool isMidiFxPlugin(const PluginBrowserInfo& plugin) {
    return plugin.categoryOverride.equalsIgnoreCase("MIDI FX") ||
           plugin.subcategory.equalsIgnoreCase("MIDI");
}

bool isMidiFxPlugin(const juce::PluginDescription& desc) {
    return desc.category.equalsIgnoreCase("MIDI");
}

template <typename Plugin>
void refreshSingleNoteStripFromPlugin(Plugin* plugin, magda::MidiNoteStrip& strip, int& lastNote) {
    if (plugin == nullptr)
        return;

    const int note = plugin->midiOutNote_.load(std::memory_order_relaxed);
    const int vel = plugin->midiOutVelocity_.load(std::memory_order_relaxed);
    if (note != lastNote) {
        if (lastNote >= 0)
            strip.clearNote(lastNote);
        lastNote = note;
    }
    if (note >= 0)
        strip.setNote(note, vel);
}

bool pluginDescriptionMatchesDrop(const juce::PluginDescription& desc, const juce::String& fileOrId,
                                  const juce::String& uniqueId) {
    return desc.fileOrIdentifier == fileOrId ||
           (uniqueId.isNotEmpty() &&
            (desc.createIdentifierString() == uniqueId || juce::String(desc.uniqueId) == uniqueId));
}

class CallbackDeviceParameterController final : public magda::DeviceParameterController {
  public:
    CallbackDeviceParameterController(magda::DeviceInfo device,
                                      std::function<void(int, float)> onParameterChanged)
        : device_(std::move(device)), onParameterChanged_(std::move(onParameterChanged)) {}

    std::vector<magda::ParameterInfo> parameters() const override {
        return device_.parameters;
    }

    const magda::ParameterInfo* findParameterByIndex(int paramIndex) const override {
        return device_.findParameterByIndex(paramIndex);
    }

    void setParameterNormalised(int paramIndex, float value) override {
        if (onParameterChanged_)
            onParameterChanged_(paramIndex, value);
    }

    void setDevice(magda::DeviceInfo device) {
        device_ = std::move(device);
    }

  private:
    magda::DeviceInfo device_;
    std::function<void(int, float)> onParameterChanged_;
};

class CallbackDeviceCommandController final : public magda::DeviceCommandController {
  public:
    explicit CallbackDeviceCommandController(
        std::function<juce::var(const juce::Identifier&, const juce::var&)> execute)
        : execute_(std::move(execute)) {}

    juce::var executeCommand(const juce::Identifier& command, const juce::var& arguments) override {
        return execute_ ? execute_(command, arguments) : juce::var{};
    }

  private:
    std::function<juce::var(const juce::Identifier&, const juce::var&)> execute_;
};

void writeParameterChange(const DeviceCustomUIManager::Callbacks& callbacks, int paramIndex,
                          float value) {
    if (callbacks.deviceUiContext != nullptr) {
        if (!callbacks.deviceUiContext->isValid())
            return;
        if (auto* parameters = callbacks.deviceUiContext->parameters()) {
            parameters->setParameterNormalised(paramIndex, value);
            return;
        }
    }

    // A custom context may be valid but intentionally omit a parameter
    // controller; keep the slot callback as the fallback write path.
    if (callbacks.onParameterChanged)
        callbacks.onParameterChanged(paramIndex, value);
}

juce::var executeDeviceCommand(const DeviceCustomUIManager::Callbacks& callbacks,
                               const juce::Identifier& command, const juce::var& arguments = {}) {
    if (callbacks.deviceUiContext != nullptr) {
        if (!callbacks.deviceUiContext->isValid())
            return {};
        if (auto* commands = callbacks.deviceUiContext->commands())
            return commands->executeCommand(command, arguments);
    }

    return {};
}

template <typename Ui>
void forwardParameterChanges(Ui& ui, const DeviceCustomUIManager::Callbacks& callbacks) {
    ui.onParameterChanged = [cb = callbacks](int paramIndex, float value) {
        writeParameterChange(cb, paramIndex, value);
    };
}

magda::PluginFormat pluginFormatFromDescription(const juce::PluginDescription& desc) {
    return magda::pluginFormatFromName(desc.pluginFormatName);
}

/// The device an internal plugin id names.
///
/// Both registries, because a compiled device (the drum voices, the Faust FX)
/// is not in the internal one: asking only there would have every compiled pad
/// voice arrive as an effect, and an effect does not replace the pad.
magda::DeviceInfo internalPadDevice(const juce::String& pluginId, const juce::String& displayName) {
    magda::DeviceInfo device;
    device.pluginId = pluginId;
    device.name = displayName.isNotEmpty() ? displayName : pluginId;
    device.format = magda::PluginFormat::Internal;

    if (const auto* compiledSpec = daw::audio::compiled::findCompiledPluginSpec(pluginId)) {
        if (compiledSpec->pluginId != nullptr)
            device.pluginId = compiledSpec->pluginId;
        if (displayName.isEmpty() && compiledSpec->displayName != nullptr)
            device.name = compiledSpec->displayName;
        device.isInstrument = compiledSpec->isInstrument;
    } else if (const auto* spec = daw::audio::findInternalPluginSpec(pluginId)) {
        if (spec->pluginId != nullptr)
            device.pluginId = spec->pluginId;
        if (displayName.isEmpty() && spec->displayName != nullptr)
            device.name = spec->displayName;
        device.isInstrument = spec->isInstrument;
    }

    device.deviceType =
        device.isInstrument ? magda::DeviceType::Instrument : magda::DeviceType::Effect;
    return device;
}

/// The device a scanned external plugin names.
magda::DeviceInfo externalPadDevice(const juce::PluginDescription& desc) {
    magda::DeviceInfo device;
    device.name = desc.name;
    device.manufacturer = desc.manufacturerName;
    device.uniqueId = desc.createIdentifierString();
    device.pluginId = device.uniqueId;
    device.fileOrIdentifier = desc.fileOrIdentifier;
    device.format = pluginFormatFromDescription(desc);
    device.isInstrument = desc.isInstrument;
    device.deviceType =
        device.isInstrument ? magda::DeviceType::Instrument : magda::DeviceType::Effect;
    return device;
}

}  // namespace

DeviceCustomUIManager::DeviceCustomUIManager() = default;
DeviceCustomUIManager::~DeviceCustomUIManager() {
    detachFromLivePlugin();
}

// =============================================================================
// Queries
// =============================================================================

juce::Component* DeviceCustomUIManager::getActiveUI() const {
    if (faceplate_)
        return faceplate_.get();
    if (samplerUI_)
        return samplerUI_.get();
    if (drumGridUI_)
        return drumGridUI_.get();
    if (polySynthUI_)
        return polySynthUI_.get();
    if (fmUI_)
        return fmUI_.get();
    if (materiaUI_)
        return materiaUI_.get();
    if (nimbusUI_)
        return nimbusUI_.get();
    if (struckUI_)
        return struckUI_.get();
    if (gainEnvelopeUI_)
        return gainEnvelopeUI_.get();
    if (spectralFxUI_)
        return spectralFxUI_.get();
    if (impulseResponseUI_)
        return impulseResponseUI_.get();
    if (chordEngineUI_)
        return chordEngineUI_.get();
    if (stepSequencerUI_)
        return stepSequencerUI_.get();
    if (polyStepSequencerUI_)
        return polyStepSequencerUI_.get();
    if (oscilloscopeUI_)
        return oscilloscopeUI_.get();
    if (spectrumAnalyzerUI_)
        return spectrumAnalyzerUI_.get();
    if (levelsUI_)
        return levelsUI_.get();
    return nullptr;
}

std::vector<LinkableTextSlider*> DeviceCustomUIManager::getLinkableSliders() const {
    if (faceplate_)
        return faceplate_->getLinkableSliders();
    if (polySynthUI_)
        return polySynthUI_->getLinkableSliders();
    if (fmUI_)
        return fmUI_->getLinkableSliders();
    if (materiaUI_)
        return materiaUI_->getLinkableSliders();
    if (nimbusUI_)
        return nimbusUI_->getLinkableSliders();
    if (struckUI_)
        return struckUI_->getLinkableSliders();
    if (gainEnvelopeUI_)
        return gainEnvelopeUI_->getLinkableSliders();
    if (spectralFxUI_)
        return spectralFxUI_->getLinkableSliders();
    if (impulseResponseUI_)
        return impulseResponseUI_->getLinkableSliders();
    if (samplerUI_)
        return samplerUI_->getLinkableSliders();
    if (stepSequencerUI_)
        return stepSequencerUI_->getLinkableSliders();
    if (polyStepSequencerUI_)
        return polyStepSequencerUI_->getLinkableSliders();
    return {};
}

bool DeviceCustomUIManager::hasAnyUI() const {
    return faceplate_ || samplerUI_ || drumGridUI_ || polySynthUI_ || fmUI_ || materiaUI_ ||
           nimbusUI_ || struckUI_ || impulseResponseUI_ || gainEnvelopeUI_ || spectralFxUI_ ||
           chordEngineUI_ || stepSequencerUI_ || polyStepSequencerUI_ || oscilloscopeUI_ ||
           spectrumAnalyzerUI_ || levelsUI_;
}

bool DeviceCustomUIManager::hasHaloUI() const {
    return dynamic_cast<const HaloUI*>(faceplate_.get()) != nullptr;
}

int DeviceCustomUIManager::getPreferredContentWidth(int drumGridFallback) const {
    if (faceplate_)
        return faceplate_->preferredWidth();
    if (polySynthUI_)
        return polySynthUI_->preferredWidth();
    if (fmUI_)
        return fmUI_->preferredWidth();
    if (materiaUI_)
        return materiaUI_->preferredWidth();
    if (nimbusUI_)
        return nimbusUI_->preferredWidth();
    if (struckUI_)
        return struckUI_->preferredContentWidth();
    if (gainEnvelopeUI_)
        return gainEnvelopeUI_->preferredWidth();
    if (spectralFxUI_)
        return 520;  // spectrogram + six-control row
    if (impulseResponseUI_)
        return impulseResponseUI_->preferredWidth();
    if (stepSequencerUI_)
        return stepSequencerUI_->preferredWidth();
    if (polyStepSequencerUI_)
        return polyStepSequencerUI_->preferredWidth();
    if (oscilloscopeUI_)
        return 500;
    if (spectrumAnalyzerUI_)
        return 500;
    if (levelsUI_)
        return 460;
    if (chordEngineUI_)
        return 960;  // four suggestion columns between the chord and key columns
    if (samplerUI_)
        return samplerUI_->preferredWidth();
    if (drumGridUI_)
        return drumGridFallback;
    return 0;
}

std::vector<juce::Component*> DeviceCustomUIManager::getHeaderControls() const {
    if (oscilloscopeUI_ != nullptr)
        return oscilloscopeUI_->headerControls();
    if (spectrumAnalyzerUI_ == nullptr)
        return {};
    auto controls = spectrumAnalyzerUI_->headerControls();
    return {controls[1], controls[0]};
}

juce::Component* DeviceCustomUIManager::getExpandableUI() const {
    if (faceplate_) {
        auto* part = faceplate_->expandablePart();
        return part != nullptr ? part : faceplate_.get();
    }
    // The sequencers lend their steps or their time bend, whichever is out.
    if (stepSequencerUI_) {
        auto* lent = stepSequencerUI_->lentPart();
        return lent != nullptr ? lent : &stepSequencerUI_->expandablePart();
    }
    if (polyStepSequencerUI_) {
        auto* lent = polyStepSequencerUI_->lentPart();
        return lent != nullptr ? lent : &polyStepSequencerUI_->expandablePart();
    }
    if (samplerUI_ && !samplerUI_->isExpandable())
        return nullptr;
    return getActiveUI();
}

bool DeviceCustomUIManager::expandablePartReturned() {
    if (faceplate_) {
        if (faceplate_->expandablePart() == nullptr)
            return false;
        faceplate_->expandablePartReturned();
        return true;
    }
    if (stepSequencerUI_)
        stepSequencerUI_->expandablePartReturned();
    else if (polyStepSequencerUI_)
        polyStepSequencerUI_->expandablePartReturned();
    else
        return samplerUI_ != nullptr && samplerUI_->expandablePartReturned();
    return true;
}

int DeviceCustomUIManager::getPreferredContentHeight() const {
    if (faceplate_)
        return faceplate_->preferredHeight();
    if (stepSequencerUI_)
        return StepSequencerUI::preferredHeight();
    if (polyStepSequencerUI_)
        return PolyStepSequencerUI::preferredHeight();
    return 0;
}

std::shared_ptr<daw::audio::MagdaDevice> DeviceCustomUIManager::liveDevice() const {
    if (auto* audioEngine = magda::TrackManager::getInstance().getAudioEngine())
        return audioEngine->renderedDevice(devicePath_);

    return {};
}

bool DeviceCustomUIManager::randomizeSequencerPattern(bool polyphonic) {
    if (deviceUiContext_ == nullptr || !deviceUiContext_->isValid())
        return false;
    auto* commands = deviceUiContext_->commands();
    if (commands == nullptr)
        return false;
    return static_cast<bool>(commands->executeCommand(
        polyphonic ? kPolyStepSequencerRandomizePattern : kStepSequencerRandomizePattern));
}

std::optional<bool> DeviceCustomUIManager::toggleSequencerStepRecording(bool polyphonic) {
    if (deviceUiContext_ == nullptr || !deviceUiContext_->isValid())
        return std::nullopt;
    auto* commands = deviceUiContext_->commands();
    if (commands == nullptr)
        return std::nullopt;

    const auto getCommand =
        polyphonic ? kPolyStepSequencerGetStepRecording : kStepSequencerGetStepRecording;
    const auto setCommand =
        polyphonic ? kPolyStepSequencerSetStepRecording : kStepSequencerSetStepRecording;
    const bool enabled = !static_cast<bool>(commands->executeCommand(getCommand));
    return static_cast<bool>(commands->executeCommand(setCommand, enabled))
               ? std::optional<bool>{enabled}
               : std::nullopt;
}

void DeviceCustomUIManager::copySequencerPatternToClipboard(bool polyphonic) {
    // Clipboard/export gestures read the pattern from the MODEL (#2313), so
    // they need the device's path rather than a live plugin.
    if (polyphonic)
        copyPolyStepSequencerPatternToClipboard(devicePath_);
    else
        copyStepSequencerPatternToClipboard(devicePath_);
}

bool DeviceCustomUIManager::handleSequencerPatternExternalDrag(bool polyphonic,
                                                               juce::Component* exportButton,
                                                               juce::Component* dragOwner,
                                                               const juce::MouseEvent& event) {
    if (polyphonic) {
        return handlePolyStepSequencerPatternExternalDrag(devicePath_, exportButton, dragOwner,
                                                          event);
    }

    return handleStepSequencerPatternExternalDrag(devicePath_, exportButton, dragOwner, event);
}

bool DeviceCustomUIManager::getSequencerStepRecordingState(bool polyphonic, int& position,
                                                           int& maxSteps) const {
    const auto getCommand =
        polyphonic ? kPolyStepSequencerGetStepRecording : kStepSequencerGetStepRecording;
    bool commandHandled = false;
    if (deviceUiContext_ != nullptr && deviceUiContext_->isValid()) {
        if (auto* commands = deviceUiContext_->commands()) {
            commandHandled = true;
            if (!static_cast<bool>(commands->executeCommand(getCommand)))
                return false;
        }
    }

    // Position and range are display-only details that are not part of the
    // command mutation surface. The recorder's position is the device's; how
    // many steps there are to fill is the model's.
    if (polyphonic) {
        if (polyStepSeqPlugin_ == nullptr ||
            (!commandHandled && !polyStepSeqPlugin_->isStepRecording()))
            return false;
        position = polyStepSeqPlugin_->stepRecordPosition_.load(std::memory_order_relaxed);
        maxSteps = magda::currentPolyPattern(devicePath_).playingLength();
        return true;
    }

    if (stepSeqPlugin_ == nullptr || (!commandHandled && !stepSeqPlugin_->isStepRecording()))
        return false;
    position = stepSeqPlugin_->stepRecordPosition_.load(std::memory_order_relaxed);
    maxSteps = magda::currentMonoPattern(devicePath_).playingLength();
    return true;
}

void DeviceCustomUIManager::refreshArpeggiatorMidiActivity(magda::MidiNoteStrip& strip,
                                                           int& lastNote) const {
    // The arpeggiator draws on the param grid, so no faceplate here binds it; look it up.
    const auto device = liveDevice();
    refreshSingleNoteStripFromPlugin(dynamic_cast<daw::audio::ArpeggiatorPlugin*>(device.get()),
                                     strip, lastNote);
}

void DeviceCustomUIManager::refreshStrumMidiActivity(magda::MidiNoteStrip& strip,
                                                     int& lastNote) const {
    // The strum draws on the param grid, so no faceplate here binds it; look it up.
    const auto device = liveDevice();
    refreshSingleNoteStripFromPlugin(dynamic_cast<daw::audio::MidiStrumPlugin*>(device.get()),
                                     strip, lastNote);
}

void DeviceCustomUIManager::refreshStepSequencerMidiActivity(magda::MidiNoteStrip& strip,
                                                             int& lastNote) const {
    refreshSingleNoteStripFromPlugin(stepSeqPlugin_, strip, lastNote);
}

void DeviceCustomUIManager::refreshPolyStepSequencerMidiActivity(magda::MidiNoteStrip& strip,
                                                                 int& lastNote) const {
    refreshSingleNoteStripFromPlugin(polyStepSeqPlugin_, strip, lastNote);
}

void DeviceCustomUIManager::refreshChordEngineMidiActivity(magda::MidiNoteStrip& strip,
                                                           std::array<int, 32>& lastChordNotes,
                                                           int& lastChordCount) const {
    if (chordPlugin_ == nullptr)
        return;

    const int count = chordPlugin_->getHeldNoteCount();
    for (int i = 0; i < lastChordCount; ++i)
        strip.clearNote(lastChordNotes[static_cast<size_t>(i)]);

    for (int i = 0; i < count && i < static_cast<int>(lastChordNotes.size()); ++i) {
        const int note = chordPlugin_->getHeldNote(i);
        lastChordNotes[static_cast<size_t>(i)] = note;
        strip.setNote(note, 100);
    }
    lastChordCount = count;
}

void DeviceCustomUIManager::refreshSentNotes(magda::MidiNoteStrip& strip,
                                             std::bitset<128>& lastNotes) const {
    const auto device = liveDevice();
    auto* midiDevice = dynamic_cast<daw::audio::MidiMagdaDevice*>(device.get());
    auto* display = midiDevice != nullptr ? midiDevice->noteDisplay() : nullptr;
    const auto velocities = display != nullptr ? display->poll() : std::array<std::uint8_t, 128>{};
    for (std::size_t note = 0; note < velocities.size(); ++note) {
        const bool lit = velocities[note] > 0;
        if (lit || lastNotes[note])
            strip.setNote(static_cast<int>(note), velocities[note]);
        lastNotes[note] = lit;
    }
}

namespace {
/// What an import made of @p file, for a toast: its zones, or why none, and what it left out.
juce::String instrumentImportSummary(const juce::File& file,
                                     const sampler_import::Instrument& imported) {
    const auto name = file.getFileName();
    if (imported.error.isNotEmpty())
        return "Could not import " + name + ": " + imported.error;
    auto summary = "Imported " + name + ": " + juce::String(imported.zones.size()) +
                   (imported.zones.size() == 1 ? " zone" : " zones");
    if (imported.dropped.isEmpty())
        return summary;
    constexpr int kListed = 4;
    juce::StringArray listed(imported.dropped);
    if (listed.size() > kListed) {
        const auto more = listed.size() - kListed;
        listed.removeRange(kListed, more);
        listed.add(juce::String(more) + " more");
    }
    return summary + ". Not imported: " + listed.joinIntoString(", ");
}

/// The live sampler's zones into the faceplate (#3098); a map it already shows is skipped.
void pushSamplerZones(SamplerUI& ui, const daw::audio::MagdaSamplerPlugin& sampler) {
    const auto& map = sampler.zoneMap();
    std::vector<SamplerUI::ZoneView> zones;
    for (const auto& zone : map.zones)
        zones.push_back({zone.settings, zone.audio});
    ui.setZones(std::move(zones), sampler.hasZoneList(), map.generation);
}
}  // namespace

void DeviceCustomUIManager::updateSamplerUI(const magda::DeviceInfo& device) {
    float attack = 0.001f, decay = 0.1f, sustain = 1.0f, release = 0.1f;
    float pitch = 0.0f, fine = 0.0f, level = 0.0f;
    float sampleStart = 0.0f, sampleEnd = 0.0f;
    float loopStart = 0.0f, loopEnd = 0.0f;
    float velAmount = 1.0f;
    float voiceMode = 0.0f, glide = 0.0f;
    float pitchAttack = 0.001f, pitchDecay = 0.2f, pitchSustain = 0.0f, pitchRelease = 0.1f;
    float pitchAmount = 0.0f;
    bool loopEnabled = false;
    int rootNote = 60;
    juce::String sampleName;

    if (device.parameters.size() >= 7) {
        attack = device.parameters[0].currentValue;
        decay = device.parameters[1].currentValue;
        sustain = device.parameters[2].currentValue;
        release = device.parameters[3].currentValue;
        pitch = device.parameters[4].currentValue;
        fine = device.parameters[5].currentValue;
        level = device.parameters[6].currentValue;
    }
    if (device.parameters.size() >= 11) {
        sampleStart = device.parameters[7].currentValue;
        sampleEnd = device.parameters[8].currentValue;
        loopStart = device.parameters[9].currentValue;
        loopEnd = device.parameters[10].currentValue;
    }
    if (device.parameters.size() >= 12) {
        velAmount = device.parameters[11].currentValue;
    }
    if (device.parameters.size() >= 14) {
        voiceMode = device.parameters[12].currentValue;
        glide = device.parameters[13].currentValue;
    }
    if (device.parameters.size() >= 19) {
        pitchAttack = device.parameters[14].currentValue;
        pitchDecay = device.parameters[15].currentValue;
        pitchSustain = device.parameters[16].currentValue;
        pitchRelease = device.parameters[17].currentValue;
        pitchAmount = device.parameters[18].currentValue;
    }

    auto rendered = liveDevice();
    if (auto* sampler = dynamic_cast<daw::audio::MagdaSamplerPlugin*>(rendered.get())) {
        auto file = sampler->getSampleFile();
        if (file.existsAsFile())
            sampleName = file.getFileNameWithoutExtension();
        loopEnabled = sampler->loopEnabled();
        sampleStart = sampler->displayValue(daw::audio::MagdaSamplerPlugin::kSampleStart);
        sampleEnd = sampler->displayValue(daw::audio::MagdaSamplerPlugin::kSampleEnd);
        loopStart = sampler->displayValue(daw::audio::MagdaSamplerPlugin::kLoopStart);
        loopEnd = sampler->displayValue(daw::audio::MagdaSamplerPlugin::kLoopEnd);
        rootNote = sampler->getRootNote();
        pushSamplerZones(*samplerUI_, *sampler);
    }

    samplerUI_->updateParameters(attack, decay, sustain, release, pitch, fine, level, sampleStart,
                                 sampleEnd, loopEnabled, loopStart, loopEnd, velAmount, sampleName,
                                 rootNote, voiceMode, glide);
    samplerUI_->updatePitchEnvelope(pitchAttack, pitchDecay, pitchSustain, pitchRelease,
                                    pitchAmount);
    if (device.parameters.size() >= daw::audio::MagdaSamplerPlugin::kNumParams) {
        std::array<float, SamplerUI::kFilterSlotCount> filter{};
        for (int i = 0; i < SamplerUI::kFilterSlotCount; ++i)
            filter[static_cast<size_t>(i)] =
                device
                    .parameters[static_cast<size_t>(daw::audio::MagdaSamplerPlugin::kFilterType +
                                                    i)]
                    .currentValue;
        samplerUI_->updateFilter(filter);
        samplerUI_->updateVariations(
            device.parameters[daw::audio::MagdaSamplerPlugin::kVariationOrder].currentValue,
            device.parameters[daw::audio::MagdaSamplerPlugin::kVariationCut].currentValue,
            device.parameters[daw::audio::MagdaSamplerPlugin::kVariationKeys].currentValue,
            device.parameters[daw::audio::MagdaSamplerPlugin::kVariationKey].currentValue);
    }
}

void DeviceCustomUIManager::refreshParameterValues(const magda::DeviceInfo& device) {
    if (faceplate_)
        faceplate_->updateFromParameters(device.parameters);
    if (samplerUI_ &&
        device.pluginId.containsIgnoreCase(daw::audio::MagdaSamplerPlugin::xmlTypeName))
        updateSamplerUI(device);
    if (polySynthUI_ && device.pluginId.equalsIgnoreCase("magda_polysynth"))
        polySynthUI_->updateFromParameters(device.parameters);
    if (struckUI_ && StruckInstrumentUI::handles(device.pluginId))
        struckUI_->updateFromParameters(device.parameters);
    if (fmUI_ && device.pluginId.equalsIgnoreCase("magda_fm"))
        fmUI_->updateFromParameters(device.parameters);
    if (materiaUI_ && device.pluginId.equalsIgnoreCase("magda_elements"))
        materiaUI_->updateFromParameters(device.parameters);
    if (nimbusUI_ && device.pluginId.equalsIgnoreCase("magda_clouds"))
        nimbusUI_->updateFromParameters(device.parameters);
    if (gainEnvelopeUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::GainEnvelopePlugin::xmlTypeName))
        gainEnvelopeUI_->updateFromParameters(device.parameters);
    if (spectralFxUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::SpectralFxPlugin::xmlTypeName))
        spectralFxUI_->updateFromParameters(device.parameters);
    // Parameters only. The slot's copy of the device is as old as the slot, so
    // its pattern is stale after any edit; the faceplates poll the device for that.
    if (stepSequencerUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::StepSequencerPlugin::xmlTypeName))
        stepSequencerUI_->updateFromParameters(device.parameters);
    if (polyStepSequencerUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::PolyStepSequencerPlugin::xmlTypeName))
        polyStepSequencerUI_->updateFromParameters(device.parameters);
    if (impulseResponseUI_ && device.pluginId == daw::audio::MagdaConvolutionPlugin::xmlTypeName)
        impulseResponseUI_->updateFromParameters(device.parameters);
}

void DeviceCustomUIManager::setDrumGridViewsShown(bool panelShown, bool chainShown) {
    if (drumGridUI_)
        drumGridUI_->setViewsShown(panelShown, chainShown);
}

void DeviceCustomUIManager::setSamplerZonesShown(bool shown) {
    if (samplerUI_)
        samplerUI_->setZonesShown(shown);
}

void DeviceCustomUIManager::setFaceplatePanelsShown(const magda::DeviceInfo& device) {
    if (faceplate_)
        faceplate_->setPanelsShown(device);
    if (fmUI_)
        fmUI_->setPanelsShown(device.oscPanelShown, device.matrixShown, device.filterPanelShown);
    if (polySynthUI_)
        polySynthUI_->setPanelsShown(device.oscPanelShown, device.filterPanelShown,
                                     device.envelopePanelShown);
    if (materiaUI_)
        materiaUI_->setPanelsShown(device.oscPanelShown, device.vizShown);
    if (nimbusUI_)
        nimbusUI_->setCloudShown(device.vizShown);
    if (samplerUI_)
        samplerUI_->setSampleShown(device.vizShown);
    if (impulseResponseUI_)
        impulseResponseUI_->setPanelsShown(device.filterPanelShown, device.outputShown);
    if (struckUI_)
        struckUI_->setPanelsShown(device.paramsShown || !device.vizShown, device.vizShown);
}

void DeviceCustomUIManager::setSequencerTimeBendShown(bool shown) {
    if (stepSequencerUI_)
        stepSequencerUI_->setTimeBendShown(shown);
    if (polyStepSequencerUI_)
        polyStepSequencerUI_->setTimeBendShown(shown);
}

void DeviceCustomUIManager::refreshSequencerState(const magda::DeviceInfo& device) {
    if (stepSequencerUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::StepSequencerPlugin::xmlTypeName)) {
        stepSequencerUI_->setPattern(magda::step_pattern::monoPatternOf(device.pluginState));
        stepSequencerUI_->updateFromParameters(device.parameters);
    }
    if (polyStepSequencerUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::PolyStepSequencerPlugin::xmlTypeName)) {
        polyStepSequencerUI_->setPattern(magda::step_pattern::polyPatternOf(device.pluginState));
        polyStepSequencerUI_->updateFromParameters(device.parameters);
    }
}

// =============================================================================
// create
// =============================================================================

namespace {

static_assert(SamplerUI::kFilterSlotCount == daw::audio::MagdaSamplerPlugin::kFilterEnvAmount -
                                                 daw::audio::MagdaSamplerPlugin::kFilterType + 1);

/// Push every sampler slot into the faceplate, reading each in its display
/// units off the device. The faceplate's argument order is frozen; the enum
/// spells out which slot each one is.
void pushSamplerParameters(SamplerUI& ui, const daw::audio::MagdaSamplerPlugin& sampler,
                           const juce::String& sampleName) {
    using Sampler = daw::audio::MagdaSamplerPlugin;
    const auto slot = [&sampler](int index) { return sampler.displayValue(index); };
    ui.updateParameters(slot(Sampler::kAttack), slot(Sampler::kDecay), slot(Sampler::kSustain),
                        slot(Sampler::kRelease), slot(Sampler::kPitch), slot(Sampler::kFine),
                        slot(Sampler::kLevel), slot(Sampler::kSampleStart),
                        slot(Sampler::kSampleEnd), sampler.loopEnabled(), slot(Sampler::kLoopStart),
                        slot(Sampler::kLoopEnd), slot(Sampler::kVelAmount), sampleName,
                        sampler.getRootNote(), slot(Sampler::kVoiceMode), slot(Sampler::kGlide));
    ui.updatePitchEnvelope(slot(Sampler::kPitchEnvAttack), slot(Sampler::kPitchEnvDecay),
                           slot(Sampler::kPitchEnvSustain), slot(Sampler::kPitchEnvRelease),
                           slot(Sampler::kPitchEnvAmount));
    std::array<float, SamplerUI::kFilterSlotCount> filter{};
    for (int i = 0; i < SamplerUI::kFilterSlotCount; ++i)
        filter[static_cast<size_t>(i)] = slot(Sampler::kFilterType + i);
    ui.updateFilter(filter);
    ui.updateVariations(slot(Sampler::kVariationOrder), slot(Sampler::kVariationCut),
                        slot(Sampler::kVariationKeys), slot(Sampler::kVariationKey));
}

}  // namespace

bool DeviceCustomUIManager::createSamplerUI(const magda::DeviceInfo& device,
                                            juce::Component& parent, const Callbacks& callbacks) {
    if (!device.pluginId.containsIgnoreCase(daw::audio::MagdaSamplerPlugin::xmlTypeName))
        return false;

    samplerUI_ = std::make_unique<SamplerUI>();
    samplerUI_->onParameterChanged = [cb = callbacks](int paramIndex, float value) {
        writeParameterChange(cb, paramIndex, value);
    };

    samplerUI_->onLoopEnabledChanged = [cb = callbacks](bool enabled) {
        executeDeviceCommand(cb, kSamplerSetLoopEnabled, enabled);
    };

    samplerUI_->onRootNoteChanged = [cb = callbacks](int note) {
        executeDeviceCommand(cb, kSamplerSetRootNote, note);
    };

    samplerUI_->getPlaybackPosition = [cb = callbacks]() -> double {
        return static_cast<double>(executeDeviceCommand(cb, kSamplerGetPlaybackPosition));
    };

    // Zone edits author the model as the sample load does; the projection updates the device.
    const auto afterZoneEdit = [this](bool edited) {
        auto device = liveDevice();
        if (auto* sampler = dynamic_cast<daw::audio::MagdaSamplerPlugin*>(device.get());
            edited && sampler != nullptr && samplerUI_ != nullptr)
            pushSamplerZones(*samplerUI_, *sampler);
    };
    samplerUI_->getKeyedVariation = [this]() {
        auto device = liveDevice();
        const auto* sampler = dynamic_cast<daw::audio::MagdaSamplerPlugin*>(device.get());
        return sampler != nullptr ? sampler->getKeyedVariation() : 0;
    };

    samplerUI_->getPlaybackZone = [this]() {
        auto device = liveDevice();
        auto* sampler = dynamic_cast<daw::audio::MagdaSamplerPlugin*>(device.get());
        return sampler != nullptr ? sampler->getPlaybackZone() : -1;
    };
    samplerUI_->onZoneEdited = [this, afterZoneEdit](int index, const auto& zone) {
        afterZoneEdit(magda::sampler_edits::updateZone(devicePath_, index, zone));
    };
    samplerUI_->onZoneRemoved = [this, afterZoneEdit](int index) {
        afterZoneEdit(magda::sampler_edits::removeZone(devicePath_, index));
    };
    samplerUI_->onZoneAdded = [this, afterZoneEdit](const juce::File& file, int key) {
        afterZoneEdit(magda::sampler_edits::addZone(devicePath_, file, key));
    };
    samplerUI_->onFilesDropped = [this, afterZoneEdit](const juce::Array<juce::File>& files) {
        afterZoneEdit(magda::sampler_edits::loadSamples(devicePath_, files));
    };
    samplerUI_->onZonesAdded = [this, afterZoneEdit](const juce::Array<juce::File>& files) {
        afterZoneEdit(magda::sampler_edits::addZones(devicePath_, files));
    };
    const auto import = [this, afterZoneEdit](const juce::File& file, int preset) {
        const auto imported = magda::sampler_edits::importInstrument(devicePath_, file, preset);
        afterZoneEdit(imported.error.isEmpty());
        Toast::showGlobal(instrumentImportSummary(file, imported), 6000);
    };
    samplerUI_->onInstrumentChosen = [this, import](const juce::File& file) {
        const auto presets = sampler_import::soundFontPresets(file);
        if (presets.size() <= 1) {
            import(file, presets.empty() ? 0 : presets.front().index);
            return;
        }
        // A SoundFont holds many presets, a General MIDI one 128 or more: one is picked.
        juce::PopupMenu menu;
        std::map<int, juce::PopupMenu> banks;
        for (const auto& preset : presets)
            banks[preset.bank].addItem(preset.index + 1,
                                       juce::String(preset.program).paddedLeft('0', 3) + "  " +
                                           preset.name);
        if (banks.size() == 1)
            menu = banks.begin()->second;
        else
            for (const auto& [bank, items] : banks)
                menu.addSubMenu("Bank " + juce::String(bank), items);
        menu.showMenuAsync(
            juce::PopupMenu::Options().withTargetComponent(samplerUI_.get()),
            [import, file,
             ui = juce::Component::SafePointer<SamplerUI>(samplerUI_.get())](int chosen) {
                if (chosen > 0 && ui != nullptr)
                    import(file, chosen - 1);
            });
    };
    samplerUI_->onEmptyZoneAdded = [this, afterZoneEdit]() {
        afterZoneEdit(magda::sampler_edits::addEmptyZone(devicePath_));
    };
    samplerUI_->onZoneSampleChosen = [this, afterZoneEdit](int index, const juce::File& file) {
        afterZoneEdit(magda::sampler_edits::setZoneSample(devicePath_, index, file));
    };

    // Shared logic for loading a sample file and refreshing the UI
    auto loadFile = [cb = callbacks](const juce::File& file) {
        executeDeviceCommand(cb, kSamplerLoadSample, file.getFullPathName());
    };

    // Several files chosen at once map by name, as a drop of several does.
    samplerUI_->onLoadSampleRequested =
        [loadFile, ui = juce::Component::SafePointer<SamplerUI>(samplerUI_.get())]() {
            auto chooser = std::make_shared<juce::FileChooser>(
                "Load Sample", juce::File(),
                "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3;*.sfz;*.dspreset;*.sf2;*.sf3");
            chooser->launchAsync(
                juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                    juce::FileBrowserComponent::canSelectMultipleItems,
                [loadFile, chooser, ui](const juce::FileChooser&) {
                    const auto results = chooser->getResults();
                    if (results.size() == 1 && ui != nullptr &&
                        sampler_import::isInstrumentFile(results[0]) && ui->onInstrumentChosen)
                        ui->onInstrumentChosen(results[0]);
                    else if (results.size() > 1 && ui != nullptr && ui->onFilesDropped)
                        ui->onFilesDropped(results);
                    // A zone list's selected zone takes the one chosen.
                    else if (results.size() == 1 && ui != nullptr && ui->listZone() >= 0 &&
                             ui->onZoneSampleChosen)
                        ui->onZoneSampleChosen(ui->listZone(), results[0]);
                    else if (results.size() == 1 && results[0].existsAsFile())
                        loadFile(results[0]);
                });
        };

    samplerUI_->onFileDropped = loadFile;

    parent.addAndMakeVisible(*samplerUI_);
    update(device);

    return true;
}

bool DeviceCustomUIManager::createAnalyzerUI(const magda::DeviceInfo& device,
                                             juce::Component& parent) {
    if (device.pluginId.containsIgnoreCase(daw::audio::OscilloscopePlugin::xmlTypeName)) {
        oscilloscopeUI_ = std::make_unique<OscilloscopeUI>();
        parent.addAndMakeVisible(*oscilloscopeUI_);
        // Plugin binding is deferred to bindAnalyzerPlugins(), re-run from
        // setDevicePath(): create() runs before the slot's path is valid.
        bindAnalyzerPlugins();
        return true;
    }

    if (device.pluginId.containsIgnoreCase(daw::audio::SpectrumAnalyzerPlugin::xmlTypeName)) {
        spectrumAnalyzerUI_ = std::make_unique<SpectrumAnalyzerUI>();
        parent.addAndMakeVisible(*spectrumAnalyzerUI_);
        bindAnalyzerPlugins();
        return true;
    }

    if (device.pluginId.containsIgnoreCase(daw::audio::LevelsPlugin::xmlTypeName)) {
        levelsUI_ = std::make_unique<LevelsUI>();
        parent.addAndMakeVisible(*levelsUI_);
        bindAnalyzerPlugins();
        return true;
    }

    return false;
}

bool DeviceCustomUIManager::createMidiUtilityUI(const magda::DeviceInfo& device,
                                                juce::Component& parent,
                                                const Callbacks& callbacks) {
    if (device.pluginId.containsIgnoreCase(daw::audio::MidiChordEnginePlugin::xmlTypeName)) {
        chordEngineUI_ = std::make_unique<ChordPanelContent>();
        parent.addAndMakeVisible(*chordEngineUI_);
        bindDeviceFaceplates();
        return true;
    }

    if (device.pluginId.containsIgnoreCase(daw::audio::PolyStepSequencerPlugin::xmlTypeName)) {
        // NB: checked before the mono sequencer — "polystepsequencer" also
        // contains "stepsequencer", so the order of these branches matters.
        polyStepSequencerUI_ = std::make_unique<PolyStepSequencerUI>();
        forwardParameterChanges(*polyStepSequencerUI_, callbacks);
        polyStepSequencerUI_->onSettingsEdited = [this](const juce::NamedValueSet& settings) {
            writeDeviceSettings(devicePath_, settings);
        };
        polyStepSequencerUI_->onPatternEdited =
            [this](const juce::String& description,
                   const std::function<void(magda::step_pattern::PolyPattern&)>& edit,
                   magda::StepPatternGesture gesture) {
                // The faceplate's token says which drag a continuous edit
                // belongs to, so two drags never merge into one undo (#2335).
                const int gestureId = polyStepSequencerUI_ != nullptr
                                          ? polyStepSequencerUI_->patternGesture()
                                          : magda::kNoStepPatternGesture;
                if (magda::editPolyStepPattern(devicePath_, description, edit, gesture,
                                               gestureId) &&
                    polyStepSequencerUI_ != nullptr)
                    polyStepSequencerUI_->setPattern(magda::currentPolyPattern(devicePath_));
            };
        parent.addAndMakeVisible(*polyStepSequencerUI_);
        bindDeviceFaceplates();
        update(device);
        return true;
    }

    if (device.pluginId.containsIgnoreCase(daw::audio::StepSequencerPlugin::xmlTypeName)) {
        stepSequencerUI_ = std::make_unique<StepSequencerUI>();
        forwardParameterChanges(*stepSequencerUI_, callbacks);
        stepSequencerUI_->onSettingsEdited = [this](const juce::NamedValueSet& settings) {
            writeDeviceSettings(devicePath_, settings);
        };
        stepSequencerUI_->onPatternEdited =
            [this](const juce::String& description,
                   const std::function<void(magda::step_pattern::MonoPattern&)>& edit,
                   magda::StepPatternGesture gesture) {
                // See the poly sequencer above.
                const int gestureId = stepSequencerUI_ != nullptr
                                          ? stepSequencerUI_->patternGesture()
                                          : magda::kNoStepPatternGesture;
                if (magda::editMonoStepPattern(devicePath_, description, edit, gesture,
                                               gestureId) &&
                    stepSequencerUI_ != nullptr) {
                    // Straight back into the faceplate, so a click redraws now
                    // rather than on its next poll of the device.
                    stepSequencerUI_->setPattern(magda::currentMonoPattern(devicePath_));
                }
            };
        parent.addAndMakeVisible(*stepSequencerUI_);
        bindDeviceFaceplates();
        update(device);
        return true;
    }

    return false;
}

namespace {

// Core's own faceplates that are built the way an extension's are (#3535).
void registerBuiltInFaceplates() {
    static const bool registered = [] {
        registerDeviceFaceplate(
            HaloUI::kPluginId, [](const magda::DeviceInfo&) { return std::make_unique<HaloUI>(); });
        registerDeviceFaceplate(MonitorCorrectionUI::kPluginId, [](const magda::DeviceInfo&) {
            return std::make_unique<MonitorCorrectionUI>();
        });
        registerDeviceFaceplate(TransientUI::kPluginId, [](const magda::DeviceInfo&) {
            return std::make_unique<TransientUI>();
        });
        return true;
    }();
    juce::ignoreUnused(registered);
}

}  // namespace

RenderedDeviceQuery DeviceCustomUIManager::queryRenderedDevice() const {
    return queryFollowing(
        renderedPath_,
        [](const magda::ChainNodePath& path) -> std::shared_ptr<daw::audio::MagdaDevice> {
            auto* engine = magda::TrackManager::getInstance().getAudioEngine();
            return engine != nullptr ? engine->renderedDevice(path) : nullptr;
        });
}

bool DeviceCustomUIManager::createRegisteredFaceplate(const magda::DeviceInfo& device,
                                                      juce::Component& parent,
                                                      const Callbacks& callbacks) {
    registerBuiltInFaceplates();
    faceplate_ = createDeviceFaceplate(device);
    if (faceplate_ == nullptr)
        return false;
    forwardParameterChanges(*faceplate_, callbacks);
    faceplate_->onSettingsChanged = [this](const juce::NamedValueSet& settings) {
        writeDeviceSettings(devicePath_, settings);
    };
    faceplate_->renderedDevice = queryRenderedDevice();
    parent.addAndMakeVisible(*faceplate_);
    update(device);
    return true;
}

bool DeviceCustomUIManager::createCustomInstrumentUI(const magda::DeviceInfo& device,
                                                     juce::Component& parent,
                                                     const Callbacks& callbacks) {
    if (device.pluginId.equalsIgnoreCase("magda_polysynth")) {
        polySynthUI_ = std::make_unique<PolySynthUI>();
        forwardParameterChanges(*polySynthUI_, callbacks);
        parent.addAndMakeVisible(*polySynthUI_);
        refreshLivePluginBindings();
        update(device);
        return true;
    }

    if (device.pluginId.equalsIgnoreCase("magda_fm")) {
        fmUI_ = std::make_unique<FMUI>();
        forwardParameterChanges(*fmUI_, callbacks);
        parent.addAndMakeVisible(*fmUI_);
        update(device);
        return true;
    }

    if (device.pluginId.equalsIgnoreCase("magda_elements")) {
        materiaUI_ = std::make_unique<MateriaUI>();
        forwardParameterChanges(*materiaUI_, callbacks);
        parent.addAndMakeVisible(*materiaUI_);
        update(device);
        return true;
    }

    if (device.pluginId.equalsIgnoreCase("magda_clouds")) {
        nimbusUI_ = std::make_unique<NimbusUI>();
        forwardParameterChanges(*nimbusUI_, callbacks);
        parent.addAndMakeVisible(*nimbusUI_);
        refreshLivePluginBindings();
        update(device);
        return true;
    }

    if (StruckInstrumentUI::handles(device.pluginId)) {
        struckUI_ = std::make_unique<StruckInstrumentUI>(device.pluginId);
        forwardParameterChanges(*struckUI_, callbacks);
        parent.addAndMakeVisible(*struckUI_);
        refreshLivePluginBindings();  // bind for the note-on strike flash
        update(device);
        return true;
    }

    return false;
}

bool DeviceCustomUIManager::createSimpleEffectUI(const magda::DeviceInfo& device,
                                                 juce::Component& parent,
                                                 const Callbacks& callbacks) {
    if (device.pluginId.equalsIgnoreCase(daw::audio::GainEnvelopePlugin::xmlTypeName)) {
        gainEnvelopeUI_ = std::make_unique<GainEnvelopeUI>();
        forwardParameterChanges(*gainEnvelopeUI_, callbacks);
        // The curve and its controls address the live model by path.
        gainEnvelopeUI_->getNodePath = callbacks.getNodePath;
        gainEnvelopeUI_->renderedDevice = queryRenderedDevice();
        parent.addAndMakeVisible(*gainEnvelopeUI_);
        update(device);
        return true;
    }

    if (device.pluginId.equalsIgnoreCase(daw::audio::SpectralFxPlugin::xmlTypeName)) {
        spectralFxUI_ = std::make_unique<SpectralFxUI>();
        forwardParameterChanges(*spectralFxUI_, callbacks);
        parent.addAndMakeVisible(*spectralFxUI_);
        refreshLivePluginBindings();
        update(device);
        return true;
    }

    return false;
}

bool DeviceCustomUIManager::createImpulseResponseUI(const magda::DeviceInfo& device,
                                                    juce::Component& parent,
                                                    const Callbacks& callbacks) {
    if (device.pluginId != daw::audio::MagdaConvolutionPlugin::xmlTypeName)
        return false;

    impulseResponseUI_ = std::make_unique<ImpulseResponseUI>();
    impulseResponseUI_->onParameterChanged = [cb = callbacks](int paramIndex, float value) {
        writeParameterChange(cb, paramIndex, value);
    };

    // Helper to load an IR file through the device command surface.
    auto loadIR = [cb = callbacks](const juce::File& file) {
        executeDeviceCommand(cb, kImpulseResponseLoadFile, file.getFullPathName());
    };

    impulseResponseUI_->onLoadIRRequested = [loadIR]() {
        DBG("IR: LOAD button clicked, opening file chooser");
        auto chooser = std::make_shared<juce::FileChooser>("Load Impulse Response", juce::File(),
                                                           "*.wav;*.aif;*.aiff;*.flac;*.ogg");
        chooser->launchAsync(
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [loadIR, chooser](const juce::FileChooser&) {
                auto result = chooser->getResult();
                DBG("IR: file chooser callback, result=" << result.getFullPathName() << " exists="
                                                         << (int)result.existsAsFile());
                if (result.existsAsFile())
                    loadIR(result);
            });
    };

    impulseResponseUI_->onFileDropped = [loadIR](const juce::File& file) {
        DBG("IR: file dropped: " << file.getFullPathName());
        loadIR(file);
    };

    parent.addAndMakeVisible(*impulseResponseUI_);
    update(device);

    return true;
}

void DeviceCustomUIManager::showPad(int padIndex, const magda::ChainInfo* pad) {
    if (drumGridUI_ == nullptr)
        return;

    if (pad == nullptr) {
        drumGridUI_->updatePadInfo(padIndex, "", false, false, 0.0f, 0.0f, -1);
        return;
    }

    const auto name = magda::padHasDevices(*pad) ? magda::padDisplayName(*pad) : pad->name;
    drumGridUI_->updatePadInfo(padIndex, name, pad->muted, pad->solo, pad->volume, pad->pan,
                               pad->id, pad->bypassed, pad->rootNote, pad->chokeGroup);
}

bool DeviceCustomUIManager::createDrumGridUI(const magda::DeviceInfo& device,
                                             juce::Component& parent, const Callbacks& callbacks) {
    if (!device.pluginId.containsIgnoreCase("drumgrid"))
        return false;

    drumGridUI_ = std::make_unique<DrumGridUI>();

    // The grid's own path, resolved at callback time: the slot may not know it
    // yet when this UI is built.
    auto gridPath = [this, cb = callbacks]() -> magda::ChainNodePath {
        if (cb.getNodePath) {
            if (auto path = cb.getNodePath(); path.isValid())
                return path;
        }
        return devicePath_;
    };

    // One undoable pad edit, posted rather than run now, with a follow-up that
    // runs only if there is still a UI to run it on.
    //
    // `EditPadsCommand` snapshots the grid's pad rack, so any edit -- one pad's
    // switch, two pads trading places, a whole chain replaced -- comes back in
    // one step. Everything reaching it is one command per click or per gesture,
    // so the snapshot is never taken per mouse move (#2211).
    //
    // Every pad edit but a fader notifies trackDevicesChanged, and the track's
    // chain rebuild that follows destroys this slot, this UI, and the row whose
    // button is still on the stack. Posting lets the gesture finish first. The
    // grid's path is resolved here rather than inside the post, because the
    // resolver reads this manager and the rebuild may have taken it by then.
    auto postPadEdit = [this, gridPath](const juce::String& description,
                                        std::function<void(const magda::ChainNodePath&)> edit,
                                        std::function<void()> then = {}) {
        const auto grid = gridPath();
        if (!grid.isValid())
            return;

        juce::MessageManager::callAsync(
            [safeUi = juce::Component::SafePointer<DrumGridUI>(drumGridUI_.get()), grid,
             description, edit = std::move(edit), then = std::move(then)]() {
                magda::editPads(grid, description, [grid, edit]() { edit(grid); });
                if (then && safeUi != nullptr)
                    then();
            });
    };

    // A pad as the model holds it, after an edit to it.
    auto updatePadFromModel = [this, gridPath](int padIndex) {
        showPad(padIndex, magda::TrackManager::getInstance().getPad(gridPath(), padIndex));
    };

    // Loading a sample onto a pad is a model edit: it puts a sampler device on
    // the pad's chain, rooted on the note the pad sends. The plugin follows by sync.
    auto loadSampleToPad = [postPadEdit, updatePadFromModel](int padIndex, const juce::File& file) {
        postPadEdit(
            "Load Pad Sample",
            [padIndex, file](const magda::ChainNodePath& grid) {
                auto& tm = magda::TrackManager::getInstance();
                tm.setPadDevice(
                    grid, padIndex,
                    magda::padSamplerDevice(file.getFullPathName(),
                                            magda::padRootNote(tm.getPad(grid, padIndex))));
            },
            [padIndex, updatePadFromModel]() { updatePadFromModel(padIndex); });
    };

    // Sample drop callback
    drumGridUI_->onSampleDropped = [loadSampleToPad](int padIndex, const juce::File& file) {
        loadSampleToPad(padIndex, file);
    };

    // A chain, rack or device preset joins the end of the pad's chain, made if the pad is empty.
    drumGridUI_->onPresetDropped = [this, postPadEdit, updatePadFromModel](int padIndex,
                                                                           const juce::File& file) {
        const auto ref = magda::chainDropPreset(file);
        if (!ref.has_value())
            return;
        postPadEdit(
            "Load Pad Preset",
            [padIndex, ref = *ref](const magda::ChainNodePath& grid) {
                auto& tm = magda::TrackManager::getInstance();
                const auto padChainId = tm.ensurePad(grid, padIndex);
                if (padChainId == magda::INVALID_CHAIN_ID)
                    return;
                const auto result = magda::loadPresetIntoChain(
                    ref, magda::TrackManager::padChainPath(grid, padChainId),
                    std::numeric_limits<int>::max());
                if (result.errorTitle.isNotEmpty())
                    juce::AlertWindow::showAsync(
                        juce::MessageBoxOptions()
                            .withIconType(juce::MessageBoxIconType::WarningIcon)
                            .withTitle(result.errorTitle)
                            .withMessage(result.error)
                            .withButton("OK", 0),
                        nullptr);
            },
            [this, padIndex, updatePadFromModel]() {
                updatePadFromModel(padIndex);
                drumGridUI_->refreshPadChain();
            });
    };

    // Clear callback
    drumGridUI_->onClearRequested = [this, postPadEdit](int padIndex) {
        postPadEdit(
            "Clear Pad",
            [padIndex](const magda::ChainNodePath& grid) {
                auto& tm = magda::TrackManager::getInstance();
                if (const auto* pad = tm.getPad(grid, padIndex))
                    tm.removePadChain(grid, pad->id);
            },
            [this, padIndex]() {
                drumGridUI_->updatePadInfo(padIndex, "", false, false, 0.0f, 0.0f, -1);
            });
    };

    drumGridUI_->onPadRenamed = [postPadEdit, updatePadFromModel](int padIndex,
                                                                  const juce::String& name) {
        postPadEdit(
            "Rename Pad",
            [padIndex, name](const magda::ChainNodePath& grid) {
                magda::TrackManager::getInstance().setPadName(grid, padIndex, name);
            },
            [padIndex, updatePadFromModel]() { updatePadFromModel(padIndex); });
    };

    drumGridUI_->onPadRootChanged = [postPadEdit, updatePadFromModel](int padIndex, int rootNote) {
        postPadEdit(
            "Set Pad Root",
            [padIndex, rootNote](const magda::ChainNodePath& grid) {
                auto& tm = magda::TrackManager::getInstance();
                if (const auto* pad = tm.getPad(grid, padIndex))
                    tm.setPadNoteRange(grid, padIndex, pad->lowNote, pad->highNote, rootNote);
            },
            [padIndex, updatePadFromModel]() { updatePadFromModel(padIndex); });
    };

    drumGridUI_->onPadChokeChanged = [postPadEdit, updatePadFromModel](int padIndex, int group) {
        postPadEdit(
            "Set Pad Choke Group",
            [padIndex, group](const magda::ChainNodePath& grid) {
                magda::TrackManager::getInstance().setPadChokeGroup(grid, padIndex, group);
            },
            [padIndex, updatePadFromModel]() { updatePadFromModel(padIndex); });
    };

    // Plugin drag and drop onto pads: an instrument replaces the pad
    drumGridUI_->onPluginDropped = [postPadEdit, updatePadFromModel,
                                    loadSampleToPad](int padIndex, const juce::DynamicObject& obj) {
        bool isExternal = obj.getProperty("isExternal");
        juce::String uniqueId = obj.getProperty("uniqueId").toString();

        const auto refreshPad = [padIndex, updatePadFromModel]() { updatePadFromModel(padIndex); };

        // A rack replaces the pad, as an instrument does.
        if (auto rackDevice = magda::TrackManager::deviceInfoFromPluginObject(obj);
            magda::isRackDevice(rackDevice)) {
            postPadEdit(
                "Set Pad Rack",
                [padIndex, rackDevice](const magda::ChainNodePath& grid) {
                    magda::TrackManager::getInstance().setPadDevice(grid, padIndex, rackDevice);
                },
                refreshPad);
            return;
        }

        // Handle internal plugins (MagdaSampler, etc.)
        if (!isExternal) {
            if (isInstrumentDrop(obj) && !isDrumGridPluginId(uniqueId)) {
                if (uniqueId.equalsIgnoreCase(daw::audio::MagdaSamplerPlugin::xmlTypeName)) {
                    loadSampleToPad(padIndex, juce::File());
                } else {
                    postPadEdit(
                        "Set Pad Instrument",
                        [padIndex,
                         device = internalPadDevice(uniqueId, obj.getProperty("name").toString())](
                            const magda::ChainNodePath& grid) {
                            magda::TrackManager::getInstance().setPadDevice(grid, padIndex, device);
                        },
                        refreshPad);
                }
            }
            return;
        }

        // External plugin: look it up in KnownPluginList
        juce::String fileOrId = obj.getProperty("fileOrIdentifier").toString();

        for (const auto& desc : magda::PluginService::getInstance().knownTypes()) {
            if (pluginDescriptionMatchesDrop(desc, fileOrId, uniqueId)) {
                if (desc.isInstrument)
                    postPadEdit(
                        "Set Pad Instrument",
                        [padIndex,
                         device = externalPadDevice(desc)](const magda::ChainNodePath& grid) {
                            magda::TrackManager::getInstance().setPadDevice(grid, padIndex, device);
                        },
                        refreshPad);
                return;
            }
        }
        DBG("DrumGridUI: Plugin not found in KnownPluginList: " + fileOrId);
    };

    // Layout change notification (e.g., chains panel toggled, or a page turned under the
    // slot's sidebar arrows)
    drumGridUI_->onLayoutChanged = [cb = callbacks]() {
        if (cb.onLayoutChanged)
            cb.onLayoutChanged();
    };
    drumGridUI_->onPageChanged = drumGridUI_->onLayoutChanged;

    // The pad tools edit every pad, so the shown pad's chain is built again after them.
    using PadTool = void (*)(const magda::ChainNodePath&, int);
    const auto padTool = [this, gridPath](PadTool tool) {
        return [this, gridPath, tool](int padIndex) {
            juce::MessageManager::callAsync(
                [safeUi = juce::Component::SafePointer<DrumGridUI>(drumGridUI_.get()),
                 grid = gridPath(), tool, padIndex] {
                    if (!grid.isValid())
                        return;
                    tool(grid, padIndex);
                    if (safeUi != nullptr)
                        safeUi->refreshPadChain();
                });
        };
    };
    drumGridUI_->onCopySettingsRequested = padTool(&magda::pad_settings::copySettingsToSiblings);
    drumGridUI_->onResetSettingsRequested = padTool(&magda::pad_settings::resetPadSettings);
    drumGridUI_->onCopyEffectsRequested =
        padTool([](const magda::ChainNodePath& grid, int padIndex) {
            magda::pad_settings::copyEffectsToSiblings(grid, padIndex);
        });

    drumGridUI_->onAnalyzePadRoleRequested = [this, cb = callbacks, gridPath](int padIndex) {
        if (!cb.getNodePath)
            return;
        auto nodePath = cb.getNodePath();
        if (!nodePath.isValid())
            return;

        // The pad's first sampler, off whichever engine renders it.
        std::shared_ptr<daw::audio::MagdaSamplerPlugin> sampler;
        const auto grid = gridPath();
        if (const auto* pad = magda::TrackManager::getInstance().getPad(grid, padIndex)) {
            const auto padPath = magda::TrackManager::padChainPath(grid, pad->id);
            for (const auto* device : pad->getDevices()) {
                if (!device->pluginId.equalsIgnoreCase(daw::audio::MagdaSamplerPlugin::xmlTypeName))
                    continue;

                std::shared_ptr<daw::audio::MagdaDevice> rendered;
                if (auto* engine = magda::TrackManager::getInstance().getAudioEngine())
                    rendered =
                        engine->renderedDevice(magda::chain_walk::deviceIn(padPath, device->id));

                sampler = std::dynamic_pointer_cast<daw::audio::MagdaSamplerPlugin>(rendered);
                break;
            }
        }

        if (sampler == nullptr || !sampler->getSampleFile().existsAsFile()) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                   "Analyze pad role",
                                                   "This pad does not have a loaded sample.");
            return;
        }

        auto& mediaCtx = magda::media::MediaDbContext::getInstance();
        if (!mediaCtx.isAudioEncoderLoaded() || !mediaCtx.isTextEncoderLoaded() ||
            !mediaCtx.isTokenizerLoaded()) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, "Analyze pad role",
                "Sample Analyzer models are not loaded. Load them first, then run this "
                "manual analysis again.");
            return;
        }

        // Held by the thread below, so an unload while it runs cannot free them (#3734).
        auto audioEncoder = mediaCtx.audioEncoder();
        auto textEncoder = mediaCtx.textEncoder();
        auto tokenizer = mediaCtx.tokenizer();
        if (audioEncoder == nullptr || textEncoder == nullptr || tokenizer == nullptr)
            return;

        const auto file = sampler->getSampleFile();
        const double startSeconds =
            sampler->displayValue(daw::audio::MagdaSamplerPlugin::kSampleStart);
        const double sampleEnd = sampler->displayValue(daw::audio::MagdaSamplerPlugin::kSampleEnd);
        // A zero end is the marker never having been set, not a zero-length
        // region: the whole sample is what the analysis should read.
        const double endSeconds = sampleEnd > 0.0 ? sampleEnd : sampler->getSampleLengthSeconds();
        const auto trackId = nodePath.trackId;
        const auto deviceId = nodePath.getDeviceId();
        const int noteNumber = magda::padNoteFor(padIndex);
        const juce::Component::SafePointer<DrumGridUI> safeUi(drumGridUI_.get());

        std::thread([safeUi, file, startSeconds, endSeconds, trackId, deviceId, noteNumber,
                     padIndex, audioEncoder, textEncoder, tokenizer]() {
            auto result = classifyDrumRole(file, startSeconds, endSeconds, *audioEncoder,
                                           *textEncoder, *tokenizer);

            juce::MessageManager::callAsync([safeUi, result, trackId, deviceId, noteNumber,
                                             padIndex]() {
                if (safeUi == nullptr)
                    return;

                if (!result.ok) {
                    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                           "Analyze pad role", result.error);
                    return;
                }

                auto roleLabel = daw::audio::drum_grid_roles::displayLabelForRole(result.roleId);
                if (roleLabel.isEmpty())
                    roleLabel = result.roleId;

                auto& tm = magda::TrackManager::getInstance();
                tm.setDeviceKitRowLabel(trackId, deviceId, noteNumber, roleLabel);
                tm.setDeviceKitRowRole(trackId, deviceId, noteNumber, result.roleId);

                DBG("DrumGridUI: analyzed pad " << padIndex << " as " << result.roleId
                                                << " score=" << result.score);
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::InfoIcon, "Analyze pad role",
                    "Pad " + juce::String(padIndex) + " set to " + roleLabel + ".");
            });
        }).detach();
    };

    // Pad swap via drag-and-drop
    drumGridUI_->onPadsSwapped = [this, postPadEdit, updatePadFromModel](int srcPad, int dstPad) {
        postPadEdit(
            "Swap Pads",
            [srcPad, dstPad](const magda::ChainNodePath& grid) {
                magda::TrackManager::getInstance().swapPads(grid, srcPad, dstPad);
            },
            [this, srcPad, dstPad, updatePadFromModel]() {
                updatePadFromModel(srcPad);
                updatePadFromModel(dstPad);
            });
    };

    drumGridUI_->onPadCopied = [postPadEdit, updatePadFromModel](int srcPad, int dstPad) {
        postPadEdit(
            "Copy Pad",
            [srcPad, dstPad](const magda::ChainNodePath& grid) {
                magda::TrackManager::getInstance().copyPad(grid, srcPad, dstPad);
            },
            [dstPad, updatePadFromModel]() { updatePadFromModel(dstPad); });
    };

    // The master-out row mixes the pad's channel, and only what moved becomes an undo step (#3010).
    drumGridUI_->onPadMixChanged = [this, gridPath](int padIndex, float volume, float pan) {
        if (drumGridUI_ == nullptr || !drumGridUI_->getPadMix)
            return;
        const auto mix = drumGridUI_->getPadMix(padIndex);
        if (!mix)
            return;
        using Target = magda::SetPadFaderCommand::Target;
        const auto gesture = drumGridUI_->getFaderGesture();
        if (volume != mix->level)
            magda::setPadFader(gridPath(), padIndex, Target::Volume, volume, gesture);
        if (pan != mix->pan)
            magda::setPadFader(gridPath(), padIndex, Target::Pan, pan, gesture);
    };

    drumGridUI_->onPadSwitchesChanged = [this, gridPath, postPadEdit](int padIndex, bool muted,
                                                                      bool soloed, bool bypassed) {
        auto& tm = magda::TrackManager::getInstance();
        const auto grid = gridPath();
        const auto* pad = tm.getPad(grid, padIndex);
        if (pad == nullptr || drumGridUI_ == nullptr || !drumGridUI_->getPadMix)
            return;
        const auto mix = drumGridUI_->getPadMix(padIndex);
        if (pad->bypassed != bypassed)
            postPadEdit(bypassed ? "Bypass Pad" : "Enable Pad",
                        [padIndex, bypassed](const magda::ChainNodePath& path) {
                            magda::TrackManager::getInstance().setPadBypassed(path, padIndex,
                                                                              bypassed);
                        });
        if (const auto* channel = tm.getPadChannel(grid, padIndex); channel != nullptr && mix) {
            auto& undo = magda::UndoManager::getInstance();
            if (mix->mute != muted)
                undo.executeCommand(
                    std::make_unique<magda::SetTrackMuteCommand>(channel->id, muted));
            if (mix->solo != soloed)
                undo.executeCommand(
                    std::make_unique<magda::SetTrackSoloCommand>(channel->id, soloed));
        }
    };

    drumGridUI_->getPadMix = [gridPath](int padIndex) -> std::optional<DrumGridUI::PadMix> {
        auto& tm = magda::TrackManager::getInstance();
        const auto* pad = tm.getPad(gridPath(), padIndex);
        if (pad == nullptr)
            return std::nullopt;
        if (const auto* channel = tm.getPadChannel(gridPath(), padIndex))
            return DrumGridUI::PadMix{.level =
                                          juce::Decibels::gainToDecibels(channel->volume, -60.0f),
                                      .pan = channel->pan,
                                      .mute = channel->muted,
                                      .solo = channel->soloed};
        return DrumGridUI::PadMix{
            .level = pad->volume, .pan = pad->pan, .mute = pad->muted, .solo = pad->solo};
    };

    drumGridUI_->consumePadTrigger = [gridPath](int padIndex) {
        auto* engine = magda::TrackManager::getInstance().getAudioEngine();
        return engine != nullptr &&
               engine->deviceMeters().takePadNote(gridPath(), magda::padNoteFor(padIndex));
    };

    // Play button callback — preview note via TrackManager (mouse-down/up)
    drumGridUI_->onNotePreview = [cb = callbacks](int padIndex, bool isNoteOn) {
        if (!cb.getNodePath)
            return;
        auto nodePath = cb.getNodePath();
        if (!nodePath.isValid())
            return;
        int noteNumber = magda::padNoteFor(padIndex);
        magda::TrackManager::getInstance().previewNote(nodePath.trackId, noteNumber,
                                                       isNoteOn ? 100 : 0, isNoteOn);
    };

    // The selected pad's chain shows in the rack chain view, addressed by its path.
    drumGridUI_->getPadChainPath = [gridPath](int padIndex) {
        const auto grid = gridPath();
        const auto* pad = magda::TrackManager::getInstance().getPad(grid, padIndex);
        return pad != nullptr ? magda::TrackManager::padChainPath(grid, pad->id)
                              : magda::ChainNodePath{};
    };
    drumGridUI_->onDeviceDroppedOnPad = [this, postPadEdit](int padIndex,
                                                            const magda::DeviceInfo& device) {
        postPadEdit(
            "Add Pad Device",
            [padIndex, device](const magda::ChainNodePath& grid) {
                auto& tm = magda::TrackManager::getInstance();
                if (const auto* pad = tm.getPad(grid, padIndex))
                    tm.addDeviceToPad(grid, pad->id, device);
            },
            [this]() { drumGridUI_->refreshPadChain(); });
    };

    // Adding a device to a pad's chain. An instrument replaces the pad; an
    // effect joins the chain behind it. Both are chain edits on the model: the
    // pad is a chain, so the ordinary add is the one that runs (#2207).
    auto addToPad = [this, postPadEdit, updatePadFromModel](
                        int padIndex, const magda::DeviceInfo& device, int insertIdx) {
        postPadEdit(
            device.isInstrument ? "Set Pad Instrument" : "Add Pad Device",
            [padIndex, device, insertIdx](const magda::ChainNodePath& grid) {
                auto& tm = magda::TrackManager::getInstance();
                if (device.isInstrument) {
                    tm.setPadDevice(grid, padIndex, device);
                    return;
                }

                const auto chainId = tm.ensurePad(grid, padIndex);
                if (chainId == INVALID_CHAIN_ID)
                    return;
                tm.addDeviceToPad(grid, chainId, device, insertIdx);
            },
            [this, padIndex, updatePadFromModel]() {
                updatePadFromModel(padIndex);
                drumGridUI_->refreshPadChain();
            });
    };

    // The add slot of a pad with no chain: pad instruments and effects.
    drumGridUI_->onAddDeviceRequested = [this, addToPad, loadSampleToPad](int padIndex) {
        juce::PopupMenu menu;

        std::vector<PluginBrowserInfo> menuInternals;
        juce::PopupMenu internalInstrumentMenu;
        juce::PopupMenu internalFxMenu;
        for (const auto& entry : PluginBrowserContent::getInternalPlugins()) {
            if (isDrumGridPluginId(entry.uniqueId) || isMidiFxPlugin(entry))
                continue;

            menuInternals.push_back(entry);
            const int itemId = static_cast<int>(menuInternals.size());
            auto& targetMenu =
                entry.category == "Instrument" ? internalInstrumentMenu : internalFxMenu;
            targetMenu.addItem(itemId, entry.name);
        }
        menu.addSubMenu("Pad Instruments", internalInstrumentMenu);
        menu.addSubMenu("Internal FX", internalFxMenu);

        // External plugins from KnownPluginList
        const auto externalPlugins = magda::PluginService::getInstance().preferredTypes();

        if (!externalPlugins.isEmpty()) {
            juce::PopupMenu externalInstrumentMenu;
            std::map<juce::String, juce::PopupMenu> fxByManufacturer;
            for (int i = 0; i < externalPlugins.size(); ++i) {
                const auto& desc = externalPlugins[i];
                if (isMidiFxPlugin(desc))
                    continue;

                auto manufacturer =
                    desc.manufacturerName.isEmpty() ? "Unknown" : desc.manufacturerName;
                if (desc.isInstrument)
                    externalInstrumentMenu.addItem(1000 + i, desc.name);
                else
                    fxByManufacturer[manufacturer].addItem(1000 + i, desc.name);
            }

            if (externalInstrumentMenu.getNumItems() > 0)
                menu.addSubMenu("External Instruments", externalInstrumentMenu);
            for (auto& [manufacturer, subMenu] : fxByManufacturer)
                menu.addSubMenu(manufacturer, subMenu);
        }

        auto capturedPlugins =
            std::make_shared<juce::Array<juce::PluginDescription>>(std::move(externalPlugins));
        auto capturedInternals =
            std::make_shared<std::vector<PluginBrowserInfo>>(std::move(menuInternals));

        menu.showMenuAsync(juce::PopupMenu::Options(), [this, padIndex, addToPad, loadSampleToPad,
                                                        capturedPlugins,
                                                        capturedInternals](int result) {
            if (result == 0 || !drumGridUI_)
                return;

            if (result >= 1 && result <= static_cast<int>(capturedInternals->size())) {
                auto& entry = (*capturedInternals)[static_cast<size_t>(result - 1)];
                if (entry.uniqueId.equalsIgnoreCase(daw::audio::MagdaSamplerPlugin::xmlTypeName)) {
                    loadSampleToPad(padIndex, juce::File());
                } else {
                    addToPad(padIndex, internalPadDevice(entry.uniqueId, entry.name), -1);
                }
            } else if (result >= 1000) {
                int pluginIdx = result - 1000;
                if (pluginIdx < capturedPlugins->size())
                    addToPad(padIndex, externalPadDevice((*capturedPlugins)[pluginIdx]), -1);
            }
        });
    };

    // The grid is rebuilt with its slot, so its page lives on the model's device (#3482).
    const int page = device.padPage.value_or(magda::kDefaultPadPage);
    drumGridUI_->showView(page, device.selectedPad.value_or(page * magda::kPadsPerPage));
    drumGridUI_->onViewChanged = [gridPath](int shownPage, int selectedPad) {
        if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(gridPath())) {
            live->padPage = shownPage;
            live->selectedPad = selectedPad;
        }
    };

    parent.addAndMakeVisible(*drumGridUI_);
    update(device);
    return true;
}

juce::var DeviceCustomUIManager::executeSamplerCommand(const juce::Identifier& command,
                                                       const juce::var& arguments) {
    auto device = liveDevice();
    auto* sampler = dynamic_cast<daw::audio::MagdaSamplerPlugin*>(device.get());

    // The loop switch, the root note and the sample are the sampler's authored
    // state: the edit patches the MODEL's state document and the projection
    // updates the live device (#2317). Written onto the device instead they
    // were lost at the next rebuild and never reached the native leg (#2379).
    if (command == kSamplerSetLoopEnabled)
        return magda::sampler_edits::setLoopEnabled(devicePath_, static_cast<bool>(arguments));

    if (command == kSamplerSetRootNote)
        return magda::sampler_edits::setRootNote(devicePath_, static_cast<int>(arguments));

    if (command == kSamplerGetPlaybackPosition)
        return sampler != nullptr ? juce::var{sampler->getPlaybackPosition()} : juce::var{0.0};

    if (command != kSamplerLoadSample)
        return {};

    const juce::File file(arguments.toString());
    if (!magda::sampler_edits::loadSample(devicePath_, file))
        return false;

    device = liveDevice();
    sampler = dynamic_cast<daw::audio::MagdaSamplerPlugin*>(device.get());
    if (sampler != nullptr && samplerUI_ != nullptr) {
        pushSamplerZones(*samplerUI_, *sampler);
        pushSamplerParameters(*samplerUI_, *sampler, file.getFileNameWithoutExtension());
    }
    return true;
}

bool DeviceCustomUIManager::executeImpulseResponseLoadCommand(const juce::var& arguments) {
    const juce::File file(arguments.toString());
    if (!file.existsAsFile()) {
        DBG("IR load: file does not exist: " << file.getFullPathName());
        return false;
    }

    juce::MemoryBlock raw;
    if (!file.loadFileAsData(raw)) {
        DBG("IR load: could not read: " << file.getFullPathName());
        return false;
    }

    // Encode up front so an unreadable file is refused before anything is
    // committed. The command then writes the blob into the MODEL's state
    // document and the projection reloads the live convolution from it -
    // the same route a project load takes (#2317). Undoable: the previous
    // document, previous IR included, comes back as one snapshot.
    juce::MemoryBlock encoded;
    if (!daw::audio::MagdaConvolutionPlugin::encodeImpulseResponse(raw.getData(), raw.getSize(),
                                                                   encoded)) {
        DBG("IR load: not readable as audio: " << file.getFullPathName());
        return false;
    }

    auto command = std::make_unique<magda::LoadImpulseResponseCommand>(
        devicePath_, file.getFileNameWithoutExtension(), std::move(encoded));
    // Refused BEFORE it reaches the UndoManager: executeCommand records even a
    // command whose execute() declines, which would leave a no-op undo step
    // and a false success here.
    if (!command->canExecute()) {
        DBG("IR load: refused (future-schema state or not a convolution device)");
        return false;
    }
    magda::UndoManager::getInstance().executeCommand(std::move(command));

    if (impulseResponseUI_ != nullptr)
        impulseResponseUI_->setIRName(file.getFileNameWithoutExtension());
    return true;
}

juce::var DeviceCustomUIManager::executeSequencerCommand(const juce::Identifier& command,
                                                         const juce::var& arguments,
                                                         bool polyphonic) {
    // A pattern is authored state, so randomizing one is a model edit and
    // undoable (#2313). Step recording is the live device's own mode, so it
    // stays a call on the device.
    if (polyphonic) {
        if (command == kPolyStepSequencerRandomizePattern)
            return randomizePolyStepPattern(devicePath_);

        if (polyStepSeqPlugin_ == nullptr)
            return false;
        if (command == kPolyStepSequencerGetStepRecording)
            return polyStepSeqPlugin_->isStepRecording();

        polyStepSeqPlugin_->setStepRecording(static_cast<bool>(arguments));
        return true;
    }

    if (command == kStepSequencerRandomizePattern)
        return randomizeMonoStepPattern(devicePath_);

    if (stepSeqPlugin_ == nullptr)
        return false;
    if (command == kStepSequencerGetStepRecording)
        return stepSeqPlugin_->isStepRecording();

    stepSeqPlugin_->setStepRecording(static_cast<bool>(arguments));
    return true;
}

juce::var DeviceCustomUIManager::executeCustomUiCommand(const juce::Identifier& command,
                                                        const juce::var& arguments) {
    if (command == kSamplerSetLoopEnabled || command == kSamplerSetRootNote ||
        command == kSamplerGetPlaybackPosition || command == kSamplerLoadSample)
        return executeSamplerCommand(command, arguments);

    if (command == kImpulseResponseLoadFile)
        return executeImpulseResponseLoadCommand(arguments);

    if (command == kStepSequencerRandomizePattern || command == kStepSequencerGetStepRecording ||
        command == kStepSequencerSetStepRecording)
        return executeSequencerCommand(command, arguments, false);

    if (command == kPolyStepSequencerRandomizePattern ||
        command == kPolyStepSequencerGetStepRecording ||
        command == kPolyStepSequencerSetStepRecording)
        return executeSequencerCommand(command, arguments, true);

    return {};
}

void DeviceCustomUIManager::create(const magda::DeviceInfo& device, juce::Component* parent,
                                   const Callbacks& callbacks) {
    deviceUiContext_ = callbacks.deviceUiContext;
    if (deviceUiContext_ == nullptr) {
        magda::ChainNodePath initialPath;
        if (callbacks.getNodePath)
            initialPath = callbacks.getNodePath();
        deviceUiContext_ = std::make_shared<magda::BasicDeviceUiContext>(device, initialPath);
    } else if (auto* basicContext =
                   dynamic_cast<magda::BasicDeviceUiContext*>(deviceUiContext_.get())) {
        basicContext->setDevice(device);
    }
    if (auto* basicContext = dynamic_cast<magda::BasicDeviceUiContext*>(deviceUiContext_.get())) {
        basicContext->setParameterController(std::make_shared<CallbackDeviceParameterController>(
            device, callbacks.onParameterChanged));
        basicContext->setCommandController(std::make_shared<CallbackDeviceCommandController>(
            [this](const juce::Identifier& command, const juce::var& arguments) -> juce::var {
                return executeCustomUiCommand(command, arguments);
            }));
    }

    auto uiCallbacks = callbacks;
    uiCallbacks.deviceUiContext = deviceUiContext_;

    if (createRegisteredFaceplate(device, *parent, uiCallbacks)) {
        // handled by helper
    } else if (createSamplerUI(device, *parent, uiCallbacks)) {
        // handled by helper
    } else if (createDrumGridUI(device, *parent, uiCallbacks)) {
        // handled by helper
    } else if (createCustomInstrumentUI(device, *parent, uiCallbacks)) {
        // handled by helper
    } else if (createSimpleEffectUI(device, *parent, uiCallbacks)) {
        // handled by helper
    } else if (createImpulseResponseUI(device, *parent, uiCallbacks)) {
        // handled by helper
    } else if (!createMidiUtilityUI(device, *parent, uiCallbacks)) {
        createAnalyzerUI(device, *parent);
    }
}

void DeviceCustomUIManager::setDevicePath(const magda::ChainNodePath& path) {
    devicePath_ = path;
    *renderedPath_ = path;
    if (auto* basicContext = dynamic_cast<magda::BasicDeviceUiContext*>(deviceUiContext_.get())) {
        basicContext->setPath(path);
    }
    // create() bound the analyzer UIs while the path was still invalid; now that
    // it is set, resolve their plugin for real.
    refreshLivePluginBindings();

    // Same create-before-path situation for the Sidechain faceplate: its curve
    // editor binds to the live model through the path, so rebind now.
    if (gainEnvelopeUI_ && devicePath_.isValid())
        gainEnvelopeUI_->refreshFromModel();
}

void DeviceCustomUIManager::refreshLivePluginBindings() {
    bindAnalyzerPlugins();

    // The poly sequencer's drum-lane view finds its lanes by walking the live
    // chain from the device's path, so it needs the path once it is valid.
    if (polyStepSequencerUI_ != nullptr)
        polyStepSequencerUI_->setDevicePath(devicePath_);

    bindDeviceFaceplates();
}

bool DeviceCustomUIManager::needsDeviceRebind() const {
    const bool polls = chordEngineUI_ != nullptr || stepSequencerUI_ != nullptr ||
                       polyStepSequencerUI_ != nullptr || polySynthUI_ != nullptr ||
                       struckUI_ != nullptr;

    // Compared rather than latched on "never bound": a session remade for a new
    // sample rate rebuilds every device without the model moving, and a
    // faceplate that stopped asking would poll the retired instance -- which
    // boundDevice_ is holding open -- until the slot was rebuilt.
    return polls && liveDevice().get() != boundDevice_.get();
}

void DeviceCustomUIManager::bindDeviceFaceplates() {
    // Whatever renders the slot now. Held for as long as the raw pointers
    // below do, so a rebuild cannot leave one reading a freed device (#2585).
    boundDevice_ = liveDevice();
    auto* instance = boundDevice_.get();

    if (chordEngineUI_ != nullptr) {
        auto* chord = dynamic_cast<daw::audio::MidiChordEnginePlugin*>(instance);
        if (chord != chordPlugin_) {
            chordPlugin_ = chord;
            chordEngineUI_->setChordEngine(chord, devicePath_.trackId);
        }
    }

    // The strum faceplate reads the model; only the note strip wants the device.

    if (stepSequencerUI_ != nullptr) {
        auto* seq = dynamic_cast<daw::audio::StepSequencerPlugin*>(instance);
        if (seq != stepSeqPlugin_) {
            stepSeqPlugin_ = seq;
            stepSequencerUI_->setSequencer(seq);
        }
    }

    if (polyStepSequencerUI_ != nullptr) {
        auto* seq = dynamic_cast<daw::audio::PolyStepSequencerPlugin*>(instance);
        if (seq != polyStepSeqPlugin_) {
            polyStepSeqPlugin_ = seq;
            polyStepSequencerUI_->setSequencer(seq);
        }
    }

    if (polySynthUI_ != nullptr) {
        polySynthUI_->setLivePlugin(
            dynamic_cast<daw::audio::compiled::MagdaPolySynthCompiledPlugin*>(instance));
    }

    if (struckUI_ != nullptr) {
        struckUI_->setLivePlugin(
            dynamic_cast<daw::audio::compiled::MagdaCompiledPolyInstrument*>(instance));
    }
}

void DeviceCustomUIManager::detachFromLivePlugin() {
    // The faceplates let go before the lookup does: letting go of the Levels
    // source switches its device's metering off, which needs the device found.
    if (oscilloscopeUI_ != nullptr)
        oscilloscopeUI_->setTelemetrySource(nullptr);
    if (spectrumAnalyzerUI_ != nullptr) {
        spectrumAnalyzerUI_->setTelemetrySource(nullptr);
        spectrumAnalyzerUI_->setTrackId(magda::INVALID_TRACK_ID);
    }
    if (levelsUI_ != nullptr)
        levelsUI_->setTelemetrySource(nullptr);
    if (nimbusUI_ != nullptr)
        nimbusUI_->setTelemetrySource(nullptr);
    if (spectralFxUI_ != nullptr)
        spectralFxUI_->setTelemetrySource(nullptr);
    if (polySynthUI_ != nullptr)
        polySynthUI_->setLivePlugin(nullptr);
    if (struckUI_ != nullptr)
        struckUI_->setLivePlugin(nullptr);

    devicePath_ = {};
    *renderedPath_ = {};
    boundDevice_.reset();
    analyzerDevice_ = nullptr;
    oscilloscopeTelemetry_.reset();
    spectrumTelemetry_.reset();
    levelsTelemetry_.reset();
    nimbusTelemetry_.reset();
    spectralFxTelemetry_.reset();

    stepSeqPlugin_ = nullptr;
    polyStepSeqPlugin_ = nullptr;
    chordPlugin_ = nullptr;

    if (auto* basicContext = dynamic_cast<magda::BasicDeviceUiContext*>(deviceUiContext_.get()))
        basicContext->invalidate();
}

void DeviceCustomUIManager::bindAnalyzerPlugins() {
    if (oscilloscopeUI_ == nullptr && spectrumAnalyzerUI_ == nullptr && levelsUI_ == nullptr &&
        nimbusUI_ == nullptr && spectralFxUI_ == nullptr)
        return;

    auto publishTelemetrySource = [this](std::shared_ptr<magda::DeviceTelemetrySource> source,
                                         const juce::String& key) {
        auto* basicContext = dynamic_cast<magda::BasicDeviceUiContext*>(deviceUiContext_.get());
        if (basicContext == nullptr)
            return;
        if (source != nullptr)
            basicContext->setTelemetrySource(std::move(source));
        else
            basicContext->clearTelemetrySource(key);
    };

    // One source per UI, for the life of the UI: each re-resolves the rendered
    // device on every read, so a rebuilt or removed device is an empty trace
    // rather than a rebind. Safe to capture `this` — the manager owns these and
    // clears them in detachFromLivePlugin() before it dies (#2585).
    const RenderedDeviceQuery renderedDevice = [this]() { return liveDevice(); };

    // An edited setting goes to the model's document, which is what persists it
    // and what the device is rebuilt from -- the device holds it for the run
    // and nothing under the native engine captures that back (#2663).
    const auto editSettings = [this](const juce::NamedValueSet& settings) {
        writeDeviceSettings(devicePath_, settings);
    };

    if (oscilloscopeUI_ != nullptr) {
        if (oscilloscopeTelemetry_ == nullptr) {
            oscilloscopeTelemetry_ = std::make_shared<DeviceOscilloscopeTelemetry>(renderedDevice);
            oscilloscopeUI_->onSettingsEdited = editSettings;
        }
        publishTelemetrySource(oscilloscopeTelemetry_, OscilloscopeTelemetrySource::kKey);
        oscilloscopeUI_->setTelemetrySource(oscilloscopeTelemetry_);
    }
    if (spectrumAnalyzerUI_ != nullptr) {
        if (spectrumTelemetry_ == nullptr) {
            spectrumTelemetry_ = std::make_shared<DeviceSpectrumTelemetry>(renderedDevice);
            spectrumAnalyzerUI_->onSettingsEdited = editSettings;
        }
        publishTelemetrySource(spectrumTelemetry_, SpectrumTelemetrySource::kKey);
        spectrumAnalyzerUI_->setTelemetrySource(spectrumTelemetry_);
        spectrumAnalyzerUI_->setTrackId(devicePath_.trackId);  // enables masking overlay
    }
    if (levelsUI_ != nullptr) {
        if (levelsTelemetry_ == nullptr)
            levelsTelemetry_ = std::make_shared<DeviceLevelsTelemetry>(renderedDevice);
        publishTelemetrySource(levelsTelemetry_, LevelsTelemetrySource::kKey);
        levelsUI_->setTelemetrySource(levelsTelemetry_);
    }
    if (nimbusUI_ != nullptr) {
        if (nimbusTelemetry_ == nullptr)
            nimbusTelemetry_ = std::make_shared<DeviceNimbusTelemetry>(renderedDevice);
        publishTelemetrySource(nimbusTelemetry_, NimbusTelemetrySource::kKey);
        nimbusUI_->setTelemetrySource(nimbusTelemetry_);
    }
    if (spectralFxUI_ != nullptr) {
        if (spectralFxTelemetry_ == nullptr)
            spectralFxTelemetry_ = std::make_shared<DeviceSpectralFxTelemetry>(renderedDevice);
        publishTelemetrySource(spectralFxTelemetry_, SpectralFxTelemetrySource::kKey);
        spectralFxUI_->setTelemetrySource(spectralFxTelemetry_);
    }

    // The controls show what the device holds, and the device arrives after the
    // slot is built -- so the read follows the device rather than the source,
    // which is the same object for the life of the faceplate now (#2663).
    auto* device = liveDevice().get();
    if (device == analyzerDevice_)
        return;

    analyzerDevice_ = device;
    if (oscilloscopeUI_ != nullptr)
        oscilloscopeUI_->refreshSettingsFromSource();
    if (spectrumAnalyzerUI_ != nullptr)
        spectrumAnalyzerUI_->refreshSettingsFromSource();
}

// =============================================================================
// update
// =============================================================================

void DeviceCustomUIManager::update(const magda::DeviceInfo& device) {
    // Native-engine faceplates: populate the
    // saved pattern on creation/full updates, not only after a parameter edit.
    refreshSequencerState(device);

    if (deviceUiContext_ != nullptr) {
        if (auto* controller =
                dynamic_cast<CallbackDeviceParameterController*>(deviceUiContext_->parameters())) {
            controller->setDevice(device);
        }
    }

    if (gainEnvelopeUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::GainEnvelopePlugin::xmlTypeName))
        gainEnvelopeUI_->updateFromDevice(device);

    if (samplerUI_ &&
        device.pluginId.containsIgnoreCase(daw::audio::MagdaSamplerPlugin::xmlTypeName))
        updateSamplerUI(device);

    if (drumGridUI_ && device.pluginId.containsIgnoreCase("drumgrid")) {
        for (int padIndex = 0; padIndex < magda::kPadCount; ++padIndex)
            showPad(padIndex,
                    device.pads ? magda::findPadChain(*device.pads.get(), padIndex) : nullptr);

        drumGridUI_->refreshPadChain();
    }

    if (polySynthUI_ && device.pluginId.equalsIgnoreCase("magda_polysynth")) {
        polySynthUI_->updateFromParameters(device.parameters);
    }

    if (fmUI_ && device.pluginId.equalsIgnoreCase("magda_fm")) {
        fmUI_->updateFromParameters(device.parameters);
    }

    if (materiaUI_ && device.pluginId.equalsIgnoreCase("magda_elements")) {
        materiaUI_->updateFromParameters(device.parameters);
    }

    if (faceplate_) {
        faceplate_->updateFromParameters(device.parameters);
        const auto doc = device_state::decode(device.pluginState);
        faceplate_->updateFromSettings(doc ? doc->root.props : juce::NamedValueSet{});
    }

    if (nimbusUI_ && device.pluginId.equalsIgnoreCase("magda_clouds")) {
        nimbusUI_->updateFromParameters(device.parameters);
    }

    if (spectralFxUI_ &&
        device.pluginId.equalsIgnoreCase(daw::audio::SpectralFxPlugin::xmlTypeName))
        spectralFxUI_->updateFromParameters(device.parameters);

    if (struckUI_ && StruckInstrumentUI::handles(device.pluginId)) {
        struckUI_->updateFromParameters(device.parameters);
    }

    if (impulseResponseUI_ && device.pluginId == daw::audio::MagdaConvolutionPlugin::xmlTypeName) {
        impulseResponseUI_->updateFromParameters(device.parameters);

        auto rendered = liveDevice();
        if (const auto* ir = dynamic_cast<daw::audio::MagdaConvolutionPlugin*>(rendered.get())) {
            impulseResponseUI_->setIRName(ir->irName());
            impulseResponseUI_->setImpulseResponse(ir->irData());
        }
    }
}

}  // namespace magda::daw::ui
