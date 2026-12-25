#include "MprTiffWriter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryFile>

#include <tiffio.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <vector>

namespace vg::imaging {
namespace {

using TiffHandle = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

bool fail(QString* error, const QString& message) {
    if (error) *error = message;
    return false;
}

bool validateImage(const MprTiffImageView& image, MprTiffMode mode, double low, double high,
                   std::size_t& sourcePixelBytes, std::uint16_t& outputBits,
                   std::uint16_t& outputSampleFormat, std::size_t& outputPixelBytes,
                   std::size_t& outputWidth, std::size_t& outputHeight, double& outputSpacingX,
                   double& outputSpacingY, QString* error) {
    if (mode != MprTiffMode::FullRange && mode != MprTiffMode::CurrentWindow)
        return fail(error, QStringLiteral("TIFF 导出模式无效。"));
    if (image.plane != MprTiffPlane::XY && image.plane != MprTiffPlane::XZ &&
        image.plane != MprTiffPlane::YZ)
        return fail(error, QStringLiteral("TIFF 切面方向无效。"));
    if (!image.width || !image.height || !image.pixels ||
        image.width > std::numeric_limits<std::uint32_t>::max() ||
        image.height > std::numeric_limits<std::uint32_t>::max())
        return fail(error, QStringLiteral("切片尺寸无效，无法写入 TIFF。"));

    if (image.scalarType == ScalarType::UInt16) {
        sourcePixelBytes = sizeof(std::uint16_t);
    } else if (image.scalarType == ScalarType::Float32) {
        sourcePixelBytes = sizeof(float);
    } else {
        return fail(error, QStringLiteral("MPR TIFF 仅支持 UInt16 或 Float32 切片。"));
    }

    if (image.width > std::numeric_limits<std::size_t>::max() / sourcePixelBytes)
        return fail(error, QStringLiteral("切片行尺寸超出可表示范围。"));
    const auto minimumRowBytes = image.width * sourcePixelBytes;
    if (image.rowBytes < minimumRowBytes || image.height > std::numeric_limits<std::size_t>::max() / image.rowBytes ||
        image.byteSize < image.rowBytes * image.height)
        return fail(error, QStringLiteral("切片像素缓冲区尺寸与图像尺寸不匹配。"));

    outputWidth = image.width;
    outputHeight = image.height;
    outputSpacingX = image.pixelSpacingXmm;
    outputSpacingY = image.pixelSpacingYmm;
    if (image.plane == MprTiffPlane::YZ) {
        std::swap(outputWidth, outputHeight);
        std::swap(outputSpacingX, outputSpacingY);
    }

    if (mode == MprTiffMode::CurrentWindow &&
        (!std::isfinite(low) || !std::isfinite(high) || !(low < high)))
        return fail(error, QStringLiteral("当前灰度范围无效，无法导出窗宽窗位图像。"));

    // CurrentWindow always writes an 8-bit display image. FullRange keeps the
    // caller-requested scalar type (or the source type when none is given) so
    // the saved slice matches the volume's data type.
    if (mode == MprTiffMode::CurrentWindow) {
        outputBits = 8;
        outputSampleFormat = SAMPLEFORMAT_UINT;
        outputPixelBytes = 1;
    } else {
        switch (image.outputType.value_or(image.scalarType)) {
        case ScalarType::UInt8:
            outputBits = 8; outputSampleFormat = SAMPLEFORMAT_UINT; outputPixelBytes = 1; break;
        case ScalarType::Int8:
            outputBits = 8; outputSampleFormat = SAMPLEFORMAT_INT; outputPixelBytes = 1; break;
        case ScalarType::UInt16:
            outputBits = 16; outputSampleFormat = SAMPLEFORMAT_UINT; outputPixelBytes = 2; break;
        case ScalarType::Int16:
            outputBits = 16; outputSampleFormat = SAMPLEFORMAT_INT; outputPixelBytes = 2; break;
        case ScalarType::Float16:
            outputBits = 16; outputSampleFormat = SAMPLEFORMAT_IEEEFP; outputPixelBytes = 2; break;
        case ScalarType::Float32:
            outputBits = 32; outputSampleFormat = SAMPLEFORMAT_IEEEFP; outputPixelBytes = 4; break;
        default:
            return fail(error, QStringLiteral("MPR TIFF 全范围导出不支持该体数据类型。"));
        }
    }
    return true;
}

std::uint8_t displayValue(const std::uint8_t* source, ScalarType scalarType,
                         double low, double high) noexcept {
    double value = 0.0;
    if (scalarType == ScalarType::UInt16) {
        std::uint16_t sample = 0;
        std::memcpy(&sample, source, sizeof(sample));
        value = sample;
    } else {
        float sample = 0.0f;
        std::memcpy(&sample, source, sizeof(sample));
        value = std::isfinite(sample) ? sample : 0.0;
    }
    const double normalized = std::clamp((value - low) / (high - low), 0.0, 1.0);
    return static_cast<std::uint8_t>(std::lround(normalized * 255.0));
}

// Reads one source sample as a double. Non-finite floats become zero, matching
// the display path and the integer-conversion rules of VolumeSlice.
double scalarValue(const std::uint8_t* source, ScalarType sourceType) noexcept {
    if (sourceType == ScalarType::UInt16) {
        std::uint16_t sample = 0;
        std::memcpy(&sample, source, sizeof(sample));
        return static_cast<double>(sample);
    }
    float sample = 0.0f;
    std::memcpy(&sample, source, sizeof(sample));
    return std::isfinite(sample) ? static_cast<double>(sample) : 0.0;
}

// IEEE 754 binary32 to binary16 with round-to-nearest-even.
std::uint16_t floatToHalf(float value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint16_t sign = static_cast<std::uint16_t>((bits >> 16) & 0x8000u);
    const std::uint32_t exponent = (bits >> 23) & 0xffu;
    std::uint32_t mantissa = bits & 0x7fffffu;
    if (exponent == 0xffu) {
        if (mantissa != 0) return static_cast<std::uint16_t>(sign | 0x7e00u | (mantissa >> 13));
        return static_cast<std::uint16_t>(sign | 0x7c00u);
    }
    const int adjusted = static_cast<int>(exponent) - 127 + 15;
    if (adjusted >= 0x1f) return static_cast<std::uint16_t>(sign | 0x7c00u);
    if (adjusted <= 0) {
        if (adjusted < -10) return sign;
        mantissa |= 0x800000u;
        const int shift = 14 - adjusted;
        std::uint32_t half = mantissa >> shift;
        const std::uint32_t remainder = mantissa & ((std::uint32_t{1} << shift) - 1);
        const std::uint32_t halfway = std::uint32_t{1} << (shift - 1);
        if (remainder > halfway || (remainder == halfway && (half & 1u))) ++half;
        return static_cast<std::uint16_t>(sign | half);
    }
    std::uint32_t half = (static_cast<std::uint32_t>(adjusted) << 10) | (mantissa >> 13);
    const std::uint32_t remainder = mantissa & 0x1fffu;
    if (remainder > 0x1000u || (remainder == 0x1000u && (half & 1u))) ++half;
    return static_cast<std::uint16_t>(sign | half);
}

void storeScalar(double value, ScalarType targetType, std::uint8_t* destination) noexcept {
    const auto rounded = [](double v, double minimum, double maximum) {
        return std::llround(std::clamp(v, minimum, maximum));
    };
    switch (targetType) {
    case ScalarType::UInt8: {
        const auto sample = static_cast<std::uint8_t>(rounded(value, 0.0, 255.0));
        std::memcpy(destination, &sample, sizeof(sample));
        break;
    }
    case ScalarType::Int8: {
        const auto sample = static_cast<std::int8_t>(rounded(value, -128.0, 127.0));
        std::memcpy(destination, &sample, sizeof(sample));
        break;
    }
    case ScalarType::UInt16: {
        const auto sample = static_cast<std::uint16_t>(rounded(value, 0.0, 65535.0));
        std::memcpy(destination, &sample, sizeof(sample));
        break;
    }
    case ScalarType::Int16: {
        const auto sample = static_cast<std::int16_t>(rounded(value, -32768.0, 32767.0));
        std::memcpy(destination, &sample, sizeof(sample));
        break;
    }
    case ScalarType::Float32: {
        const auto sample = static_cast<float>(value);
        std::memcpy(destination, &sample, sizeof(sample));
        break;
    }
    case ScalarType::Float16: {
        const auto sample = floatToHalf(static_cast<float>(value));
        std::memcpy(destination, &sample, sizeof(sample));
        break;
    }
    default:
        break;
    }
}

bool writeTemporaryTiff(const QString& path, const MprTiffImageView& image, MprTiffMode mode,
                        double low, double high, QString* error) {
    std::size_t sourcePixelBytes = 0;
    std::uint16_t outputBits = 0;
    std::uint16_t outputSampleFormat = 0;
    std::size_t outputPixelBytes = 0;
    std::size_t outputWidth = 0;
    std::size_t outputHeight = 0;
    double outputSpacingX = 1.0;
    double outputSpacingY = 1.0;
    if (!validateImage(image, mode, low, high, sourcePixelBytes, outputBits, outputSampleFormat,
                       outputPixelBytes, outputWidth, outputHeight, outputSpacingX, outputSpacingY, error))
        return false;

    const auto directory = QFileInfo(path).absolutePath();
    QTemporaryFile temporary(QDir(directory).filePath(QStringLiteral(".mpr-export-XXXXXX")));
    temporary.setAutoRemove(true);
    if (!temporary.open())
        return fail(error, QStringLiteral("无法在目标目录创建 TIFF 临时文件：%1").arg(temporary.errorString()));
    const QString temporaryPath = temporary.fileName();
    temporary.close();

    const auto narrowPath = temporaryPath.toStdWString();
    TiffHandle tiff(TIFFOpenW(narrowPath.c_str(), "w"), TIFFClose);
    if (!tiff) return fail(error, QStringLiteral("无法创建临时 TIFF 文件。"));

    const bool displayMode = mode == MprTiffMode::CurrentWindow;
    const auto setField = [&](ttag_t tag, auto value) {
        return TIFFSetField(tiff.get(), tag, value) != 0;
    };

    if (!setField(TIFFTAG_IMAGEWIDTH, static_cast<std::uint32_t>(outputWidth)) ||
        !setField(TIFFTAG_IMAGELENGTH, static_cast<std::uint32_t>(outputHeight)) ||
        !setField(TIFFTAG_SAMPLESPERPIXEL, static_cast<std::uint16_t>(1)) ||
        !setField(TIFFTAG_BITSPERSAMPLE, outputBits) ||
        !setField(TIFFTAG_SAMPLEFORMAT, outputSampleFormat) ||
        !setField(TIFFTAG_PHOTOMETRIC, static_cast<std::uint16_t>(PHOTOMETRIC_MINISBLACK)) ||
        !setField(TIFFTAG_PLANARCONFIG, static_cast<std::uint16_t>(PLANARCONFIG_CONTIG)) ||
        !setField(TIFFTAG_ORIENTATION, static_cast<std::uint16_t>(ORIENTATION_TOPLEFT)) ||
        !setField(TIFFTAG_COMPRESSION, static_cast<std::uint16_t>(COMPRESSION_NONE)) ||
        !setField(TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tiff.get(), 0)))
        return fail(error, QStringLiteral("无法写入 TIFF 图像元数据。"));

