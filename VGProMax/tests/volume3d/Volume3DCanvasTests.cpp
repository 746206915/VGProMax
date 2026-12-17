#include "../../ui/volume3d/Volume3DCanvas.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QImage>
#include <QLoggingCategory>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QVersionNumber>
#include <QVulkanFunctions>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

constexpr std::size_t kSide = 8;
constexpr std::size_t kVoxels = kSide * kSide * kSide;
constexpr char kKnownPresentError[] = "VUID-vkQueueSubmit-pSignalSemaphores-00067";
std::atomic<int> knownPresentErrors{0};
std::atomic<int> unexpectedValidation{0};
std::atomic<int> sizeRejections{0};

void messageHandler(QtMsgType type, const QMessageLogContext&, const QString& message) {
    if (type == QtDebugMsg || type == QtInfoMsg)
        return;
    if (message.startsWith(QStringLiteral("Volume3DCanvas:")) &&
        message.contains(QStringLiteral("exceeds the GPU 3D image limits")))
        ++sizeRejections;
    std::fprintf(stderr, "%s\n", qPrintable(message));
}

bool validationFilter(VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT, std::uint64_t,
                      std::size_t, std::int32_t, const char*, const char* message) {
    if (!(flags & (VK_DEBUG_REPORT_ERROR_BIT_EXT | VK_DEBUG_REPORT_WARNING_BIT_EXT |
                   VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT)))
        return false;
    if (std::strstr(message, kKnownPresentError)) {
        ++knownPresentErrors;
        std::fprintf(stderr, "Qt Vulkan presentation validation: %s\n", message);
        return true;
    }
    ++unexpectedValidation;
    std::fprintf(stderr, "Unexpected Vulkan validation: %s\n", message);
    return true;
}

