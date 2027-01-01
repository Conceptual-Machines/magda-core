// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "devices/faust/effects/Transient.hpp"
#include "plugins/compiled/CompiledEffectPlugin.hpp"

namespace magda::daw::audio::compiled {

using MagdaTransientCompiledPlugin = CompiledEffectPlugin<devices::faust::Transient>;

}  // namespace magda::daw::audio::compiled