    if (std::isfinite(outputSpacingX) && outputSpacingX > 0.0 &&
        std::isfinite(outputSpacingY) && outputSpacingY > 0.0) {
        const auto resolutionX = static_cast<float>(25.4 / outputSpacingX);
        const auto resolutionY = static_cast<float>(25.4 / outputSpacingY);
        if (!std::isfinite(resolutionX) || !std::isfinite(resolutionY) ||
            !setField(TIFFTAG_RESOLUTIONUNIT, static_cast<std::uint16_t>(RESUNIT_INCH)) ||
            !setField(TIFFTAG_XRESOLUTION, resolutionX) || !setField(TIFFTAG_YRESOLUTION, resolutionY))
            return fail(error, QStringLiteral("无法写入 TIFF 物理间距元数据。"));
    }

    std::vector<std::uint8_t> displayRow;
    if (outputWidth > std::numeric_limits<std::size_t>::max() / outputPixelBytes)
        return fail(error, QStringLiteral("TIFF 输出行尺寸超出可表示范围。"));
    try {
        displayRow.resize(outputWidth * outputPixelBytes);
    } catch (const std::bad_alloc&) {
        return fail(error, QStringLiteral("无法分配 TIFF 行缓冲区。"));
    } catch (const std::length_error&) {
        return fail(error, QStringLiteral("TIFF 行缓冲区超出可表示范围。"));
    }

