#include "../../imaging/MprTiffWriter.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <tiffio.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (condition) return;
    std::cerr << "MprTiffWriterTests.cpp(" << line << "): CHECK failed: " << expression << '\n';
    ++failures;
}

#define CHECK(expression) check((expression), #expression, __LINE__)

struct TiffHandle {
    TIFF* value = nullptr;
    ~TiffHandle() { if (value) TIFFClose(value); }
};

bool readImage(const QString& path, std::uint32_t& width, std::uint32_t& height,
               std::uint16_t& bits, std::uint16_t& sampleFormat,
               std::vector<std::uint8_t>& pixels, float& xResolution, float& yResolution) {
    const auto nativePath = path.toStdWString();
    TiffHandle tiff{TIFFOpenW(nativePath.c_str(), "r")};
    if (!tiff.value || !TIFFGetField(tiff.value, TIFFTAG_IMAGEWIDTH, &width) ||
        !TIFFGetField(tiff.value, TIFFTAG_IMAGELENGTH, &height) ||
        !TIFFGetField(tiff.value, TIFFTAG_BITSPERSAMPLE, &bits) ||
        !TIFFGetField(tiff.value, TIFFTAG_SAMPLEFORMAT, &sampleFormat) ||
        !TIFFGetField(tiff.value, TIFFTAG_XRESOLUTION, &xResolution) ||
        !TIFFGetField(tiff.value, TIFFTAG_YRESOLUTION, &yResolution)) return false;

    const std::size_t bytesPerPixel = bits / 8;
    if (!bytesPerPixel || width > std::numeric_limits<std::size_t>::max() / bytesPerPixel ||
        height > std::numeric_limits<std::size_t>::max() / (width * bytesPerPixel)) return false;
    pixels.resize(static_cast<std::size_t>(width) * height * bytesPerPixel);
    const auto rowBytes = static_cast<std::size_t>(width) * bytesPerPixel;
    for (std::uint32_t row = 0; row < height; ++row) {
        if (TIFFReadScanline(tiff.value, pixels.data() + static_cast<std::size_t>(row) * rowBytes,
                             row, 0) < 0) return false;
    }
    return true;
}

void testUInt16XY(QTemporaryDir& directory) {
    const std::array<std::uint16_t, 4> source{1, 2, 3, 4};
    const auto path = directory.filePath(QStringLiteral("xy-u16.tif"));
    const vg::imaging::MprTiffImageView image{
        2, 2, 2 * sizeof(std::uint16_t), sizeof(source), vg::imaging::ScalarType::UInt16,
        vg::imaging::MprTiffPlane::XY, reinterpret_cast<const std::uint8_t*>(source.data()), 0.5, 0.25};
    QString error;
    CHECK(vg::imaging::writeMprTiff(path, image, vg::imaging::MprTiffMode::FullRange, 0, 1, &error));
    CHECK(error.isEmpty());

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint16_t bits = 0;
    std::uint16_t format = 0;
    float xResolution = 0.0f;
    float yResolution = 0.0f;
    std::vector<std::uint8_t> pixels;
    CHECK(readImage(path, width, height, bits, format, pixels, xResolution, yResolution));
    CHECK(width == 2 && height == 2);
    CHECK(bits == 16 && format == SAMPLEFORMAT_UINT);
    CHECK(std::abs(xResolution - 50.8f) < 0.001f);
    CHECK(std::abs(yResolution - 101.6f) < 0.001f);
    CHECK(pixels.size() == sizeof(source));
    CHECK(pixels.size() == sizeof(source) && std::memcmp(pixels.data(), source.data(), sizeof(source)) == 0);
}

void testXZRowOrder(QTemporaryDir& directory) {
    const std::array<std::uint16_t, 6> source{1, 2, 3, 4, 5, 6};
    const auto path = directory.filePath(QStringLiteral("xz-u16.tif"));
    const vg::imaging::MprTiffImageView image{
        2, 3, 2 * sizeof(std::uint16_t), sizeof(source), vg::imaging::ScalarType::UInt16,
        vg::imaging::MprTiffPlane::XZ, reinterpret_cast<const std::uint8_t*>(source.data()), 0.5, 0.25};
    QString error;
    CHECK(vg::imaging::writeMprTiff(path, image, vg::imaging::MprTiffMode::FullRange, 0, 1, &error));

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint16_t bits = 0;
    std::uint16_t format = 0;
    float xResolution = 0.0f;
    float yResolution = 0.0f;
    std::vector<std::uint8_t> pixels;
    CHECK(readImage(path, width, height, bits, format, pixels, xResolution, yResolution));
    const std::array<std::uint16_t, 6> expected{5, 6, 3, 4, 1, 2};
    CHECK(width == 2 && height == 3 && bits == 16);
    CHECK(pixels.size() == sizeof(expected) && std::memcmp(pixels.data(), expected.data(), sizeof(expected)) == 0);
    CHECK(std::abs(xResolution - 50.8f) < 0.001f);
    CHECK(std::abs(yResolution - 101.6f) < 0.001f);
}

