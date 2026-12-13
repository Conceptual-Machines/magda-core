// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "devices/keys/Keys.hpp"
#include "plugins/SdkDeviceAdapter.hpp"

namespace magda::daw::audio {

/// Keys in the app: devices::Keys, which also runs through the SDK hosts.
class KeysPlugin : public SdkDeviceAdapter {
  public:
    KeysPlugin() : SdkDeviceAdapter(std::make_unique<devices::Keys>()) {}

    static constexpr const char* xmlTypeName = devices::Keys::xmlTypeName;

    static const char* getPluginName() {
        return devices::Keys::kName;
    }
};

}  // namespace magda::daw::audio
