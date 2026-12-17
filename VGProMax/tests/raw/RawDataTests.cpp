#include "../../imaging/RawData.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <tiffio.h>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace {

bool WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool TestHeaderFrameOffsetsAndEndian(const QString& path)
{
    const QByteArray source = QByteArray::fromHex("AABBCCDD1234EEEEABCD");
    if (!WriteFile(path, source)) return false;

    RawVolumeData data;
    QString error;
    if (!LoadRawVolume(path, 1, 1, 2, RawScalarType::UInt16, true, 4, 2, &data, &error)) {
        std::cerr << error.toStdString() << '\n';
        return false;
    }
    return data.bytes == QByteArray::fromHex("3412CDAB") && data.width == 1 && data.height == 1 && data.depth == 2;
}

bool TestTruncatedFrameIsRejected(const QString& path)
{
    if (!WriteFile(path, QByteArray::fromHex("AABBCCDD1234EEEEAB"))) return false;

    RawVolumeData data;
    QString error;
    return !LoadRawVolume(path, 1, 1, 2, RawScalarType::UInt16, false, 4, 2, &data, &error) &&
           !error.isEmpty();
}

bool TestAllScalarWidths(const QString& path)
{
    const RawScalarType types[] = {
        RawScalarType::UInt8, RawScalarType::Int8, RawScalarType::UInt16,
        RawScalarType::Int16, RawScalarType::Float32, RawScalarType::Float16
    };
    for (RawScalarType type : types) {
        const uint32_t size = RawScalarSize(type);
        QByteArray source(static_cast<qsizetype>(size), '\0');
        for (uint32_t i = 0; i < size; ++i)
            source[static_cast<qsizetype>(i)] = static_cast<char>(0x10 + i);
        if (!WriteFile(path, source)) return false;
        RawVolumeData data;
        QString error;
        if (!LoadRawVolume(path, 1, 1, 1, type, false, 0, 0, &data, &error) ||
            data.type != type || data.bytes != source) {
            std::cerr << error.toStdString() << '\n';
            return false;
        }
        if (size > 1) {
            QByteArray bigEndian = source;
            std::reverse(bigEndian.begin(), bigEndian.end());
            if (!WriteFile(path, bigEndian) ||
                !LoadRawVolume(path, 1, 1, 1, type, true, 0, 0, &data, &error) ||
                data.bytes != source) {
                std::cerr << error.toStdString() << '\n';
                return false;
            }
        }
    }
    return true;
}

template<typename Sample, std::size_t Count>
QByteArray SampleBytes(const Sample (&samples)[Count])
{
    return QByteArray(reinterpret_cast<const char*>(samples), static_cast<qsizetype>(sizeof(samples)));
}

using Status = RawVolumeReadStatus;

RawVolumeData PreviousVolume()
{
    RawVolumeData data;
    data.bytes = "previous volume";
    data.width = 17;
    data.height = 19;
    data.depth = 23;
    data.type = RawScalarType::Int16;
    data.spacingZ = 3.5;
    data.sourcePath = QStringLiteral("previous path");
    return data;
}

bool IsPreviousVolume(const RawVolumeData& data)
{
    return data.bytes == "previous volume" && data.width == 17 && data.height == 19 && data.depth == 23 &&
           data.type == RawScalarType::Int16 && data.spacingZ == 3.5 && data.sourcePath == "previous path";
}

RawVolumeReadControl TrackProgress(const RawVolumeData& output, uint64_t expectedTotal,
                                  std::vector<uint64_t>& samples, bool& valid)
{
    return {{}, [&output, expectedTotal, &samples, &valid](uint64_t done, uint64_t total) {
        valid &= IsPreviousVolume(output) && total == expectedTotal && done <= total &&
                 (samples.empty() ? done == 0 : done > samples.back());
        samples.push_back(done);
    }};
}

