// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/compiled/MagdaCompiledPolyInstrument.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <ranges>

#include "core/ParameterUtils.hpp"
#include "devices/faust/FaustMetadataParser.hpp"
#include "faust/dsp/dsp.h"
#include "faust/dsp/poly-dsp.h"
#include "faust/gui/UI.h"
#include "faust/gui/meta.h"

// NOTE: Faust's GUI base statics (GUI::fGuiList / gTimedZoneMap), required by
// poly-dsp.h, are defined once in FaustPolyGuiStatics.cpp — see that file.

namespace magda::daw::audio::compiled {

namespace {

// ---------------------------------------------------------------------------
// Per-voice [idx:N] zone harvester (identical strategy to MagdaPolySynth).
// mydsp_poly built with group=false emits a shared "Voices" proxy box followed
// by one "Voice<n>" box per voice; we keep the per-voice zones and group them
// by idx so a single host slot can fan a write out to every voice.
// ---------------------------------------------------------------------------
class PolyVoiceHarvester : public ::UI {
  public:
    std::map<int, std::vector<FAUSTFLOAT*>> zonesByIdx;
    // Reserved (no [idx]) controls, captured for the dedicated mono voice.
    std::map<juce::String, std::vector<FAUSTFLOAT*>> reservedByName;

    void openTabBox(const char* label) override {
        pushGroup(label);
    }
    void openHorizontalBox(const char* label) override {
        pushGroup(label);
    }
    void openVerticalBox(const char* label) override {
        pushGroup(label);
    }
    void closeBox() override {
        if (!groupLabels_.empty())
            groupLabels_.pop_back();
    }

    void addButton(const char* label, FAUSTFLOAT* zone) override {
        emit(label, zone);
    }
    void addCheckButton(const char* label, FAUSTFLOAT* zone) override {
        emit(label, zone);
    }
    void addVerticalSlider(const char* label, FAUSTFLOAT* zone, FAUSTFLOAT, FAUSTFLOAT, FAUSTFLOAT,
                           FAUSTFLOAT) override {
        emit(label, zone);
    }
    void addHorizontalSlider(const char* label, FAUSTFLOAT* zone, FAUSTFLOAT, FAUSTFLOAT,
                             FAUSTFLOAT, FAUSTFLOAT) override {
        emit(label, zone);
    }
    void addNumEntry(const char* label, FAUSTFLOAT* zone, FAUSTFLOAT, FAUSTFLOAT, FAUSTFLOAT,
                     FAUSTFLOAT) override {
        emit(label, zone);
    }
    void addHorizontalBargraph(const char*, FAUSTFLOAT*, FAUSTFLOAT, FAUSTFLOAT) override {}
    void addVerticalBargraph(const char*, FAUSTFLOAT*, FAUSTFLOAT, FAUSTFLOAT) override {}
    void addSoundfile(const char*, const char*, Soundfile**) override {}

    void declare(FAUSTFLOAT* zone, const char* key, const char* value) override {
        if (zone == nullptr)
            return;
        const auto k = juce::String::fromUTF8(key != nullptr ? key : "").toLowerCase();
        devices::faust::applyFaustAnnotation(k.toStdString(), value != nullptr ? value : "",
                                             pendingByZone_[zone]);
    }

  private:
    void pushGroup(const char* label) {
        groupLabels_.push_back(juce::String(
            devices::faust::parseFaustLabel(label != nullptr ? label : "").cleanLabel));
    }

    bool inProxyGroup() const {
        for (const auto& groupLabel : std::views::reverse(groupLabels_)) {
            if (groupLabel == "Voices")
                return true;
            if (groupLabel.startsWith("Voice") ||
                (groupLabel.length() >= 2 && groupLabel[0] == 'V' &&
                 juce::CharacterFunctions::isDigit(groupLabel[1])))
                return false;
        }
        return false;
    }

    void emit(const char* rawLabel, FAUSTFLOAT* zone) {
        const auto parsed = devices::faust::parseFaustLabel(rawLabel != nullptr ? rawLabel : "");
        devices::faust::ControlMetadata merged = parsed.metadata;
        if (zone != nullptr) {
            if (auto it = pendingByZone_.find(zone); it != pendingByZone_.end()) {
                devices::faust::mergeFaustMetadata(merged, it->second);
                pendingByZone_.erase(it);
            }
        }
        if (zone == nullptr || inProxyGroup())
            return;
        if (merged.slotIndex >= 0) {
            zonesByIdx[merged.slotIndex].push_back(zone);
        } else {
            const auto name = juce::String(parsed.cleanLabel).toLowerCase();
            if (name == "freq" || name == "gain" || name == "gate" || name == "bend" ||
                name == "mpe_bend" || name == "timbre" || name == "pressure" ||
                name == "voice_phase")
                reservedByName[name].push_back(zone);
        }
    }

