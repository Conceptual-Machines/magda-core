// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <bitset>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

/**
 * @file ModulatorType.hpp
 * @brief Modulator kinds registered beside the built-in ones: an extension's (#3638), and core's
 *        Articulations (#3922).
 *
 * A type compiles a modulator's saved state into a ModulatorProgram off the audio thread; the
 * engine runs it through a ModulatorVoice that survives recompiles, so editing the state does
 * not restart it. The voice writes one output per link, in the order of ModInfo::links.
 */

namespace magda {

struct ModInfo;

/** @brief A note or state select an extension modulator hears, at its sample of the block. */
struct ModulatorNote {
    enum class Kind : std::uint8_t {
        On,
        Off,
        AllOff,
        /// The articulation lane chose the state numbered @ref note on the modulator's device, as
        /// NamedDeviceStates publishes it (#3885).
        State,
    };

    int sample = 0;
    Kind kind = Kind::On;
    int channel = 1;  ///< 1 to 16; unset for AllOff and State
    int note = 0;     ///< 0 to 127; unset for AllOff
    float velocity = 0.0f;
};

/** @brief One block, as a ModulatorVoice is given it. */
struct ModulatorBlock {
    int numSamples = 0;
    double sampleRate = 44100.0;
    /// The track's notes reaching the modulator in this block, in sample order. A block with
    /// more than the queue holds ends in an AllOff, so a voice never misses a release.
    std::span<const ModulatorNote> notes;
};

class ModulatorProgram;

/** @brief Where one extension modulator has got to. Built off the audio thread, run on it. */
class ModulatorVoice {
  public:
    virtual ~ModulatorVoice() = default;

    /// Advances over @p block and writes each link's output, 0 to 1, into @p outputs.
    /// Audio thread: no allocation, no locks. @p program is the latest compile of the state.
    virtual void process(const ModulatorProgram& program, const ModulatorBlock& block,
                         std::span<float> outputs) = 0;

    /// Audio thread: one number for the modulator's display, a whole one up to 2^24.
    virtual float reading() const {
        return 0.0f;
    }
};

/** @brief What one extension modulator is, compiled from its state. Immutable once built. */
class ModulatorProgram {
  public:
    virtual ~ModulatorProgram() = default;

    /// Off the audio thread, for a modulator with no voice to carry on.
    virtual std::unique_ptr<ModulatorVoice> createVoice(double sampleRate) const = 0;

    // The last reference can drop on the render-ahead thread: a destructor only frees memory.
};

/** @brief What a link's output does to its parameter. */
enum class ModulatorOutput {
    /// Added through the link's amount, as the built-in kinds do.
    Offset,
    /// Replaces the parameter's stored value; automation still wins, and other links add on top.
    Hold,
};

/** @brief One registered modulator type. */
struct ModulatorTypeSpec {
    juce::String id;
    juce::String displayName;
    ModulatorOutput output = ModulatorOutput::Offset;
    /// The state a new modulator of this type starts with.
    juce::var defaultState;
    /// Builds the program for @p mod, off the audio thread; null leaves its links inert.
    std::function<std::shared_ptr<const ModulatorProgram>(const ModInfo& mod)> compile;
    /// The keys @p mod takes for itself: no device on its track gets them. A type with this hears
    /// its notes at the start of the track, ahead of every device.
    std::function<std::bitset<128>(const ModInfo& mod)> switchKeys = {};
};

/// Adds @p spec. False for an empty id, a missing compile, or an id already taken.
/// Safe from a static initialiser.
bool registerModulatorType(ModulatorTypeSpec spec);

/// The type registered as @p id, or null. The pointer lives as long as the process.
const ModulatorTypeSpec* findModulatorType(const juce::String& id);

/// Every registered type, in registration order.
std::vector<const ModulatorTypeSpec*> modulatorTypes();

}  // namespace magda
