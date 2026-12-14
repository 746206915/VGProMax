#pragma once

#include "ScalarType.h"

#include <QString>

#include <cstddef>
#include <cstdint>

namespace vg::imaging {

enum class MprTiffMode {
    FullRange,
    CurrentWindow
};

enum class MprTiffPlane {
    XY,
    XZ,
    YZ
};

struct MprTiffImageView {
    std::size_t width = 0;
    std::size_t height = 0;
    std::size_t rowBytes = 0;
    std::size_t byteSize = 0;
    ScalarType scalarType = ScalarType::UInt16;
    MprTiffPlane plane = MprTiffPlane::XY;
    const std::uint8_t* pixels = nullptr;
    double pixelSpacingXmm = 1.0;
    double pixelSpacingYmm = 1.0;
};

// FullRange writes the source UInt16 or Float32 samples unchanged. CurrentWindow
// writes an 8-bit display image by clamping scalar values to the supplied range.
// Both modes export source-raster pixels without UI overlays.
bool writeMprTiff(const QString& path, const MprTiffImageView& image, MprTiffMode mode,
                  double windowLow, double windowHigh, QString* error = nullptr);

} // namespace vg::imaging
