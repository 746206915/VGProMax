#include "RawData.h"

#include <QFile>
#include <QtEndian>
#include <tiffio.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <new>
#include <utility>

uint32_t RawScalarSize(RawScalarType type) {
    return static_cast<uint32_t>(vg::imaging::ScalarTypeSize(type));
}

namespace {

using Status = RawVolumeReadStatus;
constexpr auto kMaxPayloadBytes = static_cast<uint64_t>(QByteArray::maxSize());
constexpr auto kMaxFileBytes = static_cast<uint64_t>(std::numeric_limits<qint64>::max());
constexpr uint64_t kProgressBytes = 1024 * 1024; // Also a voxel-aligned RAW read size.
constexpr uint32_t kTiffProgressRows = 64;

Status Fail(QString* error, QString message) {
    if (error) *error = std::move(message);
    return Status::Error;
}

bool Cancelled(const RawVolumeReadControl& control) {
    return control.isCancelled && control.isCancelled();
}

bool ContinueAfterProgress(const RawVolumeReadControl& control, uint64_t done, uint64_t total) {
    if (Cancelled(control)) return false;
    if (control.onProgress) control.onProgress(done, total);
    return !Cancelled(control);
}

struct RawFileInfo {
    RawVolumeMetadata metadata;
    uint64_t frameBytes = 0;
    uint64_t headerOffset = 0;
    uint64_t frameOffset = 0;
};

Status InspectRawFile(QFile& file, const RawVolumeLayout& layout, RawFileInfo& info, QString* error) {
    if (!layout.width || !layout.height || !layout.depth)
        return Fail(error, QStringLiteral("数据尺寸必须为正数。"));
    if (!IsSupportedImportScalarType(layout.type))
        return Fail(error, QStringLiteral("RAW 导入不支持 UInt32 或 Int32；32 位数据仅支持 Float32。"));

    const uint64_t voxelBytes = RawScalarSize(layout.type);
    if (!voxelBytes) return Fail(error, QStringLiteral("不支持的数据类型。"));
    const uint64_t rowBytes = layout.width * voxelBytes;
    if (layout.height > kMaxPayloadBytes / rowBytes / layout.depth)
        return Fail(error, QStringLiteral("数据尺寸超出当前进程可寻址范围。"));
    const uint64_t frameBytes = rowBytes * layout.height;
    const uint64_t payloadBytes = frameBytes * layout.depth;

    const uint64_t gapCount = layout.depth - 1;
    if (payloadBytes > kMaxFileBytes || layout.headerOffset > kMaxFileBytes - payloadBytes ||
        (gapCount && layout.frameOffset > (kMaxFileBytes - payloadBytes - layout.headerOffset) / gapCount))
        return Fail(error, QStringLiteral("RAW 文件偏移量超出可表示范围。"));
    const uint64_t requiredFileBytes = layout.headerOffset + payloadBytes + layout.frameOffset * gapCount;

    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
        return Fail(error, file.errorString());
    if (file.isSequential()) return Fail(error, QStringLiteral("RAW 文件必须支持随机访问。"));
    const qint64 fileBytes = file.size();
    if (fileBytes < 0 || static_cast<uint64_t>(fileBytes) < requiredFileBytes)
        return Fail(error, QStringLiteral("RAW 文件不完整：至少需要 %1 字节，实际 %2 字节。")
                               .arg(requiredFileBytes).arg(fileBytes));

    info = {{layout.width, layout.height, layout.depth, layout.type, layout.sourceBigEndian, payloadBytes},
            frameBytes, layout.headerOffset, layout.frameOffset};
    return Status::Success;
}

void NativeEndian(char* bytes, qsizetype count, uint32_t voxelBytes, bool sourceBigEndian) {
    // Bulk conversion permits source == destination. Using integer words also
    // preserves the exact Float32 bit pattern (including NaNs and negative zero).
    if (voxelBytes == 2) {
        if (sourceBigEndian) qFromBigEndian<uint16_t>(bytes, count / 2, bytes);
        else qFromLittleEndian<uint16_t>(bytes, count / 2, bytes);
    } else if (voxelBytes == 4) {
        if (sourceBigEndian) qFromBigEndian<uint32_t>(bytes, count / 4, bytes);
        else qFromLittleEndian<uint32_t>(bytes, count / 4, bytes);
    }
}

bool AllocatePayload(uint64_t payloadBytes, RawVolumeData& candidate) {
    try {
        candidate.bytes = QByteArray(static_cast<qsizetype>(payloadBytes), Qt::Uninitialized);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

void Publish(RawVolumeData& candidate, RawVolumeData* output, const RawVolumeMetadata& metadata,
             const QString& path) {
    candidate.width = metadata.width;
    candidate.height = metadata.height;
    candidate.depth = metadata.depth;
    candidate.type = metadata.type;
    candidate.sourceBigEndian = metadata.sourceBigEndian;
    candidate.sourcePath = path;
    *output = std::move(candidate);
}

using TiffHandle = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffHandle OpenTiff(const QString& path, const char* mode) {
    return {TIFFOpenW(path.toStdWString().c_str(), mode), TIFFClose};
}

struct TiffPageInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    RawScalarType type = RawScalarType::UInt8;
    uint64_t rowBytes = 0;
};

Status InspectTiffPage(TIFF* handle, TiffPageInfo& page, QString* error) {
    uint16_t bits = 1, samples = 1, sampleFormat = SAMPLEFORMAT_UINT, photometric = PHOTOMETRIC_MINISBLACK;
    uint16_t planarConfig = PLANARCONFIG_CONTIG, compression = COMPRESSION_NONE;
    uint16_t orientation = ORIENTATION_TOPLEFT, extraSampleCount = 0;
    uint16_t* extraSamples = nullptr;
    if (!TIFFGetField(handle, TIFFTAG_IMAGEWIDTH, &page.width) ||
        !TIFFGetField(handle, TIFFTAG_IMAGELENGTH, &page.height))
        return Fail(error, QStringLiteral("TIFF 页面缺少有效的宽度或高度 tag。"));
    if (!TIFFGetFieldDefaulted(handle, TIFFTAG_BITSPERSAMPLE, &bits) ||
        !TIFFGetFieldDefaulted(handle, TIFFTAG_SAMPLESPERPIXEL, &samples) ||
        !TIFFGetFieldDefaulted(handle, TIFFTAG_SAMPLEFORMAT, &sampleFormat) ||
        !TIFFGetFieldDefaulted(handle, TIFFTAG_PHOTOMETRIC, &photometric) ||
        !TIFFGetFieldDefaulted(handle, TIFFTAG_PLANARCONFIG, &planarConfig) ||
        !TIFFGetFieldDefaulted(handle, TIFFTAG_COMPRESSION, &compression) ||
        !TIFFGetFieldDefaulted(handle, TIFFTAG_ORIENTATION, &orientation))
        return Fail(error, QStringLiteral("TIFF 页面 tag 读取失败。"));
    TIFFGetField(handle, TIFFTAG_EXTRASAMPLES, &extraSampleCount, &extraSamples);

    if (!page.width || !page.height || samples != 1 || extraSampleCount != 0 ||
        planarConfig != PLANARCONFIG_CONTIG || photometric != PHOTOMETRIC_MINISBLACK ||
        orientation != ORIENTATION_TOPLEFT || TIFFIsTiled(handle))
        return Fail(error, QStringLiteral("仅支持顶部优先、非 tiled、单样本的 MINISBLACK 灰度 TIFF。"));
    if (compression != COMPRESSION_NONE && compression != COMPRESSION_LZW &&
        compression != COMPRESSION_PACKBITS && compression != COMPRESSION_DEFLATE &&
        compression != COMPRESSION_ADOBE_DEFLATE)
        return Fail(error, QStringLiteral("TIFF 压缩格式不在安全解码白名单内。"));
    if (!TIFFIsCODECConfigured(compression))
        return Fail(error, QStringLiteral("当前 libtiff 未配置该 TIFF 压缩解码器。"));

    if (sampleFormat == SAMPLEFORMAT_UINT && bits == 8) page.type = RawScalarType::UInt8;
    else if (sampleFormat == SAMPLEFORMAT_INT && bits == 8) page.type = RawScalarType::Int8;
    else if (sampleFormat == SAMPLEFORMAT_UINT && bits == 16) page.type = RawScalarType::UInt16;
    else if (sampleFormat == SAMPLEFORMAT_INT && bits == 16) page.type = RawScalarType::Int16;
    else if ((sampleFormat == SAMPLEFORMAT_UINT || sampleFormat == SAMPLEFORMAT_INT) && bits == 32)
        return Fail(error, QStringLiteral("TIFF 导入不支持 UInt32 或 Int32；32 位数据仅支持 Float32。"));
    else if (sampleFormat == SAMPLEFORMAT_IEEEFP && bits == 16) page.type = RawScalarType::Float16;
    else if (sampleFormat == SAMPLEFORMAT_IEEEFP && bits == 32) page.type = RawScalarType::Float32;
    else return Fail(error, QStringLiteral("TIFF 仅支持 8/16 位整数和 16/32 位 IEEE 浮点灰度数据。"));

    page.rowBytes = static_cast<uint64_t>(page.width) * RawScalarSize(page.type);
    if (page.rowBytes > static_cast<uint64_t>(std::numeric_limits<tmsize_t>::max()) ||
        page.height > kMaxPayloadBytes / page.rowBytes || TIFFScanlineSize64(handle) != page.rowBytes)
        return Fail(error, QStringLiteral("TIFF 页面尺寸无效或超出当前进程可寻址范围。"));
    return Status::Success;
}

bool Matches(const TiffPageInfo& page, const RawVolumeMetadata& metadata) {
    return page.width == metadata.width && page.height == metadata.height && page.type == metadata.type;
}

Status InspectTiffDirectories(TIFF* handle, RawVolumeMetadata& metadata, QString* error,
                              const RawVolumeReadControl& control) {
    metadata.sourceBigEndian = TIFFIsBigEndian(handle) != 0;
    for (;;) {
        if (Cancelled(control)) return Status::Cancelled;
        TiffPageInfo page;
        const auto status = InspectTiffPage(handle, page, error);
        if (status != Status::Success) return status;
        if (!metadata.depth) {
            metadata.width = page.width;
            metadata.height = page.height;
            metadata.type = page.type;
        } else if (!Matches(page, metadata)) {
            return Fail(error, QStringLiteral("TIFF 各页的尺寸或像素类型不一致。"));
        }
        const auto pageBytes = page.rowBytes * page.height;
        if (metadata.depth == std::numeric_limits<uint32_t>::max() ||
            pageBytes > kMaxPayloadBytes - metadata.payloadBytes)
            return Fail(error, QStringLiteral("TIFF 体数据尺寸超出当前进程可寻址范围。"));
        ++metadata.depth;
        metadata.payloadBytes += pageBytes;
        if (TIFFLastDirectory(handle)) break;
        if (Cancelled(control)) return Status::Cancelled;
        if (!TIFFReadDirectory(handle))
            return Fail(error, QStringLiteral("读取 TIFF 第 %1 页后的目录失败。").arg(metadata.depth));
    }
    return Cancelled(control) ? Status::Cancelled : Status::Success;
}

} // namespace

QString RawScalarTypeName(RawScalarType type) {
    switch (type) {
    case RawScalarType::UInt8: return QStringLiteral("UInt8");
    case RawScalarType::Int8: return QStringLiteral("Int8");
    case RawScalarType::UInt16: return QStringLiteral("UInt16");
    case RawScalarType::Int16: return QStringLiteral("Int16");
    case RawScalarType::UInt32: return QStringLiteral("UInt32");
    case RawScalarType::Int32: return QStringLiteral("Int32");
    case RawScalarType::Float32: return QStringLiteral("Float32");
    case RawScalarType::Float16: return QStringLiteral("Float16");
    }
    return QStringLiteral("Unknown");
}

RawVolumeReadStatus ProbeRawVolume(const QString& path, const RawVolumeLayout& layout,
                                   RawVolumeMetadata* output, QString* errorMessage,
                                   const RawVolumeReadControl& control) {
    if (errorMessage) errorMessage->clear();
    if (!output) return Fail(errorMessage, QStringLiteral("输出元数据对象无效。"));
    if (Cancelled(control)) return Status::Cancelled;
    QFile file(path);
    RawFileInfo info;
    const auto status = InspectRawFile(file, layout, info, errorMessage);
    if (status != Status::Success) return status;
    if (Cancelled(control)) return Status::Cancelled;
    *output = info.metadata;
    return Status::Success;
}

RawVolumeReadStatus ReadRawVolume(const QString& path, const RawVolumeLayout& layout,
                                  RawVolumeData* output, QString* errorMessage,
                                  const RawVolumeReadControl& control) {
    const QString sourcePath = path;
    if (errorMessage) errorMessage->clear();
    if (!output) return Fail(errorMessage, QStringLiteral("输出数据对象无效。"));
    if (Cancelled(control)) return Status::Cancelled;
    QFile file(sourcePath);
    RawFileInfo info;
    const auto status = InspectRawFile(file, layout, info, errorMessage);
    if (status != Status::Success) return status;
    const auto total = info.metadata.payloadBytes;
    if (!ContinueAfterProgress(control, 0, total)) return Status::Cancelled;
    if (!file.seek(static_cast<qint64>(info.headerOffset)))
        return Fail(errorMessage, QStringLiteral("定位 RAW 文件头偏移失败。"));

    RawVolumeData candidate;
    if (!AllocatePayload(total, candidate))
        return Fail(errorMessage, QStringLiteral("无法分配 RAW 体数据缓冲区。"));
    char* const destination = candidate.bytes.data();
    const auto voxelBytes = RawScalarSize(info.metadata.type);
    uint64_t done = 0;
    for (uint32_t frame = 0; frame < info.metadata.depth; ++frame) {
        uint64_t remaining = info.frameBytes;
        while (remaining) {
            const auto count = static_cast<qint64>(std::min(remaining, kProgressBytes));
            char* const chunk = destination + static_cast<qsizetype>(done);
            qint64 chunkRead = 0;
            while (chunkRead < count) {
                if (Cancelled(control)) return Status::Cancelled;
                const auto n = file.read(chunk + chunkRead, count - chunkRead);
                if (n == 0)
                    return Fail(errorMessage, QStringLiteral("读取 RAW 第 %1 帧时文件不完整。").arg(frame + 1));
                if (n < 0) return Fail(errorMessage, file.errorString());
                chunkRead += n;
            }
            NativeEndian(chunk, static_cast<qsizetype>(count), voxelBytes, info.metadata.sourceBigEndian);
            const auto chunkBytes = static_cast<uint64_t>(count);
            remaining -= chunkBytes;
            done += chunkBytes;
            if (!ContinueAfterProgress(control, done, total)) return Status::Cancelled;
        }
        if (frame + 1 < info.metadata.depth && info.frameOffset &&
            !file.seek(file.pos() + static_cast<qint64>(info.frameOffset)))
            return Fail(errorMessage, QStringLiteral("跳过 RAW 帧间偏移失败。"));
    }
    Publish(candidate, output, info.metadata, sourcePath);
    return Status::Success;
}

RawVolumeReadStatus ProbeTiffVolume(const QString& path, RawVolumeMetadata* output,
                                    QString* errorMessage, const RawVolumeReadControl& control) {
    if (errorMessage) errorMessage->clear();
    if (!output) return Fail(errorMessage, QStringLiteral("输出元数据对象无效。"));
    if (Cancelled(control)) return Status::Cancelled;
    // No file-wide mapping or virtual strip generation in the metadata pass.
    const auto handle = OpenTiff(path, "rmcD");
    if (!handle) return Fail(errorMessage, QStringLiteral("无法打开 TIFF 文件。"));
    RawVolumeMetadata metadata;
    const auto status = InspectTiffDirectories(handle.get(), metadata, errorMessage, control);
    if (status == Status::Success) *output = metadata;
    return status;
}

RawVolumeReadStatus ReadTiffVolume(const QString& path, RawVolumeData* output,
                                   QString* errorMessage, const RawVolumeReadControl& control) {
    const QString sourcePath = path;
    if (errorMessage) errorMessage->clear();
    if (!output) return Fail(errorMessage, QStringLiteral("输出数据对象无效。"));
    if (Cancelled(control)) return Status::Cancelled;
    // Allow libtiff to split large uncompressed strips to reduce codec scratch.
    const auto handle = OpenTiff(sourcePath, "rmCD");
    if (!handle) return Fail(errorMessage, QStringLiteral("无法打开 TIFF 文件。"));
    TIFF* const tiff = handle.get();
    RawVolumeMetadata metadata;
    const auto status = InspectTiffDirectories(tiff, metadata, errorMessage, control);
    if (status != Status::Success) return status;
    if (!TIFFSetDirectory(tiff, 0)) return Fail(errorMessage, QStringLiteral("无法重新定位 TIFF 首页。"));
    const auto total = metadata.payloadBytes;
    if (!ContinueAfterProgress(control, 0, total)) return Status::Cancelled;

    RawVolumeData candidate;
    if (!AllocatePayload(total, candidate))
        return Fail(errorMessage, QStringLiteral("无法分配 TIFF 体数据缓冲区。"));
    char* const destination = candidate.bytes.data();
    uint64_t done = 0;
    uint64_t lastReport = 0;
    for (uint32_t z = 0; z < metadata.depth; ++z) {
        if (Cancelled(control)) return Status::Cancelled;
        TiffPageInfo page;
        const auto pageStatus = InspectTiffPage(tiff, page, errorMessage);
        if (pageStatus != Status::Success) return pageStatus;
        const bool lastPage = z + 1 == metadata.depth;
        if (!Matches(page, metadata) || (TIFFLastDirectory(tiff) != 0) != lastPage)
            return Fail(errorMessage, QStringLiteral("TIFF 页面与预检元数据不一致。"));
        for (uint32_t row = 0; row < page.height; ++row) {
            if (Cancelled(control)) return Status::Cancelled;
            // libtiff writes native-endian samples directly to the final row.
            if (TIFFReadScanline(tiff, destination + static_cast<qsizetype>(done), row, 0) != 1)
                return Fail(errorMessage, QStringLiteral("解码 TIFF 第 %1 页、第 %2 行失败。").arg(z + 1).arg(row + 1));
            done += page.rowBytes;
            if (row + 1 == page.height || (row + 1) % kTiffProgressRows == 0 || done - lastReport >= kProgressBytes) {
                if (!ContinueAfterProgress(control, done, total)) return Status::Cancelled;
                lastReport = done;
            }
        }
        if (!lastPage && !TIFFReadDirectory(tiff))
            return Fail(errorMessage, QStringLiteral("读取 TIFF 第 %1 页后的目录失败。").arg(z + 1));
    }
    Publish(candidate, output, metadata, sourcePath);
    return Status::Success;
}

bool LoadRawVolume(const QString& path, uint32_t width, uint32_t height, uint32_t depth,
                   RawScalarType type, bool sourceBigEndian, uint64_t headerOffset,
                   uint64_t frameOffset, RawVolumeData* output, QString* errorMessage) {
    return ReadRawVolume(path, {width, height, depth, type, sourceBigEndian, headerOffset, frameOffset},
                         output, errorMessage) == Status::Success;
}

bool LoadTiffVolume(const QString& path, RawVolumeData* output, QString* errorMessage) {
    return ReadTiffVolume(path, output, errorMessage) == Status::Success;
}