void showWindow(QVulkanWindow& window) {
    window.show();
    QElapsedTimer timeout;
    timeout.start();
    while ((!window.isExposed() || !window.isValid()) && timeout.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    CHECK(window.isExposed() && window.isValid());
}

void configureWindow(QVulkanWindow& window, int deviceIndex) {
    window.setPhysicalDeviceIndex(deviceIndex);
    window.QWindow::setFlags(Qt::Tool | Qt::WindowDoesNotAcceptFocus | Qt::FramelessWindowHint);
    window.resize(240, 240);
}

void presentFrames(QVulkanWindow& window, int count) {
    for (int frame = 0; frame < count; ++frame) {
        window.requestUpdate();
        QEventLoop loop;
        QTimer::singleShot(35, &loop, &QEventLoop::quit);
        loop.exec();
    }
}

int pixel(const QImage& image, double x, double y) {
    const auto color = image.pixelColor(static_cast<int>(x * image.width()), static_cast<int>(y * image.height()));
    CHECK(color.red() == color.green() && color.green() == color.blue());
    return color.red();
}

QImage readback(Volume3DCanvas& canvas) {
    auto image = canvas.grab();
    CHECK(!image.isNull());
    return image;
}

void expectBackground(const QImage& image, const char* stage) {
    const auto topLeft = pixel(image, 0.25, 0.25);
    const auto topRight = pixel(image, 0.75, 0.25);
    const auto bottomLeft = pixel(image, 0.25, 0.75);
    const auto bottomRight = pixel(image, 0.75, 0.75);
    if (topLeft != 0 || topRight != 0 || bottomLeft != 0 || bottomRight != 0) {
        std::fprintf(stderr, "%s background: %d %d %d %d\n", stage, topLeft, topRight, bottomLeft, bottomRight);
        throw std::runtime_error("expected black background");
    }
}

template<class Scalar>
vg::mpr::VolumeView makeView(const std::array<Scalar, kVoxels>& source, vg::mpr::ScalarType type) {
    vg::mpr::VolumeView view;
    view.data = source.data();
    view.byteLength = sizeof(source);
    view.sizeX = view.sizeY = view.sizeZ = kSide;
    view.scalarType = type;
    return view;
}

void testVolume(QVulkanInstance& instance, int deviceIndex, int samples) {
    const auto knownBefore = knownPresentErrors.load();
    Volume3DSnapshot retained;
    std::array<std::uint16_t, kVoxels> source{};
    for (std::size_t z = 0; z < kSide; ++z) {
        for (std::size_t y = 0; y < kSide; ++y) {
            for (std::size_t x = 0; x < kSide; ++x) {
                auto& voxel = source[(z * kSide + y) * kSide + x];
                if (x >= 5 && y >= 5)
                    voxel = 65535;
                else if (y <= 2 && x <= 2)
                    voxel = z >= 4 ? 65535 : 32768;
                else if (y <= 2 && x >= 5)
                    voxel = z >= 4 ? 32768 : 65535;
            }
        }
    }

    int bright = 0;
    int nearBright = 0;
    int farBright = 0;
    int rotatedBright = 0;
    int replacementBright = 0;
    int adjacentUInt32Bright = 0;
    int uint16UnormBright = 0;
    int float16Bright = 0;
    {
        Volume3DCanvas canvas(&instance, QColor(0, 0, 0));
        configureWindow(canvas, deviceIndex);
        if (!canvas.supportedSampleCounts().contains(samples)) {
            CHECK(samples != 1);
            std::printf("SKIP device=%d samples=%d unsupported\n", deviceIndex, samples);
            return;
        }
        canvas.setSampleCount(samples);
        showWindow(canvas);
        CHECK(canvas.supportsGrab());
        expectBackground(readback(canvas), "initial");

        auto volume = makeView(source, vg::mpr::ScalarType::UInt16);
        CHECK(canvas.setVolume(volume));
        retained = canvas.volumeSnapshot();
        const auto normal = readback(canvas);
        bright = pixel(normal, 0.75, 0.25);
        nearBright = pixel(normal, 0.25, 0.75);
        farBright = pixel(normal, 0.75, 0.75);
        CHECK(bright >= 230 && pixel(normal, 0.25, 0.25) == 0);
        CHECK(farBright >= 90 && nearBright >= farBright + 35);
        presentFrames(canvas, 12);

        volume.axisX = {0.0, 1.0, 0.0};
        volume.axisY = {-1.0, 0.0, 0.0};
        CHECK(canvas.setVolume(volume));
        const auto rotated = readback(canvas);
        rotatedBright = pixel(rotated, 0.25, 0.25);
        CHECK(std::abs(rotatedBright - bright) <= 2);
        CHECK(std::abs(pixel(rotated, 0.75, 0.25) - farBright) <= 2);
        CHECK(pixel(rotated, 0.25, 0.75) == 0);

        std::array<float, kVoxels> replacement;
        for (std::size_t z = 0; z < kSide; ++z) {
            for (std::size_t y = 0; y < kSide; ++y) {
                for (std::size_t x = 0; x < kSide; ++x) {
                    replacement[(z * kSide + y) * kSide + x] = x >= 5
                        ? std::numeric_limits<float>::quiet_NaN() : (x <= 2 && y >= 5 ? 3.0f : -2.0f);
                }
            }
        }
        auto floatView = makeView(replacement, vg::mpr::ScalarType::Float32);
        floatView.spacingX = 2.0;
        floatView.center = {14.0, -23.0, 55.0};
        bool accepted = false;
        std::jthread loader([&] { accepted = canvas.setVolume(floatView); });
        loader.join();
        CHECK(accepted);
        const auto raw = canvas.volumeSnapshot();
        CHECK(raw.view().scalarType == floatView.scalarType && raw.view().center.y == -23.0);
        CHECK(raw.view().spacingX == 2.0 && raw.view().byteLength == sizeof(replacement));
        CHECK(std::memcmp(raw.bytes().data(), replacement.data(), sizeof(replacement)) == 0);
        const auto elongated = readback(canvas);
        replacementBright = pixel(elongated, 0.25, 0.35);
        CHECK(replacementBright >= 230);
        CHECK(pixel(elongated, 0.75, 0.35) == 0 && pixel(elongated, 0.25, 0.20) == 0);

        std::array<std::uint32_t, kVoxels> adjacent;
        adjacent.fill(4'000'000'000u);
        adjacent[(6 * kSide + 6) * kSide + 6] += 1;
        CHECK(canvas.setVolume(makeView(adjacent, vg::mpr::ScalarType::UInt32)));
        const auto adjacentImage = readback(canvas);
        adjacentUInt32Bright = pixel(adjacentImage, 0.75, 0.25);
        CHECK(adjacentUInt32Bright >= 100 && pixel(adjacentImage, 0.25, 0.25) == 0);

        VkImageFormatProperties float16Limits{};
        const VkResult float16Support = instance.functions()->vkGetPhysicalDeviceImageFormatProperties(
            canvas.physicalDevice(), VK_FORMAT_R16_SFLOAT, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &float16Limits);
        if (float16Support == VK_SUCCESS) {
            std::array<std::uint16_t, kVoxels> float16Source{};
            for (std::size_t index = 0; index < kVoxels; ++index) {
                float16Source[index] = source[index] == 0 ? 0u
                    : source[index] == 32768 ? 0x3800u : 0x3c00u;
            }
            CHECK(canvas.setVolume(makeView(float16Source, vg::mpr::ScalarType::Float16)));
            const auto float16Image = readback(canvas);
            float16Bright = pixel(float16Image, 0.75, 0.25);
            CHECK(float16Bright >= 230 && pixel(float16Image, 0.25, 0.25) == 0);
            CHECK(std::abs(float16Bright - bright) <= 2);

            const auto float16Snapshot = canvas.volumeSnapshot();
            CHECK(float16Snapshot.view().scalarType == vg::mpr::ScalarType::Float16);
            CHECK(float16Snapshot.bytes().size() == sizeof(float16Source));
            CHECK(std::memcmp(float16Snapshot.bytes().data(), float16Source.data(), sizeof(float16Source)) == 0);
        }

        VkImageFormatProperties uint16Limits{};
        const VkResult uint16Support = instance.functions()->vkGetPhysicalDeviceImageFormatProperties(
            canvas.physicalDevice(), VK_FORMAT_R16_UNORM, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &uint16Limits);
        if (uint16Support == VK_SUCCESS) {
            CHECK(canvas.setVolume(makeView(source, vg::mpr::ScalarType::UInt16)));
            const auto uint16Image = readback(canvas);
            uint16UnormBright = pixel(uint16Image, 0.75, 0.25);
            CHECK(uint16UnormBright >= 230 && pixel(uint16Image, 0.25, 0.25) == 0);
            CHECK(std::abs(uint16UnormBright - bright) <= 2);
            const auto uint16Snapshot = canvas.volumeSnapshot();
            CHECK(uint16Snapshot.view().scalarType == vg::mpr::ScalarType::UInt16);
            CHECK(uint16Snapshot.bytes().size() == sizeof(source));
            CHECK(std::memcmp(uint16Snapshot.bytes().data(), source.data(), sizeof(source)) == 0);
        }

        VkPhysicalDeviceProperties properties{};
        instance.functions()->vkGetPhysicalDeviceProperties(canvas.physicalDevice(), &properties);
        VkImageFormatProperties formatLimits{};
        CHECK(instance.functions()->vkGetPhysicalDeviceImageFormatProperties(
            canvas.physicalDevice(), VK_FORMAT_R32_SFLOAT, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &formatLimits) == VK_SUCCESS);
        const std::size_t width = formatLimits.maxExtent.width > properties.limits.maxImageDimension3D
            ? static_cast<std::size_t>(properties.limits.maxImageDimension3D) + 1 : 32;
        vg::mpr::VolumeView rectangular;
        rectangular.sizeX = width;
        rectangular.sizeY = 16;
        rectangular.sizeZ = 3;
        std::vector<std::uint8_t> rectangularSource(rectangular.sizeX * rectangular.sizeY * rectangular.sizeZ, 1);
        rectangular.data = rectangularSource.data();
        rectangular.byteLength = rectangularSource.size();
        rectangular.scalarType = vg::mpr::ScalarType::UInt8;
        CHECK(canvas.setVolume(rectangular));
        const auto rectangularImage = readback(canvas);
        CHECK(pixel(rectangularImage, 0.50, 0.50) >= 230 && pixel(rectangularImage, 0.75, 0.25) == 0);

        std::vector<std::uint8_t> oversized(static_cast<std::size_t>(formatLimits.maxExtent.width) + 1, 1);
        vg::mpr::VolumeView oversizedView;
        oversizedView.data = oversized.data();
        oversizedView.byteLength = oversizedView.sizeX = oversized.size();
        oversizedView.sizeY = oversizedView.sizeZ = 1;
        oversizedView.scalarType = vg::mpr::ScalarType::UInt8;
        const auto rejectionsBefore = sizeRejections.load();
        CHECK(canvas.setVolume(oversizedView));
        expectBackground(readback(canvas), "oversized");
        expectBackground(readback(canvas), "oversized retry");
        CHECK(sizeRejections.load() == rejectionsBefore + 1);
        const auto tooLarge = canvas.volumeSnapshot();
        CHECK(tooLarge.hasVolume() && tooLarge.bytes().size() == oversized.size());

        CHECK(canvas.setVolume(floatView));
        CHECK(pixel(readback(canvas), 0.25, 0.35) >= 230);
        canvas.clearVolume();
        expectBackground(readback(canvas), "cleared");
        CHECK(!canvas.hasVolume() && !canvas.volumeSnapshot().hasVolume());

        CHECK(canvas.setVolume(floatView));
        CHECK(pixel(readback(canvas), 0.25, 0.35) >= 230);
        canvas.destroy();
        QCoreApplication::processEvents();
        showWindow(canvas);
        CHECK(pixel(readback(canvas), 0.25, 0.35) >= 230);
        canvas.resize(288, 216);
        presentFrames(canvas, 12);
        const auto resized = readback(canvas);
        CHECK(resized.width() > resized.height() && pixel(resized, 0.25, 0.35) >= 230);
        canvas.resize(240, 240);
        presentFrames(canvas, 2);

        CHECK(canvas.setVolume(volume));
        CHECK(pixel(readback(canvas), 0.25, 0.25) >= 230);
    }
    QCoreApplication::sendPostedEvents();
    CHECK(retained.hasVolume() && retained.view().axisX.x == 1.0 && retained.view().axisX.y == 0.0);
    CHECK(std::memcmp(retained.bytes().data(), source.data(), sizeof(source)) == 0);
    std::printf("PASS device=%d samples=%d bright=%d near=%d far=%d rotated=%d Float32=%d UInt32=%d Float16=%d UInt16Unorm=%d Qt00067=%d\n",
                deviceIndex, samples, bright, nearBright, farBright, rotatedBright, replacementBright,
                adjacentUInt32Bright, float16Bright, uint16UnormBright, knownPresentErrors.load() - knownBefore);
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    qInstallMessageHandler(messageHandler);
    try {
        QVulkanInstance instance;
        CHECK(instance.supportedLayers().contains("VK_LAYER_KHRONOS_validation"));
        instance.setLayers({"VK_LAYER_KHRONOS_validation"});
        instance.setApiVersion(QVersionNumber(1, 1));
        instance.installDebugOutputFilter(validationFilter);
        CHECK(instance.create());

        QList<VkPhysicalDeviceProperties> devices;
        {
            Volume3DCanvas probe(&instance);
            devices = probe.availablePhysicalDevices();
        }
        CHECK(!devices.empty());
        const auto args = app.arguments();
        CHECK(args.size() <= 2);
        int selected = -1;
        if (args.size() == 2) {
            bool parsed = false;
            selected = args.at(1).toInt(&parsed);
            CHECK(parsed && selected >= 0 && selected < devices.size());
        }
        for (int index = 0; index < devices.size(); ++index) {
            if (selected >= 0 && selected != index)
                continue;
            std::printf("Vulkan device %d: %s\n", index, devices[index].deviceName);
            const auto knownBefore = knownPresentErrors.load();
            {
                QVulkanWindow baseline;
                baseline.setVulkanInstance(&instance);
                configureWindow(baseline, index);
                showWindow(baseline);
                presentFrames(baseline, 40);
                baseline.resize(288, 216);
                presentFrames(baseline, 40);
                baseline.destroy();
            }
            std::printf("Qt-only baseline device=%d Qt00067=%d\n", index, knownPresentErrors.load() - knownBefore);
            testVolume(instance, index, 1);
            testVolume(instance, index, 4);
        }
        instance.destroy();
        std::printf("Validation summary: %d known Qt present errors, %d other warnings/errors\n",
                    knownPresentErrors.load(), unexpectedValidation.load());
        CHECK(knownPresentErrors == 0);
        CHECK(unexpectedValidation == 0);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
