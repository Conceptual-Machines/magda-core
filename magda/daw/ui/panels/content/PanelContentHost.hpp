// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <vector>

#include "PanelContent.hpp"

namespace magda::daw::ui {

/**
 * @brief Something that shows panel contents and can hand a live one to another host, so moving
 *        a content keeps its state (#3550, #3835). Message thread only.
 */
class PanelContentHost {
  public:
    PanelContentHost() {
        hosts().push_back(this);
    }
    virtual ~PanelContentHost() {
        std::erase(hosts(), this);
    }

    PanelContentHost(const PanelContentHost&) = delete;
    PanelContentHost& operator=(const PanelContentHost&) = delete;

  protected:
    /** @brief The live content of @p type from whichever other host gives it up, or nullptr. */
    std::unique_ptr<PanelContent> takeContentFromOtherHost(PanelContentType type) {
        for (auto* host : hosts())
            if (host != this)
                if (auto content = host->releaseContent(type))
                    return content;
        return nullptr;
    }

  private:
    /** @brief Give up the content of @p type; nullptr to keep it, or when there is none. */
    virtual std::unique_ptr<PanelContent> releaseContent(PanelContentType type) = 0;

    static std::vector<PanelContentHost*>& hosts() {
        static std::vector<PanelContentHost*> live;
        return live;
    }
};

}  // namespace magda::daw::ui