void testYZTransposeAndSpacing(QTemporaryDir& directory) {
    const std::array<std::uint16_t, 6> source{1, 2, 3, 4, 5, 6};
    const auto path = directory.filePath(QStringLiteral("yz-u16.tif"));
    const vg::imaging::MprTiffImageView image{
        2, 3, 2 * sizeof(std::uint16_t), sizeof(source), vg::imaging::ScalarType::UInt16,
        vg::imaging::MprTiffPlane::YZ, reinterpret_cast<const std::uint8_t*>(source.data()), 0.5, 0.25};
    QString error;
    CHECK(vg::imaging::writeMprTiff(path, image, vg::imaging::MprTiffMode::FullRange, 0, 1, &error));

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint16_t bits = 0;
    std::uint16_t format = 0;
    float xResolution = 0.0f;
    float yResolution = 0.0f;
    std::vector<std::uint8_t> pixels;
    CHECK(readImage(path, width, height, bits, format, pixels, xResolution, yResolution));
    const std::array<std::uint16_t, 6> expected{1, 3, 5, 2, 4, 6};
    CHECK(width == 3 && height == 2 && bits == 16);
    CHECK(pixels.size() == sizeof(expected) && std::memcmp(pixels.data(), expected.data(), sizeof(expected)) == 0);
    CHECK(std::abs(xResolution - 101.6f) < 0.001f);
    CHECK(std::abs(yResolution - 50.8f) < 0.001f);
}

void testCurrentWindowMapsNonFiniteFloatToZeroThenWindow(QTemporaryDir& directory) {
    const std::array<float, 6> source{
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -200.0f, 0.0f, 200.0f};
    const auto path = directory.filePath(QStringLiteral("window-f32.tif"));
    const vg::imaging::MprTiffImageView image{
        source.size(), 1, source.size() * sizeof(float), sizeof(source), vg::imaging::ScalarType::Float32,
        vg::imaging::MprTiffPlane::XY, reinterpret_cast<const std::uint8_t*>(source.data()), 1.0, 1.0};
    QString error;
    CHECK(vg::imaging::writeMprTiff(path, image, vg::imaging::MprTiffMode::CurrentWindow, -100, 100, &error));

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint16_t bits = 0;
    std::uint16_t format = 0;
    float xResolution = 0.0f;
    float yResolution = 0.0f;
    std::vector<std::uint8_t> pixels;
    CHECK(readImage(path, width, height, bits, format, pixels, xResolution, yResolution));
    const std::array<std::uint8_t, 6> expected{128, 128, 128, 0, 128, 255};
    CHECK(width == source.size() && height == 1 && bits == 8 && format == SAMPLEFORMAT_UINT);
    CHECK(pixels.size() == expected.size() && std::memcmp(pixels.data(), expected.data(), expected.size()) == 0);
}

void testInvalidRequestLeavesTargetUntouched(QTemporaryDir& directory) {
    const auto path = directory.filePath(QStringLiteral("existing.tif"));
    const QByteArray original("existing-file-content");
    QFile target(path);
    CHECK(target.open(QIODevice::WriteOnly));
    CHECK(target.write(original) == original.size());
    target.close();

    const std::array<std::uint16_t, 1> source{42};
    const vg::imaging::MprTiffImageView image{
        1, 1, sizeof(std::uint16_t), sizeof(source), vg::imaging::ScalarType::UInt16,
        vg::imaging::MprTiffPlane::XY, reinterpret_cast<const std::uint8_t*>(source.data()), 1.0, 1.0};
    QString error;
    CHECK(!vg::imaging::writeMprTiff(path, image, vg::imaging::MprTiffMode::CurrentWindow, 1, 1, &error));
    CHECK(!error.isEmpty());
    CHECK(target.open(QIODevice::ReadOnly));
    CHECK(target.readAll() == original);
}

void testInvalidEnumsAreRejected(QTemporaryDir& directory) {
    const std::array<std::uint16_t, 1> source{42};
    const auto path = directory.filePath(QStringLiteral("invalid-enum.tif"));
    vg::imaging::MprTiffImageView image{
        1, 1, sizeof(std::uint16_t), sizeof(source), vg::imaging::ScalarType::UInt16,
        static_cast<vg::imaging::MprTiffPlane>(99), reinterpret_cast<const std::uint8_t*>(source.data()), 1.0, 1.0};
    QString error;
    CHECK(!vg::imaging::writeMprTiff(path, image, vg::imaging::MprTiffMode::FullRange, 0, 1, &error));
    CHECK(!error.isEmpty());
    image.plane = vg::imaging::MprTiffPlane::XY;
    CHECK(!vg::imaging::writeMprTiff(path, image, static_cast<vg::imaging::MprTiffMode>(99), 0, 1, &error));
    CHECK(!error.isEmpty());
    CHECK(!QFile::exists(path));
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    CHECK(directory.isValid());
    if (directory.isValid()) {
        testUInt16XY(directory);
        testXZRowOrder(directory);
        testYZTransposeAndSpacing(directory);
        testCurrentWindowMapsNonFiniteFloatToZeroThenWindow(directory);
        testInvalidRequestLeavesTargetUntouched(directory);
        testInvalidEnumsAreRejected(directory);
    }
    if (failures) {
        std::cerr << "MprTiffWriterTests failures=" << failures << '\n';
        return 1;
    }
    std::cout << "MprTiffWriter tests passed\n";
    return 0;
}