bool TestRawProbeAndChunkedRead(const QTemporaryDir& temp)
{
    // Each frame crosses the 1 MiB chunk boundary, with different final voxel
    // bits to verify negative zero and NaN payload preservation during import.
    constexpr uint32_t width = 262145;
    constexpr uint64_t frameBytes = uint64_t{width} * 4;
    constexpr uint64_t total = 2 * frameBytes;
    const RawVolumeLayout layout{width, 1, 2, RawScalarType::Float32, true, 3, 5};
    const auto path = temp.filePath("wide-frames.raw");
    const QByteArray bigWord = QByteArray::fromHex("3F800001");
    const QByteArray tail1 = QByteArray::fromHex("7FC01234");
    const QByteArray tail2 = QByteArray::fromHex("80000000");
    if (!WriteFile(path, QByteArray("hdr") + bigWord.repeated(width - 1) + tail1 + "_gap_" +
                         bigWord.repeated(width - 1) + tail2 + "allowed trailer")) return false;
    const uint32_t word = 0x3f800001, last1 = 0x7fc01234, last2 = 0x80000000;
    const QByteArray middle = QByteArray(reinterpret_cast<const char*>(&word), 4).repeated(width - 1);
    const QByteArray expected = middle + QByteArray(reinterpret_cast<const char*>(&last1), 4) +
                                middle + QByteArray(reinterpret_cast<const char*>(&last2), 4);

    auto output = PreviousVolume();
    std::vector<uint64_t> progress;
    bool valid = true;
    auto control = TrackProgress(output, total, progress, valid);
    RawVolumeMetadata metadata;
    QString error = QStringLiteral("stale error");
    if (ProbeRawVolume(path, layout, &metadata, &error, control) != Status::Success || !error.isEmpty() ||
        !progress.empty() || metadata.width != width || metadata.height != 1 || metadata.depth != 2 ||
        metadata.type != RawScalarType::Float32 || !metadata.sourceBigEndian || metadata.payloadBytes != total)
        return false;

    control.isCancelled = [&] { return !progress.empty() && progress.back() > 0; };
    if (ReadRawVolume(path, layout, &output, &error, control) != Status::Cancelled || !error.isEmpty() ||
        !valid || progress.size() != 2 || progress.back() >= frameBytes || !IsPreviousVolume(output)) return false;

    progress.clear();
    control.isCancelled = [&] { return !progress.empty() && progress.back() == total; };
    if (ReadRawVolume(path, layout, &output, &error, control) != Status::Cancelled || !error.isEmpty() ||
        !valid || progress.empty() || progress.back() != total || !IsPreviousVolume(output)) return false;

    progress.clear();
    control.isCancelled = {};
    return ReadRawVolume(path, layout, &output, &error, control) == Status::Success && error.isEmpty() &&
           valid && progress.size() >= 5 && progress.back() == total && output.bytes == expected &&
           output.sourceBigEndian && output.type == RawScalarType::Float32 && output.sourcePath == path;
}

bool TestRawProbeAndReadErrors(const QTemporaryDir& temp)
{
    const auto path = temp.filePath("resize-during-read.raw");
    constexpr uint32_t width = 2 * 1024 * 1024;
    const RawVolumeLayout layout{width, 1, 1, RawScalarType::UInt8};
    if (!WriteFile(path, QByteArray(width, '\x11'))) return false;

    RawVolumeMetadata metadata;
    metadata.payloadBytes = 73;
    const auto max = std::numeric_limits<uint64_t>::max();
    const auto large = std::numeric_limits<uint32_t>::max();
    QString error;
    for (const RawVolumeLayout& bad : {RawVolumeLayout{large, large, 2, RawScalarType::UInt16},
                                      RawVolumeLayout{1, 1, 1, RawScalarType::UInt8, false, max, 0},
                                      RawVolumeLayout{1, 1, 2, RawScalarType::UInt8, false, 0, max},
                                      RawVolumeLayout{width + 1, 1, 1, RawScalarType::UInt8}}) {
        if (ProbeRawVolume(path, bad, &metadata, &error) != Status::Error || error.isEmpty() ||
            metadata.payloadBytes != 73) return false;
    }

    auto output = PreviousVolume();
    bool shrunk = false;
    uint64_t completed = 0;
    const RawVolumeReadControl control{{}, [&](uint64_t done, uint64_t) {
        if (done && !completed) shrunk = QFile::resize(path, static_cast<qint64>(done + 7));
        completed = done;
    }};
    return ReadRawVolume(path, layout, &output, &error, control) == Status::Error && shrunk &&
           completed > 0 && completed < width && !error.isEmpty() && IsPreviousVolume(output);
}