    for (std::size_t outputY = 0; outputY < outputHeight; ++outputY) {
        for (std::size_t outputX = 0; outputX < outputWidth; ++outputX) {
            std::size_t sourceX = outputX;
            std::size_t sourceY = outputY;
            if (image.plane == MprTiffPlane::XZ) sourceY = image.height - 1 - outputY;
            else if (image.plane == MprTiffPlane::YZ) {
                sourceX = outputY;
                sourceY = outputX;
            }
            const auto* source = image.pixels + sourceY * image.rowBytes + sourceX * sourcePixelBytes;
            auto* destination = displayRow.data() + outputX * outputPixelBytes;
            if (displayMode) {
                *destination = displayValue(source, image.scalarType, low, high);
            } else if (image.outputType.value_or(image.scalarType) == image.scalarType) {
                std::memcpy(destination, source, sourcePixelBytes);
            } else {
                storeScalar(scalarValue(source, image.scalarType),
                            image.outputType.value_or(image.scalarType), destination);
            }
        }
        if (TIFFWriteScanline(tiff.get(), displayRow.data(), static_cast<std::uint32_t>(outputY), 0) < 0)
            return fail(error, QStringLiteral("写入 TIFF 第 %1 行失败。").arg(outputY + 1));
    }
    if (!TIFFWriteDirectory(tiff.get()) || !TIFFFlush(tiff.get()))
        return fail(error, QStringLiteral("完成 TIFF 图像目录时失败。"));
    tiff.reset();

