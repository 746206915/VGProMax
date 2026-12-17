#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vg::mpr_display {

enum class DisplayPlane { XY, XZ, YZ };

struct PixelSpacing {
    double x = 1.0;
    double y = 1.0;
};

struct Uv {
    double x = 0.0;
    double y = 0.0;
};

struct ImageRect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

[[nodiscard]] inline constexpr ImageRect followImageZoomAndPan(
        ImageRect reference, ImageRect centeredRaster, ImageRect displayedRaster, double zoom) noexcept {
    const double centerX = centeredRaster.x + centeredRaster.width * 0.5;
    const double centerY = centeredRaster.y + centeredRaster.height * 0.5;
    reference.x = centerX + (reference.x - centerX) * zoom + displayedRaster.x - centeredRaster.x;
    reference.y = centerY + (reference.y - centerY) * zoom + displayedRaster.y - centeredRaster.y;
    reference.width *= zoom;
    reference.height *= zoom;
    return reference;
}

// Map output top-down UV to shader coordinates before the fragment shader's
// shared vertical texture flip.
[[nodiscard]] inline constexpr Uv fragmentTextureUv(DisplayPlane plane, Uv screenUv) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return {screenUv.x, 1.0 - screenUv.y};
    case DisplayPlane::XZ: return screenUv;
    case DisplayPlane::YZ: return {screenUv.y, 1.0 - screenUv.x};
    }
    return screenUv;
}

// The linear part of fragmentTextureUv, used for per-framebuffer-pixel steps.
[[nodiscard]] inline constexpr Uv fragmentTextureDirection(DisplayPlane plane, Uv direction) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return {direction.x, -direction.y};
    case DisplayPlane::XZ: return direction;
    case DisplayPlane::YZ: return {direction.y, -direction.x};
    }
    return direction;
}

// Texture coordinates sampled by the fragment shader for a top-down screen
// coordinate. YZ transposes the screen axes, so its affine transform has
// off-diagonal terms.
[[nodiscard]] inline constexpr Uv sampleUvFromScreenUv(DisplayPlane plane, Uv screenUv) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return screenUv;
    case DisplayPlane::XZ: return {screenUv.x, 1.0 - screenUv.y};
    case DisplayPlane::YZ: return {screenUv.y, screenUv.x};
    }
    return screenUv;
}

[[nodiscard]] inline constexpr Uv sampleDirectionFromScreenDirection(
        DisplayPlane plane, Uv direction) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return direction;
    case DisplayPlane::XZ: return {direction.x, -direction.y};
    case DisplayPlane::YZ: return {direction.y, direction.x};
    }
    return direction;
}

// Crosshair and ROI reference UVs use the pre-rotation display convention.
[[nodiscard]] inline constexpr Uv screenUvFromReferenceUv(DisplayPlane plane, Uv referenceUv) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return {referenceUv.x, 1.0 - referenceUv.y};
    case DisplayPlane::XZ: return referenceUv;
    case DisplayPlane::YZ: return {1.0 - referenceUv.y, referenceUv.x};
    }
    return referenceUv;
}

[[nodiscard]] inline constexpr Uv referenceUvFromScreenUv(DisplayPlane plane, Uv screenUv) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return {screenUv.x, 1.0 - screenUv.y};
    case DisplayPlane::XZ: return screenUv;
    case DisplayPlane::YZ: return {screenUv.y, 1.0 - screenUv.x};
    }
    return screenUv;
}

[[nodiscard]] inline constexpr Uv screenDirectionFromReferenceDirection(DisplayPlane plane, Uv direction) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return {direction.x, -direction.y};
    case DisplayPlane::XZ: return direction;
    case DisplayPlane::YZ: return {-direction.y, direction.x};
    }
    return direction;
}

[[nodiscard]] inline constexpr Uv referenceDirectionFromScreenDirection(DisplayPlane plane, Uv direction) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return {direction.x, -direction.y};
    case DisplayPlane::XZ: return direction;
    case DisplayPlane::YZ: return {direction.y, -direction.x};
    }
    return direction;
}

