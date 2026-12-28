// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SvgButton.hpp"

#include <juce_graphics/juce_graphics.h>

#include "../../themes/FontManager.hpp"

namespace magda {

SvgButton::SvgButton(const juce::String& buttonName, const char* svgData, size_t svgDataSize)
    : juce::Button(buttonName) {
    // Load SVG from binary data using RAII wrapper
    svgIcon = magda::ManagedDrawable::create(svgData, svgDataSize);

    if (!svgIcon) {
        DBG("Failed to create drawable from SVG for button: " + buttonName);
    }

    // Set button properties
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}

SvgButton::SvgButton(const juce::String& buttonName, const char* offSvgData, size_t offSvgDataSize,
                     const char* onSvgData, size_t onSvgDataSize)
    : juce::Button(buttonName), dualIconMode(true) {
    // Load SVGs using RAII wrapper
    svgIconOff = magda::ManagedDrawable::create(offSvgData, offSvgDataSize);
    svgIconOn = magda::ManagedDrawable::create(onSvgData, onSvgDataSize);

    // Set button properties
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}

// RAII cleanup handled automatically by ManagedDrawable
SvgButton::~SvgButton() {
    if (letterGlyph_.isNotEmpty())
        Config::getInstance().removeListener(this);
}

void SvgButton::setLetterGlyph(const juce::String& letter) {
    if (letterGlyph_.isEmpty() && letter.isNotEmpty())
        Config::getInstance().addListener(this);
    else if (letterGlyph_.isNotEmpty() && letter.isEmpty())
        Config::getInstance().removeListener(this);
    letterGlyph_ = letter;
    repaint();
}

void SvgButton::configChanged() {
    repaint();
}

juce::Colour SvgButton::resolveThemeColour(juce::Colour colour,
                                           const std::optional<ColourRole>& role) {
    return role ? ActiveTheme::getColour(*role).withAlpha(colour.getFloatAlpha()) : colour;
}

void SvgButton::setStateColourReplacement(juce::Colour sourceColour, juce::Colour inactiveColour,
                                          juce::Colour activeColour) {
    const auto replacement = StateColourReplacement{
        sourceColour,
        inactiveColour,
        activeColour,
        ActiveTheme::findPaletteRole(inactiveColour),
        ActiveTheme::findPaletteRole(activeColour),
    };

    for (auto& existing : stateColourReplacements_) {
        if (existing.source == sourceColour) {
            existing = replacement;
            repaint();
            return;
        }
    }

    stateColourReplacements_.push_back(replacement);
    repaint();
}

void SvgButton::setStateColourReplacement(juce::Colour sourceColour, ColourRole inactiveRole,
                                          ColourRole activeRole) {
    const auto replacement = StateColourReplacement{
        sourceColour,
        ActiveTheme::getColour(inactiveRole),
        ActiveTheme::getColour(activeRole),
        inactiveRole,
        activeRole,
    };

    for (auto& existing : stateColourReplacements_) {
        if (existing.source == sourceColour) {
            existing = replacement;
            repaint();
            return;
        }
    }

    stateColourReplacements_.push_back(replacement);
    repaint();
}

void SvgButton::applyThemedTints(juce::Drawable& icon, bool drawOn,
                                 const std::optional<juce::Colour>& glyphTint) const {
    // Stage 1: move every deliberate tint source onto a sentinel key. The
    // sentinels carry a near-zero alpha no asset colour ever uses, so they
    // can collide with neither the artwork nor the generic mapping below.
    juce::uint32 sentinelKey = 0x02000001;
    std::vector<std::pair<juce::Colour, juce::Colour>> staged;
    const auto stage = [&](juce::Colour source, juce::Colour target) {
        const juce::Colour sentinel(sentinelKey++);
        icon.replaceColour(source, sentinel);
        staged.emplace_back(sentinel, target);
    };

    for (const auto& replacement : stateColourReplacements_)
        stage(replacement.source,
              drawOn ? resolveThemeColour(replacement.active, replacement.activeRole)
                     : resolveThemeColour(replacement.inactive, replacement.inactiveRole));

    if (glyphTint.has_value()) {
        // Untinted legacy assets key their glyph on black/currentColor.
        stage(hasOriginalColor ? originalColor : juce::Colours::black, *glyphTint);
    }

    // Stage 2: generic role mapping for everything that is not a per-button
    // tint (backgrounds, secondary strokes, shared glyph greys).
    ActiveTheme::applyToSvgIcon(icon);

    // Stage 3: land the tints. Nothing can re-map them now.
    for (const auto& [sentinel, target] : staged)
        icon.replaceColour(sentinel, target);
}

void SvgButton::updateSvgData(const char* svgData, size_t svgDataSize) {
    // Load new SVG using RAII wrapper
    svgIcon = magda::ManagedDrawable::create(svgData, svgDataSize);

    if (!svgIcon) {
        DBG("Failed to create drawable from SVG for button: " + getName());
    }

    repaint();  // Trigger repaint with new icon
}

void SvgButton::paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted,
                            bool shouldDrawButtonAsDown) {
    if (getWidth() < 1 || getHeight() < 1)
        return;

    const auto normal = hasNormalColor_ ? resolveThemeColour(normalColor, normalColorRole_)
                                        : ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY);
    const auto hover = hasHoverColor_ ? resolveThemeColour(hoverColor, hoverColorRole_)
                                      : ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);
    const auto pressed = hasPressedColor_ ? resolveThemeColour(pressedColor, pressedColorRole_)
                                          : ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
    const auto activeColour = hasActiveColor_ ? resolveThemeColour(activeColor, activeColorRole_)
                                              : ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
    const auto normalBackground =
        resolveThemeColour(normalBackgroundColor, normalBackgroundColorRole_);
    const auto activeBackground = onBackground();
    const auto border = resolveThemeColour(borderColor, borderColorRole_);
    const auto activeBorder = onBorder();

    if (letterGlyph_.isNotEmpty() && Config::getInstance().getMuteSoloStyle() == "letters") {
        const bool on = isEnabled() && (active || (getToggleState() && isToggleable()));
        auto colour = normal;
        if (on)
            colour = activeColour;
        else if (shouldDrawButtonAsHighlighted || shouldDrawButtonAsDown)
            colour = hover;
        paintGlyphText(g, on, shouldDrawButtonAsHighlighted, colour);
        return;
    }

    if (dualIconMode) {
        // Dual-icon mode: use pre-baked off/on images. Toggleable buttons
        // also count `getToggleState()` so callers using setClickingTogglesState
        // get the on-icon for free without having to also call setActive().
        const bool drawOn =
            active || shouldDrawButtonAsDown || (getToggleState() && isToggleable());
        auto* iconToDraw = drawOn ? svgIconOn.get() : svgIconOff.get();

        if (!iconToDraw) {
            return;
        }

        auto themedIcon = iconToDraw->createCopy();
        applyThemedTints(*themedIcon, drawOn, std::nullopt);

        float opacity = drawOn ? 1.0f : inactiveIconOpacity;
        if (shouldDrawButtonAsHighlighted && !drawOn && !shouldDrawButtonAsDown)
            opacity = std::max(opacity, 0.85f);

        if (hasBorder) {
            // Bordered toggle (master / chord mute). Both icons carry a full
            // 24x24 frame, so fitting them into the (24x24) button is a true 1:1
            // - on and off render at the same size.
            const float radius =
                hasCornerRadius_
                    ? cornerRadius
                    : juce::jlimit(2.0f, 8.0f, juce::jmin(getWidth(), getHeight()) * 0.15f);
            {
                juce::Graphics::ScopedSaveState clipState(g);
                juce::Path clip;
                clip.addRoundedRectangle(getLocalBounds().toFloat(), radius);
                g.reduceClipRegion(clip);
                // Active state fills the chip background (e.g. orange when muted)
                // so the glyph (drawn padded on top) reads as a solid tile.
                if (drawOn && fillsWhenOn()) {
                    g.setColour(activeBackground);
                    g.fillRoundedRectangle(getLocalBounds().toFloat(), radius);
                } else if (hasNormalBackgroundColor) {
                    g.setColour(normalBackground);
                    g.fillRoundedRectangle(getLocalBounds().toFloat(), radius);
                }
                themedIcon->drawWithin(g, getLocalBounds().toFloat().reduced(iconPadding),
                                       juce::RectanglePlacement::centred, opacity);
            }
            g.setColour(drawOn && bordersWhenOn() ? activeBorder : border);
            g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(borderThickness * 0.5f),
                                   radius, borderThickness);
            return;
        }

        // Other dual-icon buttons (transport) fill the button edge-to-edge.
        themedIcon->drawWithin(g, getLocalBounds().toFloat(), juce::RectanglePlacement::centred,
                               opacity);
        return;
    }

    // Single-icon mode (legacy behavior)
    if (!svgIcon) {
        // Fallback: draw button name as text
        g.setColour(normal);
        g.setFont(FontManager::getInstance().getUIFont(12.0f));
        g.drawText(getButtonText(), getLocalBounds(), juce::Justification::centred);
        return;
    }

    // Gated on isEnabled() to match iconColor below: a disabled button must
    // not render its state replacements in the engaged colours while the main
    // glyph reverts to the normal colour.
    const bool drawOn =
        isEnabled() && (active || shouldDrawButtonAsDown || (getToggleState() && isToggleable()));

    // Determine the color based on button state
    juce::Colour iconColor = normal;

    if (isEnabled()) {
        // Check both active flag and toggle state for toggleable buttons
        bool isActive = active || (getToggleState() && isToggleable());

        if (isActive) {
            iconColor = activeColour;
        } else if (shouldDrawButtonAsDown) {
            iconColor = pressed;
        } else if (shouldDrawButtonAsHighlighted) {
            iconColor = hover;
        }
    }

    // Corner radius: proportional to smaller dimension, capped, unless set.
    const float radius =
        hasCornerRadius_ ? cornerRadius
                         : juce::jlimit(2.0f, 8.0f, juce::jmin(getWidth(), getHeight()) * 0.15f);

    // Check active state (only when enabled)
    const bool isActive = isEnabled() && (active || (getToggleState() && isToggleable()));

    // Draw background (reduced by 0.5f to match SmallButtonLookAndFeel sizing)
    auto bgBounds = getLocalBounds().toFloat().reduced(0.5f);
    if (isActive && fillsWhenOn()) {
        g.setColour(activeBackground);
        g.fillRoundedRectangle(bgBounds, radius);
    } else if (shouldDrawButtonAsDown) {
        g.setColour(iconColor.withAlpha(0.2f));
        g.fillRoundedRectangle(bgBounds, radius);
    } else if (shouldDrawButtonAsHighlighted) {
        g.setColour(hoverBackgroundRole_ ? ActiveTheme::getColour(*hoverBackgroundRole_)
                                         : iconColor.withAlpha(0.1f));
        g.fillRoundedRectangle(bgBounds, radius);
    } else if (hasNormalBackgroundColor) {
        g.setColour(normalBackground);
        g.fillRoundedRectangle(bgBounds, radius);
    }

    // Draw border if set (colored differently while active, if configured)
    if (hasBorder) {
        g.setColour(isActive && bordersWhenOn() ? activeBorder : border);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(borderThickness * 0.5f), radius,
                               borderThickness);
    }

    // Calculate icon bounds (centered with some padding)
    auto bounds = getLocalBounds().toFloat().reduced(iconPadding);

    // Create a copy of the drawable, tint the glyph with the state colour, and
    // theme the remaining artwork.
    auto iconCopy = svgIcon->createCopy();
    applyThemedTints(*iconCopy, drawOn, iconColor);

    // Draw the icon (dimmed when disabled)
    float opacity = isEnabled() ? 1.0f : 0.25f;
    if (!bounds.isEmpty())
        iconCopy->drawWithin(g, bounds, juce::RectanglePlacement::centred, opacity);
}

