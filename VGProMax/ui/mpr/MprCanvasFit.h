#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vg::mpr_display {

struct PixelSpacing {
    double x = 1.0;
    double y = 1.0;
};

struct ImageRect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

// A partial calibration isn't enough to establish a pixel aspect ratio.
[[nodiscard]] inline PixelSpacing pixelSpacingOrSquare(PixelSpacing spacing) noexcept {
    if (!std::isfinite(spacing.x) || !std::isfinite(spacing.y) || spacing.x <= 0.0 || spacing.y <= 0.0)
        return {};
    return spacing;
}

// Compute the centered image rectangle in framebuffer pixels, not Qt logical
// pixels. Width/height measure the full texel footprint (not center-to-center).
[[nodiscard]] inline ImageRect fitImage(std::uint32_t framebufferWidth, std::uint32_t framebufferHeight,
        std::uint32_t texelWidth, std::uint32_t texelHeight, PixelSpacing spacing = {}) noexcept {
    if (!framebufferWidth || !framebufferHeight || !texelWidth || !texelHeight)
        return {};
    spacing = pixelSpacingOrSquare(spacing);
    // Normalize before multiplying: the display only needs relative lengths.
    const double unit = std::max(spacing.x, spacing.y);
    const double physicalWidth = texelWidth * (spacing.x / unit);
    const double physicalHeight = texelHeight * (spacing.y / unit);
    if (physicalWidth == 0.0 || physicalHeight == 0.0)
        return {}; // Unrepresentably thin for rasterization.

    const double scale = std::min(framebufferWidth / physicalWidth, framebufferHeight / physicalHeight);
    const double width = std::min(static_cast<double>(framebufferWidth), physicalWidth * scale);
    const double height = std::min(static_cast<double>(framebufferHeight), physicalHeight * scale);
    return {(framebufferWidth - width) * 0.5, (framebufferHeight - height) * 0.5, width, height};
}

} // namespace vg::mpr_display