    std::vector<juce::String> groupLabels_;
    std::map<FAUSTFLOAT*, devices::faust::ControlMetadata> pendingByZone_;
};

constexpr float kCeiling = 0.9f;  // hard output ceiling

/// -100 dBFS: a mix stage under this for kMixStageHoldSeconds has rung out.
constexpr float kMixStageFloor = 1.0e-5f;
constexpr double kMixStageHoldSeconds = 0.25;
// A key's light spans this much of its voice's level.
constexpr float kKeyLevelFloorDb = -70.0f;
constexpr float kKeyLevelFullDb = -10.0f;

inline float midiNoteToHz(int note) {
    return 440.0f * std::pow(2.0f, (static_cast<float>(note) - 69.0f) / 12.0f);
}

FAUSTFLOAT* firstReserved(const PolyVoiceHarvester& harvester, const char* name) {
    auto it = harvester.reservedByName.find(name);
    return (it != harvester.reservedByName.end() && !it->second.empty()) ? it->second.front()
                                                                         : nullptr;
}

}  // namespace

// ===========================================================================

MagdaCompiledPolyInstrument::MagdaCompiledPolyInstrument() = default;
MagdaCompiledPolyInstrument::~MagdaCompiledPolyInstrument() = default;

std::vector<MagdaCompiledPolyInstrument::HostSlotInfo> MagdaCompiledPolyInstrument::slotInfos()
    const {
    using magda::ParameterScale;

    auto infos = voiceSlotInfos_;
    infos.resize(static_cast<size_t>(voiceSlotCount()) + (hasVoiceModes() ? 2 : 1));
    infos[static_cast<size_t>(voiceSlotCount())] = {.name = "Gain",
                                                    .unit = "dB",
                                                    .scale = ParameterScale::Linear,
                                                    .minValue = -24.0f,
                                                    .maxValue = 6.0f,
                                                    .defaultValue = -6.0f};
    if (hasVoiceModes())
        infos[static_cast<size_t>(voiceSlotCount()) + 1] = {.name = "Voice Mode",
                                                            .scale = ParameterScale::Discrete,
                                                            .minValue = 0.0f,
                                                            .maxValue = 2.0f,
                                                            .defaultValue = 0.0f,
                                                            .choices = {"Poly", "Mono", "Legato"}};
    return infos;
}

void MagdaCompiledPolyInstrument::reserveHeldNotes() {
    // Mono and Legato push onto the held-note stack from process(), so its
    // storage is taken on a thread that may allocate. handleMonoNoteOn() keeps
    // one entry per pitch, so the whole MIDI range is the most it can ever hold
    // and this is the only allocation it needs.
    //
    // Done at construction as well as in prepare(), so the guarantee does not
    // rest on a host having called prepare() first.
    heldNotes_.reserve(kMaxHeldNotes);
}

void MagdaCompiledPolyInstrument::initInstrument() {
    // The table first: the zone binding below runs over it, and a device with a
    // panel of its own decides how wide it is.
    reserveHeldNotes();
    voiceSlotInfos_ = voiceSlotInfos();
    buildHostParameters();

    constexpr int kProvisionalSampleRate = 44100;
    rebuildEngineState(kProvisionalSampleRate);
}

std::vector<float> MagdaCompiledPolyInstrument::renderPreviewHit(
    const std::vector<float>& realSlotValues, int numSamples) const {
    std::vector<float> hit(static_cast<size_t>(juce::jmax(0, numSamples)), 0.0f);
    std::unique_ptr<::dsp> voice(createVoiceDsp());
    if (voice == nullptr || hit.empty())
        return hit;

    // instanceInit, not init: classInit rewrites the class tables the device's voices read.
    voice->instanceInit(static_cast<int>(sampleRate_));
    PolyVoiceHarvester harvester;
    voice->buildUserInterface(&harvester);
    for (const auto& [slot, zones] : harvester.zonesByIdx)
        if (slot >= 0 && slot < static_cast<int>(realSlotValues.size()))
            for (FAUSTFLOAT* zone : zones)
                *zone = static_cast<FAUSTFLOAT>(realSlotValues[static_cast<size_t>(slot)]);
    const auto set = [&harvester](const char* name, FAUSTFLOAT value) {
        if (auto it = harvester.reservedByName.find(name); it != harvester.reservedByName.end())
            for (FAUSTFLOAT* zone : it->second)
                *zone = value;
    };
    set("freq", FAUSTFLOAT(261.63));
    set("gain", FAUSTFLOAT(1));
    set("gate", FAUSTFLOAT(1));

    const int outputs = voice->getNumOutputs();
    if (outputs <= 0)
        return hit;
    constexpr int kBlock = 256;
    std::vector<std::vector<FAUSTFLOAT>> buffers(static_cast<size_t>(outputs),
                                                 std::vector<FAUSTFLOAT>(kBlock));
    std::vector<FAUSTFLOAT*> channels;
    for (auto& buffer : buffers)
        channels.push_back(buffer.data());

    const int gain = gainSlot();
    const float trim =
        gain >= 0 && gain < static_cast<int>(realSlotValues.size())
            ? juce::Decibels::decibelsToGain(realSlotValues[static_cast<size_t>(gain)])
            : 1.0f;
    for (int start = 0; start < numSamples; start += kBlock) {
        const int n = juce::jmin(kBlock, numSamples - start);
        voice->compute(n, nullptr, channels.data());
        for (int i = 0; i < n; ++i) {
            float sum = 0.0f;
            for (const auto& buffer : buffers)
                sum += buffer[static_cast<size_t>(i)];
            hit[static_cast<size_t>(start + i)] = trim * sum / static_cast<float>(outputs);
        }
    }
    return hit;
}

void MagdaCompiledPolyInstrument::rebuildEngineState(int sampleRate) {
    sampleRate_ = sampleRate;
    poly_ = std::make_unique<mydsp_poly>(createVoiceDsp(), numVoices(), /*control*/ true,
                                         /*group*/ false);
    poly_->init(sampleRate);
    numOutputs_ = poly_->getNumOutputs();
    voiceLevels_.assign(static_cast<size_t>(numVoices()), {});
    renderPosition_ = 0;

    PolyVoiceHarvester harvester;
    poly_->buildUserInterface(&harvester);

    // Every slot the dsp pins an [idx:N] for; the rest stay empty and are
    // wrapper-only controls (Gain, Voice Mode).
    voiceZonesBySlot_.assign(static_cast<size_t>(hostSlotCountValue()), {});
    fannedNormalized_.assign(static_cast<size_t>(hostSlotCountValue()),
                             std::numeric_limits<float>::quiet_NaN());
    fannedBend_ = std::numeric_limits<float>::quiet_NaN();
    for (int i = 0; i < hostSlotCountValue(); ++i)
        if (auto it = harvester.zonesByIdx.find(i); it != harvester.zonesByIdx.end())
            voiceZonesBySlot_[static_cast<size_t>(i)] = it->second;
    voiceBendZones_.clear();
    if (auto it = harvester.reservedByName.find("bend"); it != harvester.reservedByName.end())
        voiceBendZones_ = it->second;

    // Harvested voice by voice, so each entry is the voice at that index in the table.
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    voiceExpression_.assign(impl->fVoiceTable.size(), {});
    voiceChannel_.assign(impl->fVoiceTable.size(), 1);
    voicePitch_.assign(impl->fVoiceTable.size(), -1);
    voiceShownLevel_.assign(impl->fVoiceTable.size(), 0.0f);
    for (size_t i = 0; i < impl->fVoiceTable.size(); ++i) {
        PolyVoiceHarvester voiceHarvester;
        impl->fVoiceTable[i]->buildUserInterface(&voiceHarvester);
        voiceExpression_[i] = {firstReserved(voiceHarvester, "mpe_bend"),
                               firstReserved(voiceHarvester, "timbre"),
                               firstReserved(voiceHarvester, "pressure")};
        // Spread so a chord's fresh voices do not start in phase.
        if (auto* phase = firstReserved(voiceHarvester, "voice_phase"))
            *phase = static_cast<FAUSTFLOAT>(std::fmod(static_cast<double>(i) * 0.6180339887, 1.0));
    }
    mpeChannels_.reset();

    mixDsp_.reset(createMixDsp());
    mixZonesBySlot_.assign(static_cast<size_t>(hostSlotCountValue()), {});
    if (mixDsp_ != nullptr) {
        jassert(numOutputs_ == 2 && mixDsp_->getNumInputs() == 2 && mixDsp_->getNumOutputs() == 2);
        mixDsp_->init(sampleRate);
        PolyVoiceHarvester mixHarvester;
        mixDsp_->buildUserInterface(&mixHarvester);
        for (const auto& [slot, zones] : mixHarvester.zonesByIdx)
            if (slot >= 0 && slot < hostSlotCountValue())
                mixZonesBySlot_[static_cast<size_t>(slot)] = zones;
    }
    mixQuietSamples_ = 0;
    mixWindowPeak_ = 0.0f;
    mixRinging_ = false;
    sustainPedal_ = 0.0f;

    // Dedicated mono voice (driven directly; the poly allocator skips idle
    // voices). Harvest its reserved freq/gain/gate plus its copy of each voice
    // macro zone.
    monoZonesBySlot_.assign(static_cast<size_t>(hostSlotCountValue()), nullptr);
    monoFreqZone_ = monoGainZone_ = monoGateZone_ = monoBendZone_ = nullptr;
    monoExpression_ = {};
    monoChannel_ = 1;
    if (hasVoiceModes()) {
        monoVoice_.reset(createVoiceDsp());
        monoVoice_->init(sampleRate);
        PolyVoiceHarvester monoH;
        monoVoice_->buildUserInterface(&monoH);
        for (int i = 0; i < hostSlotCountValue(); ++i)
            if (auto it = monoH.zonesByIdx.find(i);
                it != monoH.zonesByIdx.end() && !it->second.empty())
                monoZonesBySlot_[static_cast<size_t>(i)] = it->second.front();
        auto first = [](const std::map<juce::String, std::vector<FAUSTFLOAT*>>& mp,
                        const char* key) -> FAUSTFLOAT* {
            auto it = mp.find(key);
            return (it != mp.end() && !it->second.empty()) ? it->second.front() : nullptr;
        };
        monoFreqZone_ = first(monoH.reservedByName, "freq");
        monoGainZone_ = first(monoH.reservedByName, "gain");
        monoGateZone_ = first(monoH.reservedByName, "gate");
        monoBendZone_ = first(monoH.reservedByName, "bend");
        monoExpression_ = {first(monoH.reservedByName, "mpe_bend"),
                           first(monoH.reservedByName, "timbre"),
                           first(monoH.reservedByName, "pressure")};
    } else {
        monoVoice_.reset();
    }
    heldNotes_.clear();
    currentBend_ = 0.0f;
}

magda::ParameterInfo MagdaCompiledPolyInstrument::infoForSlot(int slotIndex) const {
    magda::ParameterInfo info;
    info.valueConvention = magda::ParameterValueConvention::Real;
    const auto& s =
        hostSlotInfo_[static_cast<size_t>(juce::jlimit(0, hostSlotCountValue() - 1, slotIndex))];
    info.minValue = s.minValue;
    info.maxValue = s.maxValue;
    info.defaultValue = s.defaultValue;
    info.unit = s.unit;
    info.scale = s.scale;
    if (std::isfinite(s.scaleAnchor))
        info.scaleAnchor = s.scaleAnchor;
    info.choices = s.choices;
    return info;
}

const magda::ParameterUtils::ParameterDomain& MagdaCompiledPolyInstrument::domainForSlot(
    int slotIndex) const {
    static const magda::ParameterUtils::ParameterDomain kEmpty;
    if (slotIndex < 0 || slotIndex >= static_cast<int>(slotDomains_.size()))
        return kEmpty;
    return slotDomains_[static_cast<size_t>(slotIndex)];
}

float MagdaCompiledPolyInstrument::slotRealValue(int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= hostSlotCountValue())
        return 0.0f;
    const float norm = hostParams_[static_cast<size_t>(slotIndex)]->getCurrentValue();
    return magda::ParameterUtils::normalizedToReal(norm, domainForSlot(slotIndex));
}