juce::Colour SvgButton::onBackground() const {
    if (tintedChipRole_)
        return ActiveTheme::getColour(*tintedChipRole_).withAlpha(0.18f);
    return resolveThemeColour(activeBackgroundColor, activeBackgroundColorRole_);
}

juce::Colour SvgButton::onBorder() const {
    if (tintedChipRole_)
        return ActiveTheme::getColour(*tintedChipRole_).withAlpha(0.45f);
    return resolveThemeColour(activeBorderColor, activeBorderColorRole_);
}

void SvgButton::paintGlyphText(juce::Graphics& g, bool drawOn, bool highlighted,
                               juce::Colour iconColour) {
    const auto bounds = getLocalBounds().toFloat();
    const float radius =
        hasCornerRadius_ ? cornerRadius
                         : juce::jlimit(2.0f, 8.0f, juce::jmin(getWidth(), getHeight()) * 0.15f);
    if (drawOn && fillsWhenOn()) {
        g.setColour(onBackground());
        g.fillRoundedRectangle(bounds.reduced(0.5f), radius);
    } else if (hasNormalBackgroundColor) {
        g.setColour(resolveThemeColour(normalBackgroundColor, normalBackgroundColorRole_));
        g.fillRoundedRectangle(bounds.reduced(0.5f), radius);
    } else if (highlighted && hoverBackgroundRole_) {
        g.setColour(ActiveTheme::getColour(*hoverBackgroundRole_));
        g.fillRoundedRectangle(bounds.reduced(0.5f), radius);
    }
    if (hasBorder) {
        g.setColour(drawOn && bordersWhenOn() ? onBorder()
                                              : resolveThemeColour(borderColor, borderColorRole_));
        g.drawRoundedRectangle(bounds.reduced(borderThickness * 0.5f), radius, borderThickness);
    }

    // The glyph key's state replacement wins, as it would on the icon.
    auto colour = iconColour;
    const auto key = hasOriginalColor ? originalColor : juce::Colour(0xFFB3B3B3);
    for (const auto& r : stateColourReplacements_)
        if (r.source == key)
            colour = drawOn ? resolveThemeColour(r.active, r.activeRole)
                            : resolveThemeColour(r.inactive, r.inactiveRole);
    g.setColour(colour.withMultipliedAlpha(isEnabled() ? 1.0f : 0.25f));
    g.setFont(FontManager::getInstance().getUIFontBold(juce::jmin(12.0f, getHeight() * 0.7f)));
    g.drawText(letterGlyph_, getLocalBounds(), juce::Justification::centred, false);
}

}  // namespace magda
