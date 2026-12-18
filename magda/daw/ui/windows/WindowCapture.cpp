// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "WindowCapture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

#if JUCE_WINDOWS
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#endif

namespace magda {

namespace {

constexpr std::int64_t kMaxPixels = 32'000'000;
constexpr int kMaxWindows = 8;

#if JUCE_WINDOWS
/// PrintWindow with PW_RENDERFULLCONTENT also sees plugin editors and GPU-drawn content, which a
/// component snapshot misses.
juce::Image printWindow(HWND hwnd) {
    RECT rect{};
    if (hwnd == nullptr || IsIconic(hwnd) || !GetWindowRect(hwnd, &rect))
        return {};
    const int w = rect.right - rect.left;
    const int h = rect.bottom - rect.top;
    if (w <= 0 || h <= 0 || static_cast<std::int64_t>(w) * h > kMaxPixels)
        return {};

    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    juce::Image image;
    if (bitmap != nullptr && bits != nullptr) {
        auto* previous = SelectObject(memory, bitmap);
        constexpr UINT renderFullContent = 2;
        if (PrintWindow(hwnd, memory, renderFullContent)) {
            // The DIB is BGRA, JUCE's ARGB layout here; PrintWindow leaves alpha undefined.
            image = juce::Image(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
            juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
            const auto* source = static_cast<const juce::uint8*>(bits);
            const auto rowBytes = static_cast<std::size_t>(w) * 4;
            for (int y = 0; y < h; ++y) {
                auto* line = data.getLinePointer(y);
                std::memcpy(line, source + static_cast<std::size_t>(y) * rowBytes, rowBytes);
                for (std::size_t alpha = 3; alpha < rowBytes; alpha += 4)
                    line[alpha] = 0xFF;
            }
        }
        SelectObject(memory, previous);
    }
    if (bitmap != nullptr)
        DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return image;
}
#endif

/// A native editor is only visible to PrintWindow, so off Windows only MAGDA's own windows are.
juce::Image capture(juce::Component& window, bool snapshotFallback) {
#if JUCE_WINDOWS
    if (auto* peer = window.getPeer()) {
        auto* hwnd = static_cast<HWND>(peer->getNativeHandle());
        if (auto image = printWindow(hwnd); image.isValid())
            return image;
        if (hwnd != nullptr && IsIconic(hwnd))
            return {};
    }
    if (!snapshotFallback)
        return {};
#else
    juce::ignoreUnused(snapshotFallback);
#endif
    if (static_cast<std::int64_t>(window.getWidth()) * window.getHeight() > kMaxPixels)
        return {};
    return window.createComponentSnapshot(window.getLocalBounds(), true, 1.0f);
}

juce::Image fitted(const juce::Image& image, int maxWidth) {
    const double scale = std::min(
        {1.0, static_cast<double>(maxWidth) / image.getWidth(), 2160.0 / image.getHeight()});
    if (scale >= 1.0)
        return image;
    return image.rescaled(std::max(1, juce::roundToInt(scale * image.getWidth())),
                          std::max(1, juce::roundToInt(scale * image.getHeight())),
                          juce::Graphics::highResamplingQuality);
}

}  // namespace

WindowCapture captureWindows(juce::Component& main, bool allWindows, int maxWidth) {
    std::vector<juce::Component*> windows{&main};
    auto& desktop = juce::Desktop::getInstance();
    for (int i = 0; allWindows && i < desktop.getNumComponents(); ++i) {
        auto* window = desktop.getComponent(i);
        if (window != nullptr && window != &main && window->isShowing() &&
            window->getWidth() >= 50 && window->getHeight() >= 50)
            windows.push_back(window);
    }

    WindowCapture result;
    for (auto* window : windows) {
        auto image = static_cast<int>(result.windows.size()) < kMaxWindows
                         ? capture(*window, window == &main)
                         : juce::Image();
        if (image.isValid())
            result.windows.push_back({window->getName(), fitted(image, maxWidth)});
        else
            result.uncapturedWindowNames.add(window->getName());
    }
    return result;
}

}  // namespace magda