void MagdaCompiledPolyInstrument::buildHostParameters() {
    hostSlotInfo_ = slotInfos();

    // The domains first: every conversion after this one reads them, including
    // the per-block fan-out onto the voices.
    slotDomains_.clear();
    slotDomains_.reserve(hostSlotInfo_.size());
    for (int i = 0; i < hostSlotCountValue(); ++i)
        slotDomains_.push_back(magda::ParameterUtils::domainOf(infoForSlot(i)));

    hostParams_.clear();
    hostParams_.reserve(static_cast<size_t>(hostSlotCountValue()));
    for (int i = 0; i < hostSlotCountValue(); ++i) {
        const auto& slot = hostSlotInfo_[static_cast<size_t>(i)];
        hostParams_.push_back(std::make_unique<CompiledParameterValue>(
            magda::ParameterUtils::realToNormalized(slot.defaultValue, domainForSlot(i))));
    }
}

void MagdaCompiledPolyInstrument::prepare(const DevicePrepareContext& context) {
    rebuildEngineState(static_cast<int>(context.sampleRate));
    reserveHeldNotes();
    scratchOut_.setSize(std::max(numOutputs_, 2), context.maximumBlockSize, false, true, true);
    if (mixDsp_ != nullptr)
        mixOut_.setSize(numOutputs_, context.maximumBlockSize, false, true, true);
    outPtrs_.assign(static_cast<size_t>(std::max(numOutputs_, 2)), nullptr);
    limEnv_ = 0.0f;
}

