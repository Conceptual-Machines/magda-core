// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>
#include <optional>
#include <string>

#include "magda/daw/core/AppPaths.hpp"

namespace magda::test {

/// Clears MAGDA_PRESETS_DIR for a test that points presets at a scratch folder through Config:
/// the variable outranks Config, so a developer's own setting would redirect the test (#3678).
class ScopedPresetEnvironment {
  public:
    ScopedPresetEnvironment() {
        if (const auto* value = std::getenv(kName))
            previous_ = value;
        set("");
    }

    ~ScopedPresetEnvironment() {
        set(previous_.value_or(""));
        paths::resolve();
    }

    ScopedPresetEnvironment(const ScopedPresetEnvironment&) = delete;
    ScopedPresetEnvironment& operator=(const ScopedPresetEnvironment&) = delete;

  private:
    static constexpr const char* kName = "MAGDA_PRESETS_DIR";

    static void set(const std::string& value) {
#if defined(_WIN32)
        _putenv_s(kName, value.c_str());
#else
        if (value.empty())
            unsetenv(kName);
        else
            setenv(kName, value.c_str(), 1);
#endif
    }

    std::optional<std::string> previous_;
};

}  // namespace magda::test