    QFile sourceFile(temporaryPath);
    if (!sourceFile.open(QIODevice::ReadOnly))
        return fail(error, QStringLiteral("无法重新打开临时 TIFF 文件：%1").arg(sourceFile.errorString()));
    QSaveFile destination(path);
    if (!destination.open(QIODevice::WriteOnly))
        return fail(error, QStringLiteral("无法创建目标 TIFF 文件：%1").arg(destination.errorString()));
    while (!sourceFile.atEnd()) {
        const QByteArray chunk = sourceFile.read(1024 * 1024);
        if (chunk.isEmpty() && sourceFile.error() != QFileDevice::NoError)
            return fail(error, QStringLiteral("读取临时 TIFF 文件失败：%1").arg(sourceFile.errorString()));
        if (destination.write(chunk) != chunk.size())
            return fail(error, QStringLiteral("写入目标 TIFF 文件失败：%1").arg(destination.errorString()));
    }
    if (!destination.commit())
        return fail(error, QStringLiteral("提交目标 TIFF 文件失败：%1").arg(destination.errorString()));
    return true;
}

} // namespace

bool writeMprTiff(const QString& path, const MprTiffImageView& image, MprTiffMode mode,
                  double windowLow, double windowHigh, QString* error) {
    if (error) error->clear();
    if (path.isEmpty()) return fail(error, QStringLiteral("未指定 TIFF 保存路径。"));
    return writeTemporaryTiff(path, image, mode, windowLow, windowHigh, error);
}

} // namespace vg::imaging