void MagdaCompiledPolyInstrument::release() {
    scratchOut_.setSize(0, 0);
    mixOut_.setSize(0, 0);
    outPtrs_.clear();
}

int MagdaCompiledPolyInstrument::readVoiceModeIndex() const {
    const int slot = voiceModeSlot();
    if (slot < 0)
        return Poly;
    return juce::jlimit(0, 2, static_cast<int>(std::lround(slotRealValue(slot))));
}

void MagdaCompiledPolyInstrument::writeSlotZones(int slot, float real) {
    if (slot == sustainSlot())
        real = std::max(real, sustainPedal_);
    const auto index = static_cast<size_t>(slot);
    // Reused poly voices never portamento.
    const FAUSTFLOAT polyReal = (slot == glideVoiceSlot()) ? FAUSTFLOAT(0) : FAUSTFLOAT(real);
    for (FAUSTFLOAT* zone : voiceZonesBySlot_[index])
        if (zone)
            *zone = polyReal;
    for (FAUSTFLOAT* zone : mixZonesBySlot_[index])
        *zone = static_cast<FAUSTFLOAT>(real);
    if (hasVoiceModes() && monoZonesBySlot_[index])
        *monoZonesBySlot_[index] = static_cast<FAUSTFLOAT>(real);
}

void MagdaCompiledPolyInstrument::setSustainPedal(float position) {
    sustainPedal_ = position;
    if (sustainSlot() >= 0)
        writeSlotZones(sustainSlot(), slotRealValue(sustainSlot()));
}

void MagdaCompiledPolyInstrument::clearMixStage() {
    if (mixDsp_ != nullptr)
        mixDsp_->instanceClear();
    mixQuietSamples_ = 0;
    mixWindowPeak_ = 0.0f;
    mixRinging_ = false;
}

void MagdaCompiledPolyInstrument::runMixStage(int samples) {
    const auto* impl = static_cast<const mydsp_poly*>(poly_.get());
    const bool voicesSounding = std::ranges::any_of(
        impl->fVoiceTable, [](const auto* voice) { return voice->fCurNote != kFreeVoice; });
    if (!voicesSounding && !mixRinging_)
        return;
    mixRinging_ = true;

    // Faust's scalar code may write one output before it reads the other input.
    FAUSTFLOAT* inputs[] = {scratchOut_.getWritePointer(0), scratchOut_.getWritePointer(1)};
    FAUSTFLOAT* outputs[] = {mixOut_.getWritePointer(0), mixOut_.getWritePointer(1)};
    mixDsp_->compute(samples, inputs, outputs);
    for (int ch = 0; ch < 2; ++ch)
        scratchOut_.copyFrom(ch, 0, mixOut_, ch, 0, samples);

    // Judged per window of the voice-level grid, so the host's buffer size cannot move it (#2436).
    mixWindowPeak_ = voicesSounding
                         ? std::numeric_limits<float>::max()
                         : std::max(mixWindowPeak_, scratchOut_.getMagnitude(0, samples));
    if ((renderPosition_ + samples) % kVoiceLevelWindowSamples != 0)
        return;
    mixQuietSamples_ =
        mixWindowPeak_ < kMixStageFloor ? mixQuietSamples_ + kVoiceLevelWindowSamples : 0;
    mixWindowPeak_ = 0.0f;
    if (static_cast<double>(mixQuietSamples_) >= kMixStageHoldSeconds * sampleRate_)
        clearMixStage();
}