struct TiffPage {
    uint32_t width;
    uint32_t height;
    uint16_t bits;
    uint16_t sampleFormat;
    QByteArray pixels;
    uint16_t compression = COMPRESSION_NONE;
    uint16_t samplesPerPixel = 1;
    uint16_t photometric = PHOTOMETRIC_MINISBLACK;
    uint32_t rowsPerStrip = 1;
    QByteArray encodedStrip{};
};

bool WriteTiff(const QString& path, const char* mode, std::initializer_list<TiffPage> pages)
{
    const std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(TIFFOpenW(path.toStdWString().c_str(), mode), TIFFClose);
    if (!tiff) return false;
    for (const TiffPage& page : pages) {
        TIFF* handle = tiff.get();
        if (!TIFFSetField(handle, TIFFTAG_IMAGEWIDTH, page.width) ||
            !TIFFSetField(handle, TIFFTAG_IMAGELENGTH, page.height) ||
            !TIFFSetField(handle, TIFFTAG_BITSPERSAMPLE, page.bits) ||
            !TIFFSetField(handle, TIFFTAG_SAMPLEFORMAT, page.sampleFormat) ||
            !TIFFSetField(handle, TIFFTAG_SAMPLESPERPIXEL, page.samplesPerPixel) ||
            !TIFFSetField(handle, TIFFTAG_COMPRESSION, page.compression) ||
            !TIFFSetField(handle, TIFFTAG_PHOTOMETRIC, page.photometric) ||
            !TIFFSetField(handle, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
            !TIFFSetField(handle, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT) ||
            !TIFFSetField(handle, TIFFTAG_ROWSPERSTRIP, page.rowsPerStrip))
            return false;

        if (page.photometric == PHOTOMETRIC_PALETTE) {
            uint16_t red[256] = {}, green[256] = {}, blue[256] = {};
            red[1] = green[127] = blue[255] = 65535;
            if (page.bits != 8 || !TIFFSetField(handle, TIFFTAG_COLORMAP, red, green, blue))
                return false;
        }

        if (!page.encodedStrip.isEmpty()) {
            QByteArray encoded = page.encodedStrip;
            const auto size = static_cast<tmsize_t>(encoded.size());
            if (page.rowsPerStrip != page.height || TIFFWriteRawStrip(handle, 0, encoded.data(), size) != size)
                return false;
        } else {
            const auto rowBytes = static_cast<qsizetype>(TIFFScanlineSize64(handle));
            if (rowBytes <= 0 || rowBytes * page.height != page.pixels.size()) return false;
            QByteArray writablePixels = page.pixels;
            char* rowData = writablePixels.data();
            for (uint32_t row = 0; row < page.height; ++row) {
                if (TIFFWriteScanline(handle, rowData + rowBytes * row, row, 0) != 1) return false;
            }
        }
        if (!TIFFWriteDirectory(handle)) return false;
    }
    return true;
}

bool ExpectTiffPixels(const QString& path, RawScalarType type, uint32_t width, uint32_t height, uint32_t depth,
                      const QByteArray& expected)
{
    RawVolumeData data;
    QString error;
    if (LoadTiffVolume(path, &data, &error) && data.type == type && data.width == width &&
        data.height == height && data.depth == depth && data.bytes == expected)
        return true;
    std::cerr << path.toStdString() << ": TIFF mismatch: type=" << static_cast<int>(data.type)
              << " size=" << data.width << 'x' << data.height << 'x' << data.depth
              << " bytes=" << data.bytes.size() << ' ' << error.toStdString() << '\n';
    return false;
}

bool ExpectTiffRejection(const QString& path, const QString& errorPart)
{
    RawVolumeData data;
    const QByteArray sentinel("previous volume");
    data.bytes = sentinel;
    QString error;
    if (!LoadTiffVolume(path, &data, &error) && error.contains(errorPart) && data.bytes == sentinel) return true;
    std::cerr << path.toStdString() << ": expected TIFF rejection: " << errorPart.toStdString()
              << "; actual error: " << error.toStdString() << '\n';
    return false;
}

bool TestHandWrittenMultiPageTiff(const QString& path)
{
    QByteArray tiff(256, '\0');
    auto put16 = [&tiff](int offset, uint16_t value) {
        tiff[offset] = static_cast<char>(value & 0xff);
        tiff[offset + 1] = static_cast<char>((value >> 8) & 0xff);
    };
    auto put32 = [&tiff](int offset, uint32_t value) {
        for (int i = 0; i < 4; ++i) tiff[offset + i] = static_cast<char>((value >> (i * 8)) & 0xff);
    };
    auto putIfd = [&](int offset, uint32_t stripOffset, uint32_t next) {
        put16(offset, 9);
        const uint16_t tags[] = {256, 257, 258, 259, 262, 273, 277, 278, 279};
        const uint16_t types[] = {3, 3, 3, 3, 3, 4, 3, 4, 4};
        const uint32_t values[] = {2, 2, 16, 1, 1, stripOffset, 1, 2, 8};
        for (int i = 0; i < 9; ++i) {
            const int entry = offset + 2 + i * 12;
            put16(entry, tags[i]);
            put16(entry + 2, types[i]);
            put32(entry + 4, 1);
            if (types[i] == 3) put16(entry + 8, static_cast<uint16_t>(values[i]));
            else put32(entry + 8, values[i]);
        }
        put32(offset + 2 + 9 * 12, next);
    };
    tiff[0] = 'I'; tiff[1] = 'I'; put16(2, 42); put32(4, 8);
    putIfd(8, 124, 132);
    putIfd(132, 248, 0);
    const uint16_t expected[] = {1, 257, 4097, 65535, 9, 511, 8193, 32768};
    for (int index = 0; index < 4; ++index) {
        put16(124 + 2 * index, expected[index]);
        put16(248 + 2 * index, expected[4 + index]);
    }
    if (!WriteFile(path, tiff) || !ExpectTiffPixels(path, RawScalarType::UInt16, 2, 2, 2, SampleBytes(expected)))
        return false;
    // A nonzero, unreadable next-directory pointer is not a normal end of stream.
    put32(132 + 2 + 9 * 12, 4096);
    RawVolumeMetadata metadata;
    QString error;
    metadata.payloadBytes = 73;
    return WriteFile(path, tiff) && ProbeTiffVolume(path, &metadata, &error) == Status::Error &&
           error.contains(QStringLiteral("目录失败")) && metadata.payloadBytes == 73;
}

bool TestAllTiffScalarTypes(const QTemporaryDir& temp)
{
    const uint8_t unsigned8[] = {0, 127, 165, 255};
    const int8_t signed8[] = {-128, -3, 0, 127};
    const uint16_t unsigned16[] = {0, 257, 4097, 65535};
    const int16_t signed16[] = {-32768, -257, 0, 32767};
    const uint16_t float16Bits[] = {0xbc00u, 0x8000u, 0x0001u, 0x7e55u};
    // Float32 bit patterns: negative finite, negative zero, subnormal, NaN with payload.
    const uint32_t float32Bits[] = {0xc2f68000u, 0x80000000u, 0x00000001u, 0x7fc01234u};
    const struct {
        const char* name;
        RawScalarType type;
        TiffPage page;
    } cases[] = {
        {"uint8", RawScalarType::UInt8, {2, 2, 8, SAMPLEFORMAT_UINT, SampleBytes(unsigned8)}},
        {"int8", RawScalarType::Int8, {2, 2, 8, SAMPLEFORMAT_INT, SampleBytes(signed8)}},
        {"uint16", RawScalarType::UInt16, {2, 2, 16, SAMPLEFORMAT_UINT, SampleBytes(unsigned16)}},
        {"int16", RawScalarType::Int16, {2, 2, 16, SAMPLEFORMAT_INT, SampleBytes(signed16)}},
        {"float32", RawScalarType::Float32, {2, 2, 32, SAMPLEFORMAT_IEEEFP, SampleBytes(float32Bits)}},
        {"float16", RawScalarType::Float16, {2, 2, 16, SAMPLEFORMAT_IEEEFP, SampleBytes(float16Bits)}},
    };
    for (const auto& test : cases) {
        for (const char* mode : {"wl", "wb"}) {
            const QString path = temp.filePath(QStringLiteral("标量-%1-%2.tif")
                                                  .arg(QString::fromLatin1(test.name), QString::fromLatin1(mode)));
            if (!WriteTiff(path, mode, {test.page})) {
                std::cerr << "Could not write scalar TIFF: " << test.name << " (" << mode << ")\n";
                return false;
            }
            if (!ExpectTiffPixels(path, test.type, 2, 2, 1, test.page.pixels)) return false;
        }
    }
    return true;
}

bool TestGeneratedMultiPageTiffs(const QTemporaryDir& temp)
{
    const TiffPage first{2, 2, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("0180f0ff")};
    const TiffPage second{2, 2, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("023409ac")};
    const QString matchingPath = temp.filePath("matching-pages.tif");
    if (!WriteTiff(matchingPath, "wl", {first, second}) ||
        !ExpectTiffPixels(matchingPath, RawScalarType::UInt8, 2, 2, 2, first.pixels + second.pixels))
        return false;

    const TiffPage wrongWidth{1, 2, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("7fff")};
    const QString widthPath = temp.filePath("different-page-width.tif");
    if (!WriteTiff(widthPath, "wl", {first, wrongWidth}) ||
        !ExpectTiffRejection(widthPath, QStringLiteral("不一致")))
        return false;

    const TiffPage wrongType{2, 2, 8, SAMPLEFORMAT_INT, second.pixels};
    const QString typePath = temp.filePath("different-page-type.tif");
    return WriteTiff(typePath, "wl", {first, wrongType}) && ExpectTiffRejection(typePath, QStringLiteral("不一致"));
}

bool TestTiffProbeAndChunkedRead(const QTemporaryDir& temp)
{
    const uint32_t a[] = {0xc2f68000u, 0x7fc01234u};
    const uint32_t b[] = {0x80000000u, 0x00000001u};
    constexpr uint32_t height = 130;
    constexpr uint64_t pageBytes = sizeof(a) * height;
    constexpr uint64_t total = 2 * pageBytes;
    const TiffPage first{2, height, 32, SAMPLEFORMAT_IEEEFP, SampleBytes(a).repeated(height), COMPRESSION_LZW};
    const TiffPage second{2, height, 32, SAMPLEFORMAT_IEEEFP, SampleBytes(b).repeated(height), COMPRESSION_PACKBITS};
    const auto path = temp.filePath(QStringLiteral("分块-多页.tif"));
    if (!WriteTiff(path, "wb", {first, second})) return false;

    auto output = PreviousVolume();
    std::vector<uint64_t> progress;
    bool valid = true;
    auto control = TrackProgress(output, total, progress, valid);
    RawVolumeMetadata metadata;
    QString error = QStringLiteral("stale error");
    if (ProbeTiffVolume(path, &metadata, &error, control) != Status::Success || !error.isEmpty() ||
        !progress.empty() || metadata.width != 2 || metadata.height != height || metadata.depth != 2 ||
        metadata.type != RawScalarType::Float32 || !metadata.sourceBigEndian || metadata.payloadBytes != total)
        return false;

    int polls = 0;
    control.isCancelled = [&] { return ++polls > 2; };
    metadata.payloadBytes = 73;
    if (ProbeTiffVolume(path, &metadata, &error, control) != Status::Cancelled || !error.isEmpty() ||
        !progress.empty() || metadata.payloadBytes != 73) return false;

    control.isCancelled = [&] { return !progress.empty() && progress.back() > 0; };
    if (ReadTiffVolume(path, &output, &error, control) != Status::Cancelled || !error.isEmpty() ||
        !valid || progress.size() != 2 || progress.back() >= pageBytes || !IsPreviousVolume(output)) return false;

    progress.clear();
    control.isCancelled = {};
    return ReadTiffVolume(path, &output, &error, control) == Status::Success && error.isEmpty() &&
           valid && progress.size() > 3 && progress.back() == total && output.sourceBigEndian &&
           output.bytes == first.pixels + second.pixels && output.depth == 2 && output.sourcePath == path;
}

bool TestTiffProbeDoesNotDecode(const QTemporaryDir& temp)
{
    const TiffPage good{2, 1, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("017f")};
    TiffPage corrupt = good;
    corrupt.compression = COMPRESSION_PACKBITS;
    corrupt.encodedStrip = QByteArray::fromHex("ff"); // Repeat instruction without its sample byte.
    const auto path = temp.filePath("bad-second-strip.tif");
    if (!WriteTiff(path, "wl", {good, corrupt})) return false;

    RawVolumeMetadata metadata;
    QString error;
    auto output = PreviousVolume();
    std::vector<uint64_t> progress;
    bool valid = true;
    const auto control = TrackProgress(output, 4, progress, valid);
    return ProbeTiffVolume(path, &metadata, &error, control) == Status::Success &&
           progress.empty() && metadata.depth == 2 && metadata.payloadBytes == 4 &&
           ReadTiffVolume(path, &output, &error, control) == Status::Error &&
           error.contains(QStringLiteral("解码 TIFF 第 2 页")) && valid &&
           progress == std::vector<uint64_t>{0, 2} && IsPreviousVolume(output);
}

bool TestTiffCodecs(const QTemporaryDir& temp)
{
    const QByteArray deflateStoredBlock = QByteArray::fromHex("7801010400fbff017fa5ff03ce0225");
    const struct {
        const char* name;
        uint16_t compression;
        bool optional;
    } codecs[] = {
        {"none", COMPRESSION_NONE, false},
        {"lzw", COMPRESSION_LZW, false},
        {"packbits", COMPRESSION_PACKBITS, false},
        {"deflate", COMPRESSION_DEFLATE, true},
        {"adobe-deflate", COMPRESSION_ADOBE_DEFLATE, true},
    };
    for (const auto& codec : codecs) {
        const bool configured = TIFFIsCODECConfigured(codec.compression) != 0;
        if (!configured && !codec.optional) {
            std::cerr << "Required TIFF codec is not configured: " << codec.name << '\n';
            return false;
        }

        TiffPage page{2, 2, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("017fa5ff")};
        page.compression = codec.compression;
        page.rowsPerStrip = page.height;
        if (codec.optional) page.encodedStrip = deflateStoredBlock;
        const QString path = temp.filePath(QString::fromLatin1(codec.name) + QStringLiteral(".tif"));
        if (!WriteTiff(path, "wl", {page})) {
            std::cerr << "Could not write TIFF codec fixture: " << codec.name << '\n';
            return false;
        }
        if (configured) {
            if (!ExpectTiffPixels(path, RawScalarType::UInt8, 2, 2, 1, page.pixels)) return false;
        } else if (!ExpectTiffRejection(path, QStringLiteral("未配置"))) {
            return false;
        }
        std::cout << "TIFF codec " << codec.name << (configured ? ": decoded byte-for-byte\n" : ": rejected (not configured)\n");
    }
    return true;
}

bool TestTiffColorRejection(const QTemporaryDir& temp)
{
    TiffPage rgb{2, 2, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("ff000000ff000000ffffffff")};
    rgb.samplesPerPixel = 3;
    rgb.photometric = PHOTOMETRIC_RGB;
    const QString rgbPath = temp.filePath("rgb.tif");
    if (!WriteTiff(rgbPath, "wl", {rgb}) || !ExpectTiffRejection(rgbPath, QStringLiteral("MINISBLACK")))
        return false;

    TiffPage palette{2, 2, 8, SAMPLEFORMAT_UINT, QByteArray::fromHex("017fa5ff")};
    palette.photometric = PHOTOMETRIC_PALETTE;
    const QString palettePath = temp.filePath("palette.tif");
    return WriteTiff(palettePath, "wl", {palette}) && ExpectTiffRejection(palettePath, QStringLiteral("MINISBLACK"));
}

bool TestUnsupportedInteger32ImportRejection(const QTemporaryDir& temp)
{
    const auto rawPath = temp.filePath(QStringLiteral("unsupported-integer32.raw"));
    const QByteArray rawPixels = QByteArray::fromHex("0102030405060708");
    if (!WriteFile(rawPath, rawPixels)) return false;

    for (const auto type : {RawScalarType::UInt32, RawScalarType::Int32}) {
        auto previous = PreviousVolume();
        QString error;
        RawVolumeMetadata metadata;
        if (ProbeRawVolume(rawPath, {2, 1, 1, type}, &metadata, &error) != Status::Error ||
            !error.contains(QStringLiteral("UInt32 或 Int32")) ||
            ReadRawVolume(rawPath, {2, 1, 1, type}, &previous, &error) != Status::Error ||
            !error.contains(QStringLiteral("UInt32 或 Int32")) || !IsPreviousVolume(previous))
            return false;
    }

    const std::uint32_t pixels[]{0x01020304u, 0x05060708u};
    for (const auto& [name, sampleFormat] : {std::pair{"uint32", SAMPLEFORMAT_UINT},
                                              std::pair{"int32", SAMPLEFORMAT_INT}}) {
        const auto path = temp.filePath(QStringLiteral("unsupported-%1.tif").arg(QString::fromLatin1(name)));
        const TiffPage page{2, 1, 32, static_cast<std::uint16_t>(sampleFormat), SampleBytes(pixels)};
        if (!WriteTiff(path, "wl", {page}) ||
            !ExpectTiffRejection(path, QStringLiteral("UInt32 或 Int32"))) return false;

        RawVolumeMetadata metadata;
        QString error;
        if (ProbeTiffVolume(path, &metadata, &error) != Status::Error ||
            !error.contains(QStringLiteral("UInt32 或 Int32"))) return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    if (!temp.isValid()) return 1;

    if (!TestHeaderFrameOffsetsAndEndian(temp.filePath("offsets.raw"))) {
        std::cerr << "Header/frame offset or endian test failed.\n";
        return 1;
    }
    if (!TestTruncatedFrameIsRejected(temp.filePath("truncated.raw"))) {
        std::cerr << "Truncated RAW test failed.\n";
        return 1;
    }
    if (!TestAllScalarWidths(temp.filePath("scalar-types.raw"))) {
        std::cerr << "Scalar width or endian test failed.\n";
        return 1;
    }
    if (!TestRawProbeAndChunkedRead(temp) || !TestRawProbeAndReadErrors(temp)) {
        std::cerr << "RAW preflight, payload progress, cancellation, overflow or short-read test failed.\n";
        return 1;
    }
    if (!TestHandWrittenMultiPageTiff(temp.filePath("manual-multipage.tif"))) {
        std::cerr << "Hand-written multi-page TIFF test failed.\n";
        return 1;
    }
    if (!TestAllTiffScalarTypes(temp)) {
        std::cerr << "TIFF scalar type or endian test failed.\n";
        return 1;
    }
    if (!TestGeneratedMultiPageTiffs(temp)) {
        std::cerr << "Generated multi-page TIFF test failed.\n";
        return 1;
    }
    if (!TestTiffProbeAndChunkedRead(temp) || !TestTiffProbeDoesNotDecode(temp)) {
        std::cerr << "TIFF metadata-only probe, row progress, cancellation or decode error test failed.\n";
        return 1;
    }
    if (!TestTiffCodecs(temp)) {
        std::cerr << "TIFF codec test failed.\n";
        return 1;
    }
    if (!TestTiffColorRejection(temp)) {
        std::cerr << "TIFF color rejection test failed.\n";
        return 1;
    }
    if (!TestUnsupportedInteger32ImportRejection(temp)) {
        std::cerr << "Unsupported UInt32/Int32 import rejection test failed.\n";
        return 1;
    }

    std::cout << "RawData tests passed.\n";
    return 0;
}