[[nodiscard]] inline constexpr PixelSpacing screenPixelSpacing(DisplayPlane plane, PixelSpacing spacing) noexcept {
    return plane == DisplayPlane::YZ ? PixelSpacing{spacing.y, spacing.x} : spacing;
}

[[nodiscard]] inline constexpr PixelSpacing screenPhysicalSize(DisplayPlane plane, PixelSpacing sizeMm) noexcept {
    return plane == DisplayPlane::YZ ? PixelSpacing{sizeMm.y, sizeMm.x} : sizeMm;
}

[[nodiscard]] inline constexpr Uv screenUvFromSliceUv(DisplayPlane plane, Uv sliceUv) noexcept {
    return screenUvFromReferenceUv(plane, sliceUv);
}

[[nodiscard]] inline constexpr Uv screenCenterFromReference(DisplayPlane plane, Uv center) noexcept {
    return screenUvFromReferenceUv(plane, center);
}

[[nodiscard]] inline constexpr Uv screenUvFromTextureUv(DisplayPlane plane, Uv textureUv) noexcept {
    switch (plane) {
    case DisplayPlane::XY: return textureUv;
    case DisplayPlane::XZ: return {textureUv.x, 1.0 - textureUv.y};
    case DisplayPlane::YZ: return {textureUv.y, textureUv.x};
    }
    return textureUv;
}

[[nodiscard]] inline constexpr Uv textureSizeInScreenUv(DisplayPlane plane, Uv size) noexcept {
    return plane == DisplayPlane::YZ ? Uv{size.y, size.x} : size;
}

[[nodiscard]] inline ImageRect fitPhysicalFrame(std::uint32_t framebufferWidth, std::uint32_t framebufferHeight,
        double widthMm, double heightMm) noexcept {
    if (!framebufferWidth || !framebufferHeight || !std::isfinite(widthMm) || !std::isfinite(heightMm) ||
        widthMm <= 0.0 || heightMm <= 0.0)
        return {};
    const double scale = std::min(framebufferWidth / widthMm, framebufferHeight / heightMm);
    const double width = std::min(static_cast<double>(framebufferWidth), widthMm * scale);
    const double height = std::min(static_cast<double>(framebufferHeight), heightMm * scale);
    return {(framebufferWidth - width) * 0.5, (framebufferHeight - height) * 0.5, width, height};
}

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

// Keep the display scale tied to a reference frame while allowing the sampled
// raster to grow around that frame. The returned rectangle describes the full
// texture, so it may extend beyond the framebuffer and be clipped by the view.
[[nodiscard]] inline ImageRect fitRasterToReference(std::uint32_t framebufferWidth,
        std::uint32_t framebufferHeight, std::uint32_t texelWidth, std::uint32_t texelHeight,
        PixelSpacing spacing, double referenceWidthMm, double referenceHeightMm) noexcept {
    if (!framebufferWidth || !framebufferHeight || !texelWidth || !texelHeight ||
        !std::isfinite(referenceWidthMm) || !std::isfinite(referenceHeightMm) ||
        referenceWidthMm <= 0.0 || referenceHeightMm <= 0.0)
        return {};
    spacing = pixelSpacingOrSquare(spacing);
    const double unit = std::max(spacing.x, spacing.y);
    const double referenceWidth = referenceWidthMm / unit;
    const double referenceHeight = referenceHeightMm / unit;
    const double scale = std::min(framebufferWidth / referenceWidth, framebufferHeight / referenceHeight);
    const double width = texelWidth * (spacing.x / unit) * scale;
    const double height = texelHeight * (spacing.y / unit) * scale;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0)
        return {};
    return {(framebufferWidth - width) * 0.5, (framebufferHeight - height) * 0.5, width, height};
}

} // namespace vg::mpr_display