void MagdaCompiledPolyInstrument::resetAllVoices() {
    limEnv_ = 0.0f;
    // A stopped clip never sends its pedal-up either.
    setSustainPedal(0.0f);
    clearMixStage();
    if (poly_)
        poly_->ctrlChange(0, 123, 0);  // All Notes Off
    if (monoVoice_)
        monoVoice_->instanceClear();
    heldNotes_.clear();
    if (monoGateZone_)
        *monoGateZone_ = 0.0f;
    mpeChannels_.reset();
}

void MagdaCompiledPolyInstrument::ExpressionZones::write(
    const MpeChannelState::Dimensions& dims) const {
    if (bend)
        *bend = dims.semitones;
    if (timbre)
        *timbre = dims.timbre;
    if (pressure)
        *pressure = dims.pressure;
}

void MagdaCompiledPolyInstrument::followMpeChannel(int channel) {
    const auto& dims = mpeChannels_[channel];
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    const auto voices = std::min(voiceExpression_.size(), impl->fVoiceTable.size());
    // A releasing voice keeps what it had: its channel may already carry the next note.
    for (size_t i = 0; i < voices; ++i) {
        const int note = impl->fVoiceTable[i]->fCurNote;
        if (voiceChannel_[i] == channel && (note >= 0 || note == kLegatoVoice))
            voiceExpression_[i].write(dims);
    }
    if (monoChannel_ == channel && !heldNotes_.empty())
        monoExpression_.write(dims);
}

void MagdaCompiledPolyInstrument::strikePolyVoice(int channel, int pitch, int velocity) {
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    auto* struck = impl->keyOn(channel, pitch, velocity);
    for (size_t i = 0; i < std::min(voiceExpression_.size(), impl->fVoiceTable.size()); ++i)
        if (static_cast<MapUI*>(impl->fVoiceTable[i]) == struck) {
            voiceChannel_[i] = channel;
            voicePitch_[i] = pitch;
            voiceExpression_[i].write(mpeChannels_[channel]);
            break;
        }
}

void MagdaCompiledPolyInstrument::reportKeys(devices::keys::KeysTelemetry& telemetry,
                                             int numSamples) {
    // A low note's level dips between its cycles, so the reported one falls no faster than this.
    constexpr double kFallSeconds = 0.08;
    const auto fall = static_cast<float>(
        std::exp(-static_cast<double>(numSamples) / (kFallSeconds * sampleRate_)));

    std::array<float, 128> levels{};
    std::array<bool, 128> down{};
    const auto* impl = static_cast<const mydsp_poly*>(poly_.get());
    const auto voices =
        impl != nullptr ? std::min(voicePitch_.size(), impl->fVoiceTable.size()) : size_t{0};
    for (size_t i = 0; i < voices; ++i) {
        const auto* voice = impl->fVoiceTable[i];
        auto& shown = voiceShownLevel_[i];
        if (voice->fCurNote == kFreeVoice || voicePitch_[i] < 0 || voicePitch_[i] > 127) {
            shown = 0.0f;
            continue;
        }
        shown = std::max(static_cast<float>(voice->fLevel), shown * fall);
        const float ring = juce::jmap(juce::Decibels::gainToDecibels(shown, kKeyLevelFloorDb),
                                      kKeyLevelFloorDb, kKeyLevelFullDb, 0.0f, 1.0f);
        const auto key = static_cast<size_t>(voicePitch_[i]);
        levels[key] = std::max(levels[key], juce::jlimit(0.0f, 1.0f, ring));
        down[key] = down[key] || voice->fCurNote >= 0 || voice->fCurNote == kLegatoVoice;
    }
    for (int note = 0; note < 128; ++note)
        telemetry.setKey(note, levels[static_cast<size_t>(note)], down[static_cast<size_t>(note)]);
    telemetry.setSustain(sustainSlot() >= 0 ? std::max(sustainPedal_, slotRealValue(sustainSlot()))
                                            : 0.0f);
}

void MagdaCompiledPolyInstrument::releasePolyVoicesForPitch(int pitch) {
    // poly_ is always constructed as mydsp_poly in rebuildEngineState().
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    if (impl == nullptr)
        return;

    for (auto* voice : impl->fVoiceTable) {
        if (voice == nullptr)
            continue;
        if (voice->fCurNote == pitch ||
            (voice->fCurNote == kLegatoVoice && voice->fNextNote == pitch))
            voice->keyOff(/*hard*/ false);
    }
}

void MagdaCompiledPolyInstrument::releaseAllVoices() {
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    if (impl != nullptr)
        for (auto* voice : impl->fVoiceTable)
            // Only what is sounding: keyOff marks a free voice as releasing,
            // and that moves which voice every later note-on is handed (#2440).
            if (voice != nullptr && (voice->fCurNote >= 0 || voice->fCurNote == kLegatoVoice))
                voice->keyOff(/*hard*/ false);

    // The pedal-up is not coming either.
    setSustainPedal(0.0f);
    heldNotes_.clear();
    if (monoGateZone_)
        *monoGateZone_ = 0.0f;
}

