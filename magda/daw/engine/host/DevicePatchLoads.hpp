// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file DevicePatchLoads.hpp
 * @brief The live model, brought in line with what the patch compiler has ready.
 *
 * A device is judged by the source it holds now rather than by the compile that was started for
 * it, so one that was removed, replaced or edited meanwhile needs no bookkeeping, and neither
 * does an undo that puts a loading device back.
 */

namespace magda::daw::engine_host {

/**
 * @brief Completes each loading device whose patch is ready, and starts the compile of one whose
 *        source nobody has asked for.
 *
 * Completing keeps the saved parameters and adds what the patch declares. A patch that failed
 * completes too: the device then runs its default one with the saved source still editable.
 * Message thread; does nothing while no DevicePatchCompiler is active.
 */
void reconcilePatchLoads();

/** @brief Compiles the patch of every loading device and completes it, before returning. */
void finishPatchLoads();

}  // namespace magda::daw::engine_host
