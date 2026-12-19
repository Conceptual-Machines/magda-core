// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <memory>

namespace magda {
struct ChainNodePath;
}

namespace magda::daw::audio {
class MagdaDevice;
}

namespace magda::daw::ui {

/// How a UI reaches the device rendering behind its slot, asked on every read on the message
/// thread. Null or empty means nothing renders there now.
using RenderedDeviceQuery = std::function<std::shared_ptr<magda::daw::audio::MagdaDevice>()>;

using RenderedDeviceResolver =
    std::function<std::shared_ptr<magda::daw::audio::MagdaDevice>(const magda::ChainNodePath&)>;

/// A query over the path @p path holds now, resolved by @p resolve. Null once the path's owner
/// is gone, so a copy that outlives its slot reads nothing rather than a freed slot.
inline RenderedDeviceQuery queryFollowing(std::weak_ptr<const magda::ChainNodePath> path,
                                          RenderedDeviceResolver resolve) {
    return [path = std::move(path),
            resolve = std::move(resolve)]() -> std::shared_ptr<magda::daw::audio::MagdaDevice> {
        const auto current = path.lock();
        return current != nullptr && resolve ? resolve(*current) : nullptr;
    };
}

}  // namespace magda::daw::ui