bool MagdaCompiledPolyInstrument::isIdle(const DeviceProcessContext& context) const {
    if (context.midiIn != nullptr &&
        (context.midiIn->size() > 0 || context.midiIn->isAllNotesOff()))
        return false;

    // Decays on silence too, so it only stops moving once it has reached zero.
    if (gainSlot() >= 0 && limEnv_ != 0.0f)
        return false;

    if (mixRinging_)
        return false;

    const auto* impl = static_cast<const mydsp_poly*>(poly_.get());
    return impl != nullptr && std::ranges::all_of(impl->fVoiceTable, [](const auto* voice) {
               return voice->fCurNote == kFreeVoice;
           });
}

void MagdaCompiledPolyInstrument::snapshotVoiceStates() {
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    if (impl == nullptr)
        return;

    const auto voices = std::min(voiceLevels_.size(), impl->fVoiceTable.size());
    for (size_t i = 0; i < voices; ++i)
        voiceLevels_[i].noteBeforeCompute = impl->fVoiceTable[i]->fCurNote;
}

void MagdaCompiledPolyInstrument::foldVoiceLevels(int samples) {
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    if (impl == nullptr)
        return;

    const auto voices = std::min(voiceLevels_.size(), impl->fVoiceTable.size());
    for (size_t i = 0; i < voices; ++i) {
        auto* voice = impl->fVoiceTable[i];
        auto& level = voiceLevels_[i];

        // A voice the engine did not compute left its level from whenever it
        // last sounded, and a free one starts its next note with a clean window.
        if (level.noteBeforeCompute == kFreeVoice) {
            level.sumSquares = 0.0;
            level.samples = 0;
            continue;
        }

        // Put back what compute() freed: the level of one call is not the
        // window's, and the window is where the decision belongs (#2436).
        if (level.noteBeforeCompute == kReleaseVoice && voice->fCurNote == kFreeVoice)
            voice->fCurNote = kReleaseVoice;

        // mixCheckVoice returns the RMS of the call it was handed, so the
        // window's RMS is the sample-weighted mean of the squares.
        level.sumSquares += static_cast<double>(voice->fLevel) * voice->fLevel * samples;
        level.samples += samples;
    }
}

void MagdaCompiledPolyInstrument::closeVoiceLevelWindow() {
    auto* impl = static_cast<mydsp_poly*>(poly_.get());
    if (impl == nullptr)
        return;

    const auto voices = std::min(voiceLevels_.size(), impl->fVoiceTable.size());
    for (size_t i = 0; i < voices; ++i) {
        auto* voice = impl->fVoiceTable[i];
        auto& level = voiceLevels_[i];

        if (voice->fCurNote == kReleaseVoice && level.samples > 0 &&
            std::sqrt(level.sumSquares / level.samples) < VOICE_STOP_LEVEL)
            voice->fCurNote = kFreeVoice;

        level.sumSquares = 0.0;
        level.samples = 0;
    }
}

bool MagdaCompiledPolyInstrument::handleMonoNoteOn(int note, int velocity, int channel, int mode) {
    const float g = static_cast<float>(velocity) / 127.0f;
    const bool wasEmpty = heldNotes_.empty();

    // One entry per pitch, so a repeat note-on for a pitch already down moves it
    // to the top of the stack rather than adding a second copy of it.
    //
    // Two reasons, and the second is why the stack can be sized once and never
    // grown. A pitch held twice needs two note-offs to be let go, and one of the
    // two is all an unbalanced stream sends -- the same duplicate on/off
    // delivery releasePolyVoicesForPitch() exists to survive on the poly side,
    // where a recorded clip playing back merged with the live input that fed it
    // sends a pitch twice. Appending would strand it here as permanently held.
    // And appending has no bound: MIDI note numbers stop at 128 but note-ons do
    // not, so the stack would keep growing and reallocate under process().
    for (auto it = heldNotes_.begin(); it != heldNotes_.end(); ++it)
        if (it->note == note) {
            heldNotes_.erase(it);
            break;
        }
    heldNotes_.push_back({note, g, channel});
    monoChannel_ = channel;
    monoExpression_.write(mpeChannels_[channel]);
    if (monoFreqZone_)
        *monoFreqZone_ = midiNoteToHz(note);
    if (monoGainZone_)
        *monoGainZone_ = g;
    if (wasEmpty) {
        if (monoGateZone_)
            *monoGateZone_ = 1.0f;  // clean attack from silence
        return false;
    }
    if (mode == Mono) {
        if (monoGateZone_)
            *monoGateZone_ = 0.0f;  // drop; caller raises after one sample to retrigger
        return true;
    }
    return false;  // Legato: change pitch only, envelope keeps running
}

void MagdaCompiledPolyInstrument::handleMonoNoteOff(int note) {
    for (auto it = heldNotes_.rbegin(); it != heldNotes_.rend(); ++it)
        if (it->note == note) {
            heldNotes_.erase(std::next(it).base());
            break;
        }
    if (heldNotes_.empty()) {
        if (monoGateZone_)
            *monoGateZone_ = 0.0f;  // last note released -> envelope release
    } else {
        monoChannel_ = heldNotes_.back().channel;
        monoExpression_.write(mpeChannels_[monoChannel_]);
        if (monoFreqZone_)
            *monoFreqZone_ = midiNoteToHz(heldNotes_.back().note);  // legato return
    }
}

void MagdaCompiledPolyInstrument::reset() {
    // Called from the message thread (resetSynthsOnTrack after a
    // record pass). Defer the actual voice flush to the audio thread — see
    // pendingVoiceFlush_.
    pendingVoiceFlush_.store(true, std::memory_order_release);
}

