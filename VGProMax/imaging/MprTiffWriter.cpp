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
                   std::uint16_t& bitsPerSample, std::uint16_t& sampleFormat,
                   std::size_t& sourcePixelBytes, std::size_t& outputWidth,
                   std::size_t& outputHeight, double& outputSpacingX,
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
        bitsPerSample = 16;
        sampleFormat = SAMPLEFORMAT_UINT;
        sourcePixelBytes = sizeof(std::uint16_t);
    } else if (image.scalarType == ScalarType::Float32) {
        bitsPerSample = 32;
        sampleFormat = SAMPLEFORMAT_IEEEFP;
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

bool writeTemporaryTiff(const QString& path, const MprTiffImageView& image, MprTiffMode mode,
                        double low, double high, QString* error) {
    std::uint16_t bitsPerSample = 0;
    std::uint16_t sampleFormat = 0;
    std::size_t sourcePixelBytes = 0;
    std::size_t outputWidth = 0;
    std::size_t outputHeight = 0;
    double outputSpacingX = 1.0;
    double outputSpacingY = 1.0;
    if (!validateImage(image, mode, low, high, bitsPerSample, sampleFormat, sourcePixelBytes,
                       outputWidth, outputHeight, outputSpacingX, outputSpacingY, error))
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
    const std::uint16_t outputBits = displayMode ? 8 : bitsPerSample;
    const std::uint16_t outputSampleFormat = displayMode ? SAMPLEFORMAT_UINT : sampleFormat;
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
    const auto outputPixelBytes = displayMode ? std::size_t{1} : sourcePixelBytes;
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
            } else {
                std::memcpy(destination, source, sourcePixelBytes);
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
