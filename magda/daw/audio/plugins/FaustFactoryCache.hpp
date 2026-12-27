// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

class dsp_factory;

namespace magda::daw::audio {
enum class PatchStatus;
}

namespace magda::faust {

/** @brief How many compiled factories stay cached with no device using them. */
constexpr std::size_t kMaxIdleFactories = 32;

/** @brief What sharedFactory() does with a source that has already failed to compile. */
enum class FailedCompile { Retry, Reuse };

/**
 * @brief The compiled factory for @p source, compiling only when no cached one matches.
 *
 * Loading a preset builds each device several times over, and the compile is nearly all of the
 * cost. A match has the same name, source and arguments, and unchanged imported files. Holders
 * must delete their DSP instances before letting go of the factory.
 *
 * Any thread. libfaust compiles one source at a time, so a compile waits for the one running;
 * a match does not.
 *
 * @return null with @p errorOut filled when the compile fails, or failed before under Reuse.
 */
std::shared_ptr<::dsp_factory> sharedFactory(const std::string& name, const std::string& source,
                                             const std::vector<std::string>& arguments,
                                             std::string& errorOut,
                                             FailedCompile failed = FailedCompile::Retry);

/** @brief Whether sharedFactory() would answer without compiling. Never waits for a compile. */
daw::audio::PatchStatus factoryStatus(const std::string& name, const std::string& source,
                                      const std::vector<std::string>& arguments);

/**
 * @brief Whether one thread may compile while another builds and deletes DSP instances.
 *
 * Not with the interpreter: its instances use the table of factories that a compile adds to.
 */
bool canCompileInBackground();

/** @brief How many times sharedFactory() has run the compiler, for tests. */
int factoryCompileCount();

/** @brief How many of those the calling thread ran. */
int factoryCompilesOnThisThread();

}  // namespace magda::faust