void MagdaCompiledPolyInstrument::process(DeviceProcessContext& context) {
    if (!poly_ || context.numSamples() <= 0)
        return;

    if (pendingVoiceFlush_.exchange(false, std::memory_order_acq_rel))
        resetAllVoices();

    // Stop mid-note doesn't deliver note-offs, so a sounding clip voice would
    // hang gated-on. Flush every voice on the playing->stopped edge.
    if (wasPlaying_ && !context.isPlaying)
        resetAllVoices();
    wasPlaying_ = context.isPlaying;

    auto audio = juceAudio(context);
    const int n = context.numSamples();
    const int hostChannels = audio.getNumChannels();
    if (hostChannels <= 0 || numOutputs_ <= 0 || scratchOut_.getNumSamples() <= 0)
        return;

    const int mode = (hasVoiceModes() && monoVoice_) ? readVoiceModeIndex() : Poly;
    if (mode != lastVoiceMode_) {
        resetAllVoices();  // flush hung notes when switching Poly <-> Mono/Legato
        lastVoiceMode_ = mode;
        std::ranges::fill(fannedNormalized_, std::numeric_limits<float>::quiet_NaN());
        fannedBend_ = std::numeric_limits<float>::quiet_NaN();
    }

    // compute() would mix silence and move nothing but the window grid, and the fan-out below
    // lands on voices that are not computed.
    if (mode == Poly && isIdle(context)) {
        renderPosition_ += n;
        for (auto& level : voiceLevels_)
            level = {};
        return;
    }

    // Fan each voice macro that moved out to every poly voice (Glide forced to 0 so reused
    // voices never portamento) and to the mono voice (real value, incl. Glide). The zones
    // hold what they were last handed; a rebuilt engine forgets, and clears the cache.
    for (int slot = 0; slot < hostSlotCountValue(); ++slot) {
        const float norm = hostParams_[static_cast<size_t>(slot)]->getCurrentValue();
        auto& fanned = fannedNormalized_[static_cast<size_t>(slot)];
        if (norm == fanned)
            continue;
        fanned = norm;

        writeSlotZones(slot, magda::ParameterUtils::normalizedToReal(norm, domainForSlot(slot)));
    }

    // The wheel's last position, so a rebuilt engine state picks up where the
    // player left it rather than snapping back to centre.
    if (currentBend_ != fannedBend_) {
        fannedBend_ = currentBend_;
        for (FAUSTFLOAT* zone : voiceBendZones_)
            if (zone)
                *zone = currentBend_;
        if (monoBendZone_)
            *monoBendZone_ = currentBend_;
    }

    ::dsp* active =
        (mode == Poly) ? static_cast<::dsp*>(poly_.get()) : static_cast<::dsp*>(monoVoice_.get());

    // Only the poly engine allocates voices; the mono voice is driven by hand.
    const bool windowedVoices = (mode == Poly && poly_ != nullptr);

    const bool hasOutputStage = gainSlot() >= 0;
    const float gain =
        hasOutputStage ? juce::Decibels::decibelsToGain(slotRealValue(gainSlot())) : 1.0f;
    outPtrs_.resize(static_cast<size_t>(numOutputs_));
    const int scratchCh = scratchOut_.getNumChannels();
    const int maxChunk = std::min(MIX_BUFFER_SIZE, scratchOut_.getNumSamples());

    // Render [segStart, segStart+segLen) from the active engine, apply gain + peak
    // limiter + NaN panic, and ADD into destBuffer. Chunked to MIX_BUFFER_SIZE.
    auto renderSegment = [&](int segStart, int segLen) {
        int done = 0;
        while (done < segLen) {
            // Cut on the voice-level grid as well as the block, so a window is
            // the same stretch of the render whatever the host's buffer is.
            const int windowLeft = static_cast<int>(kVoiceLevelWindowSamples -
                                                    renderPosition_ % kVoiceLevelWindowSamples);
            const int chunk = std::min({segLen - done, maxChunk, windowLeft});
            for (int ch = 0; ch < numOutputs_; ++ch)
                outPtrs_[static_cast<size_t>(ch)] = scratchOut_.getWritePointer(ch % scratchCh);

            if (windowedVoices)
                snapshotVoiceStates();
            active->compute(chunk, nullptr, outPtrs_.data());
            if (windowedVoices) {
                foldVoiceLevels(chunk);
                if ((renderPosition_ + chunk) % kVoiceLevelWindowSamples == 0)
                    closeVoiceLevelWindow();
            }
            if (mixDsp_ != nullptr)
                runMixStage(chunk);
            renderPosition_ += chunk;

            // Gain, peak limiter and NaN panic, for a device that leaves its
            // output stage to the wrapper. A synth whose dsp trims and
            // soft-clips per voice has already done all three.
            if (hasOutputStage)
                for (int i = 0; i < chunk; ++i) {
                    float mono = scratchOut_.getSample(0, i) * gain;
                    if (!std::isfinite(mono)) {
                        limEnv_ = 0.0f;
                        active->instanceClear();
                        clearMixStage();
                        for (int ch = 0; ch < numOutputs_; ++ch)
                            scratchOut_.setSample(ch, i, 0.0f);
                        continue;
                    }
                    limEnv_ = juce::jmax(std::abs(mono), limEnv_ * 0.9997f);
                    const float factor = (limEnv_ > kCeiling) ? (kCeiling / limEnv_) : 1.0f;
                    for (int ch = 0; ch < numOutputs_; ++ch) {
                        float v = scratchOut_.getSample(ch, i) * gain * factor;
                        v = juce::jlimit(-kCeiling, kCeiling, v);
                        scratchOut_.setSample(ch, i, v);
                    }
                }

            for (int ch = 0; ch < hostChannels; ++ch) {
                const int srcCh = (numOutputs_ == 1) ? 0 : (ch % numOutputs_);
                audio.addFrom(ch, segStart + done, scratchOut_, srcCh, 0, chunk);
            }
            done += chunk;
        }
    };

    // Walk MIDI in time order, rendering audio between events so note timing (and
    // the Mono retrigger gate edge) is sample-accurate within the block.
    int cursor = 0;
    if (context.midiIn != nullptr) {
        // All-notes-off arrives beside the events rather than among them: a
        // juce::MidiBuffer has nowhere to put it, so the engine carries it on
        // the port (#2418). Whatever raised it has taken the note-offs away
        // with it, so anything still sounding will never be told to stop.
        const DeviceMidiInput in(*context.midiIn, sampleRate_);
        if (in.isAllNotesOff())
            releaseAllVoices();

        for (int eventIndex = 0; eventIndex < in.size(); ++eventIndex) {
            const auto m = in.message(eventIndex);
            int evSample = midiEventPosition(m.getTimeStamp(), sampleRate_).sample;
            evSample = juce::jlimit(cursor, n, evSample);  // clamp + keep monotonic
            renderSegment(cursor, evSample - cursor);
            cursor = evSample;

            if (const int channel = mpeChannels_.apply(m); channel > 0)
                followMpeChannel(channel);

            if (m.isControllerOfType(64) && sustainSlot() >= 0)
                setSustainPedal(static_cast<float>(m.getControllerValue()) / 127.0f);
            else if (m.isControllerOfType(121))  // reset all controllers
                setSustainPedal(0.0f);
            else if (m.isAllSoundOff())
                clearMixStage();

            if (m.isPitchWheel()) {
                if (!mpe::isMemberChannel(m.getChannel())) {
                    currentBend_ = static_cast<float>(m.getPitchWheelValue() - 8192) / 8192.0f;
                    fannedBend_ = currentBend_;
                    for (FAUSTFLOAT* zone : voiceBendZones_)
                        if (zone)
                            *zone = currentBend_;
                    if (monoBendZone_)
                        *monoBendZone_ = currentBend_;
                }
            } else if (mode == Poly) {
                if (m.isNoteOn()) {
                    // Release any voice still sounding this pitch before
                    // re-triggering, so the allocator never accumulates orphan
                    // voices that would hang (one voice per pitch).
                    releasePolyVoicesForPitch(m.getNoteNumber());
                    strikePolyVoice(m.getChannel(), m.getNoteNumber(), m.getVelocity());
                    strikePulse_.fetch_add(1, std::memory_order_relaxed);
                } else if (m.isNoteOff()) {
                    // Release ALL voices of this pitch (not just the oldest):
                    // with merged duplicate streams (recorded clip + live
                    // monitored input) note-on/off counts can be unbalanced,
                    // and any note-off must be able to silence every voice of
                    // its pitch so nothing stays stuck.
                    releasePolyVoicesForPitch(m.getNoteNumber());
                } else if (m.isController()) {
                    poly_->ctrlChange(m.getChannel(), m.getControllerNumber(),
                                      m.getControllerValue());
                }
            } else {
                if (m.isNoteOn()) {
                    strikePulse_.fetch_add(1, std::memory_order_relaxed);
                    if (handleMonoNoteOn(m.getNoteNumber(), m.getVelocity(), m.getChannel(),
                                         mode)) {
                        // One-sample gate-low renders the falling edge; raising it
                        // again gives the rising edge that retriggers.
                        const int low = std::min(1, n - cursor);
                        renderSegment(cursor, low);
                        cursor += low;
                        if (monoGateZone_)
                            *monoGateZone_ = 1.0f;
                    }
                } else if (m.isNoteOff()) {
                    handleMonoNoteOff(m.getNoteNumber());
                } else if (m.isController() &&
                           (m.getControllerNumber() == 120 || m.getControllerNumber() == 123)) {
                    heldNotes_.clear();
                    if (monoGateZone_)
                        *monoGateZone_ = 0.0f;
                }
            }
        }
    }
    renderSegment(cursor, n - cursor);
}

