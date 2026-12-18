#pragma once

#include <QByteArray>
#include <QString>

#include <array>
#include <cstdint>
#include <functional>
#include "ScalarType.h"

using RawScalarType = vg::imaging::ScalarType;

// Scalar formats accepted from user-provided RAW and TIFF volume files.
// UInt32 and Int32 remain named enum values for metadata compatibility, but
// are not supported as application import formats.
inline constexpr bool IsSupportedImportScalarType(RawScalarType type) noexcept {
    switch (type) {
    case RawScalarType::UInt8:
    case RawScalarType::Int8:
    case RawScalarType::UInt16:
    case RawScalarType::Int16:
    case RawScalarType::Float32:
    case RawScalarType::Float16:
        return true;
    case RawScalarType::UInt32:
    case RawScalarType::Int32:
        return false;
    }
    return false;
}

struct RawVolumePose {
    std::array<double, 3> centerMm{};
    std::array<double, 3> axisX{1.0, 0.0, 0.0};
    std::array<double, 3> axisY{0.0, 1.0, 0.0};
    std::array<double, 3> axisZ{0.0, 0.0, 1.0};
};

struct RawVolumeData {
    // Owned, tightly packed, native-endian scalars; no file header or frame gaps.
    QByteArray bytes;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    double spacingX = 1.0;
    double spacingY = 1.0;
    double spacingZ = 1.0;
    RawScalarType type = RawScalarType::UInt16;
    bool sourceBigEndian = false;
    QString sourcePath;
    RawVolumePose pose{};
};

struct RawVolumeLayout {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    RawScalarType type = RawScalarType::UInt16;
    bool sourceBigEndian = false;
    uint64_t headerOffset = 0;
    uint64_t frameOffset = 0; // Bytes skipped between frames, not after the last one.
};

struct RawVolumeMetadata {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    RawScalarType type = RawScalarType::UInt16;
    bool sourceBigEndian = false;
    uint64_t payloadBytes = 0; // Uncompressed scalar bytes, excluding headers and gaps.
};

enum class RawVolumeReadStatus { Success, Cancelled, Error };

struct RawVolumeReadControl {
    // Callbacks are optional, synchronous on the caller's thread, and must not throw.
    // Cancellation is cooperative between I/O/decode steps, not inside a blocking call.
    std::function<bool()> isCancelled;
    // Read only: starts at (0, total), then reports completed native-endian pixel bytes.
    // The final notification precedes publication; it can still trigger cancellation.
    std::function<void(uint64_t completedBytes, uint64_t totalBytes)> onProgress;
};

// Probe validates layout/file size (RAW) or directories and tags (TIFF), not pixels.
// Read validates again on its own open file. Output changes only on Success;
// errorMessage is cleared on Success and Cancelled, and set on Error when supplied.
RawVolumeReadStatus ProbeRawVolume(const QString& path, const RawVolumeLayout& layout,
                                   RawVolumeMetadata* output, QString* errorMessage,
                                   const RawVolumeReadControl& control = {});
RawVolumeReadStatus ProbeTiffVolume(const QString& path, RawVolumeMetadata* output,
                                    QString* errorMessage, const RawVolumeReadControl& control = {});
RawVolumeReadStatus ReadRawVolume(const QString& path, const RawVolumeLayout& layout,
                                  RawVolumeData* output, QString* errorMessage,
                                  const RawVolumeReadControl& control = {});
RawVolumeReadStatus ReadTiffVolume(const QString& path, RawVolumeData* output,
                                   QString* errorMessage, const RawVolumeReadControl& control = {});

bool LoadRawVolume(const QString& path, uint32_t width, uint32_t height, uint32_t depth,
                   RawScalarType type, bool sourceBigEndian, uint64_t headerOffset,
                   uint64_t frameOffset, RawVolumeData* output,
                   QString* errorMessage);

bool LoadTiffVolume(const QString& path, RawVolumeData* output, QString* errorMessage);
// Compatibility wrapper for callers using the historical RawData API.
inline uint32_t RawScalarSize(RawScalarType type) {
    return static_cast<uint32_t>(vg::imaging::ScalarTypeSize(type));
}
QString RawScalarTypeName(RawScalarType type);