DeviceParameterHandle MagdaCompiledPolyInstrument::getSlotParameter(int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= hostSlotCountValue())
        return {};
    return hostParams_[static_cast<size_t>(slotIndex)]->handle();
}

const MagdaCompiledPolyInstrument::HostSlotInfo& MagdaCompiledPolyInstrument::getSlotInfo(
    int slotIndex) const {
    static const HostSlotInfo kEmpty;
    if (slotIndex < 0 || slotIndex >= hostSlotCountValue())
        return kEmpty;
    return hostSlotInfo_[static_cast<size_t>(slotIndex)];
}

float MagdaCompiledPolyInstrument::displayValueToNativeValue(int slotIndex,
                                                             float displayValue) const {
    if (slotIndex < 0 || slotIndex >= hostSlotCountValue())
        return displayValue;
    return magda::ParameterUtils::realToNormalized(displayValue, domainForSlot(slotIndex));
}

float MagdaCompiledPolyInstrument::nativeValueToDisplayValue(int slotIndex,
                                                             float nativeValue) const {
    if (slotIndex < 0 || slotIndex >= hostSlotCountValue())
        return nativeValue;
    return magda::ParameterUtils::normalizedToReal(nativeValue, domainForSlot(slotIndex));
}

}  // namespace magda::daw::audio::compiled
