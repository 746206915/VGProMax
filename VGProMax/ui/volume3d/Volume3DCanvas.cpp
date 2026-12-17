#include "Volume3DCanvas.h"
#include "Volume3DCudaInterop.h"
#include "Volume3DCanvasShaders.h"
#include "../reconstruction/ReconstructionRoiLines.h"

#include "../../imaging/ScalarType.h"

#include <QDebug>
#include <QEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QMutexLocker>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSize>
#include <QThread>
#include <QTimer>
#include <QVersionNumber>
#include <QVulkanFunctions>
#include <QWindow>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <malloc.h>
#include <memory>
#include <new>
#include <optional>
#include <utility>

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
#include <windows.h>
#endif

namespace {

namespace roi = vg::reconstruction_roi;
namespace interaction = vg::mpr::interaction;

constexpr double volume3DZoomPerNotch = 1.25;
constexpr double angleUnitsPerNotch = 120.0;
constexpr double touchpadPixelsPerNotch = 80.0;
constexpr double minVolume3DZoom = 1.0;
constexpr double maxVolume3DZoom = 32.0;

double wheelNotches(const QWheelEvent& event) {
    if (!event.pixelDelta().isNull())
        return event.pixelDelta().y() / touchpadPixelsPerNotch;
    return event.angleDelta().y() / angleUnitsPerNotch;
}

QPointF framebufferPoint(QPointF logicalPoint, QSize logicalSize, QSize framebufferSize) {
    if (logicalSize.isEmpty() || framebufferSize.isEmpty()) return {};
    return {logicalPoint.x() * framebufferSize.width() / logicalSize.width(),
            logicalPoint.y() * framebufferSize.height() / logicalSize.height()};
}

std::optional<interaction::Vec2> trackballPoint(QPointF framebufferPosition,
                                                QPointF projectedCenter,
                                                double projectedRadiusPixels) {
    if (!(projectedRadiusPixels > 0.0) || !std::isfinite(projectedRadiusPixels))
        return std::nullopt;
    return interaction::VolumeTrackballPoint(
        {framebufferPosition.x() - projectedCenter.x(), projectedCenter.y() - framebufferPosition.y()},
        {}, projectedRadiusPixels);
}

QPointF projectedVolumeCenter(interaction::Vec2 cameraCenter,
                               interaction::Vec2 projection,
                               QSize framebufferSize) {
    if (framebufferSize.isEmpty() || !(projection.x > 0.0) || !(projection.y > 0.0))
        return {};
    return {0.5 * framebufferSize.width() * (1.0 + cameraCenter.x / projection.x),
            0.5 * framebufferSize.height() * (1.0 - cameraCenter.y / projection.y)};
}

interaction::Vec2 clampCameraPan(interaction::Vec2 requestedPan,
                                 interaction::Vec2 baseCenter,
                                 interaction::Vec2 projection,
                                 interaction::Vec2 projectedHalfSpan) {
    const auto clampAxis = [](double pan, double center, double halfView, double halfVolume) {
        if (!(std::isfinite(pan) && std::isfinite(center) && std::isfinite(halfView) &&
              std::isfinite(halfVolume) && halfView > 0.0 && halfVolume > 0.0))
            return 0.0;
        const double visible = std::min(halfView, halfVolume) * 0.05;
        const double limit = std::max(0.0, halfView + halfVolume - visible);
        return std::clamp(center + pan, -limit, limit) - center;
    };
    return {clampAxis(requestedPan.x, baseCenter.x, projection.x, projectedHalfSpan.x),
            clampAxis(requestedPan.y, baseCenter.y, projection.y, projectedHalfSpan.y)};
}

bool sameDisplayPose(const std::optional<roi::VolumePose>& left,
                     const std::optional<roi::VolumePose>& right) {
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    if (left->centerMm.x != right->centerMm.x || left->centerMm.y != right->centerMm.y ||
        left->centerMm.z != right->centerMm.z || left->halfLengthsMm != right->halfLengthsMm)
        return false;
    for (std::size_t axis = 0; axis < left->axes.size(); ++axis) {
        if (left->axes[axis].x != right->axes[axis].x ||
            left->axes[axis].y != right->axes[axis].y ||
            left->axes[axis].z != right->axes[axis].z)
            return false;
    }
    return true;
}

bool isIdentityRotation(const interaction::detail::Rotation& rotation) noexcept {
    if (!std::isfinite(rotation.w) || !std::isfinite(rotation.vector.x) ||
        !std::isfinite(rotation.vector.y) || !std::isfinite(rotation.vector.z))
        return false;
    const double vectorSquared = interaction::Dot(rotation.vector, rotation.vector);
    return vectorSquared <= 1e-24 && std::abs(std::abs(rotation.w) - 1.0) <= 1e-12;
}

void queueCanvasUpdate(QWindow* window) {
    QMetaObject::invokeMethod(window, [window] {
        if (window->isExposed())
            window->requestUpdate();
    }, Qt::QueuedConnection);
}

constexpr VkFormat kVolumeFormat = VK_FORMAT_R32_SFLOAT;
constexpr VkImageUsageFlags kVolumeUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr VkImageSubresourceRange kVolumeRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

std::uint16_t floatToHalf(float value) noexcept {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::uint32_t exponent = (bits >> 23) & 0xffu;
    const std::uint32_t mantissa = bits & 0x7fffffu;

    if (exponent == 0xffu)
        return static_cast<std::uint16_t>(sign | 0x7c00u | (mantissa ? 0x0200u : 0u));

    const int halfExponent = static_cast<int>(exponent) - 127 + 15;
    if (halfExponent >= 31)
        return static_cast<std::uint16_t>(sign | 0x7c00u);
    if (halfExponent <= 0) {
        if (halfExponent < -10)
            return static_cast<std::uint16_t>(sign);
        const std::uint32_t significand = mantissa | 0x800000u;
        const unsigned shift = static_cast<unsigned>(14 - halfExponent);
        std::uint32_t rounded = significand >> shift;
        const std::uint32_t remainder = significand & ((std::uint32_t{1} << shift) - 1);
        const std::uint32_t halfway = std::uint32_t{1} << (shift - 1);
        if (remainder > halfway || (remainder == halfway && (rounded & 1u)))
            ++rounded;
        return static_cast<std::uint16_t>(sign | rounded);
    }

    std::uint32_t roundedMantissa = mantissa >> 13;
    const std::uint32_t remainder = mantissa & 0x1fffu;
    if (remainder > 0x1000u || (remainder == 0x1000u && (roundedMantissa & 1u))) {
        ++roundedMantissa;
        if (roundedMantissa == 0x400u) {
            const std::uint32_t incrementedExponent = static_cast<std::uint32_t>(halfExponent + 1);
            if (incrementedExponent >= 31)
                return static_cast<std::uint16_t>(sign | 0x7c00u);
            return static_cast<std::uint16_t>(sign | (incrementedExponent << 10));
        }
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(halfExponent) << 10) | roundedMantissa);
}

VkFormat volumeFormatFor(vg::imaging::ScalarType type) noexcept {
    if (type == vg::imaging::ScalarType::Float16) return VK_FORMAT_R16_SFLOAT;
    if (type == vg::imaging::ScalarType::UInt16) return VK_FORMAT_R16_UNORM;
    return VK_FORMAT_R32_SFLOAT;
}

std::size_t volumeFormatBytes(VkFormat format) noexcept {
    return format == VK_FORMAT_R16_SFLOAT || format == VK_FORMAT_R16_UNORM
        ? sizeof(std::uint16_t) : sizeof(float);
}

bool checkVk(VkResult result, const char* operation) {
    if (result == VK_SUCCESS)
        return true;
    qWarning("Volume3DCanvas: %s (VkResult %d).", operation, static_cast<int>(result));
    return false;
}

struct Camera {
    std::array<float, 4> axisX;
    std::array<float, 4> axisY;
    std::array<float, 4> axisZ;
    std::array<float, 4> projection;
    std::array<float, 4> window;
    std::array<float, 4> center;
    std::array<std::uint32_t, 4> volumeInfo;
    std::array<std::uint32_t, 2> volumeAddress;
};
static_assert(sizeof(Camera) == 120 && offsetof(Camera, projection) == 48 && offsetof(Camera, center) == 80 &&
              offsetof(Camera, volumeInfo) == 96 && offsetof(Camera, volumeAddress) == 112);
constexpr VkShaderStageFlags kCameraStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

void applyInteractionRotation(Camera& camera, const interaction::detail::Rotation& rotation) {
    const auto apply = [&rotation](std::array<float, 4>& axis) {
        const auto transformed = rotation.apply(interaction::Vec3{axis[0], axis[1], axis[2]});
        axis[0] = static_cast<float>(transformed.x);
        axis[1] = static_cast<float>(transformed.y);
        axis[2] = static_cast<float>(transformed.z);
    };
    apply(camera.axisX);
    apply(camera.axisY);
    apply(camera.axisZ);
}

struct VolumeFrame {
    Camera camera;
    roi::Vec3 centerMm;
    double unitMm = 0.0;
    interaction::VolumeGrid grid;
};

void setVolumeAddress(Camera& camera, const vg::app::CudaVolumeView& source) noexcept {
    const auto address = source.vulkanDeviceAddress;
    camera.volumeInfo = {source.geometry.sizeXYZ[0], source.geometry.sizeXYZ[1], source.geometry.sizeXYZ[2],
                         source.scalarType == vg::imaging::ScalarType::UInt16 ? 1u : 0u};
    camera.volumeAddress = {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32)};
}

float projectedHalfSpan(const Camera& camera, std::size_t component) {
    return std::abs(camera.axisX[component]) * camera.axisX[3]
         + std::abs(camera.axisY[component]) * camera.axisY[3]
         + std::abs(camera.axisZ[component]) * camera.axisZ[3];
}

bool makeCamera(const vg::mpr::VolumeView& volume, VolumeFrame& frame) {
    const std::array lengths{static_cast<double>(volume.sizeX) * volume.spacingX,
                             static_cast<double>(volume.sizeY) * volume.spacingY,
                             static_cast<double>(volume.sizeZ) * volume.spacingZ};
    const double longest = *std::max_element(lengths.begin(), lengths.end());
    if (!std::isfinite(longest) || *std::min_element(lengths.begin(), lengths.end()) < longest * 2e-6)
        return false;

    const auto axis = [longest](vg::mpr::Vec3d direction, double length) {
        return std::array{static_cast<float>(direction.x), static_cast<float>(direction.y),
                          static_cast<float>(direction.z), static_cast<float>(0.5 * (length / longest))};
    };
    auto& camera = frame.camera;
    camera.axisX = axis(volume.axisX, lengths[0]);
    camera.axisY = axis(volume.axisY, lengths[1]);
    camera.axisZ = axis(volume.axisZ, lengths[2]);
    for (std::size_t component = 0; component < 3; ++component)
        camera.projection[component] = projectedHalfSpan(camera, component);
    camera.projection[3] = 2.0f * camera.projection[2];
    camera.projection[2] += 1e-4f;
    frame.centerMm = {volume.center.x, volume.center.y, volume.center.z};
    frame.unitMm = longest;
    frame.grid = {{volume.center.x, volume.center.y, volume.center.z},
        {static_cast<std::uint32_t>(volume.sizeX), static_cast<std::uint32_t>(volume.sizeY),
         static_cast<std::uint32_t>(volume.sizeZ)},
        {volume.spacingX, volume.spacingY, volume.spacingZ},
        {{{volume.axisX.x, volume.axisX.y, volume.axisX.z},
          {volume.axisY.x, volume.axisY.y, volume.axisY.z},
          {volume.axisZ.x, volume.axisZ.y, volume.axisZ.z}}}};
    return true;
}

bool applyDisplayPose(Camera& camera, const VolumeFrame& frame, const roi::VolumePose& pose) {
    const auto delta = pose.centerMm - frame.centerMm;
    const double centerX = delta.x / frame.unitMm;
    const double centerY = delta.y / frame.unitMm;
    if (!(std::abs(centerX) <= std::numeric_limits<float>::max() &&
          std::abs(centerY) <= std::numeric_limits<float>::max()))
        return false;
    camera.center = {static_cast<float>(centerX), static_cast<float>(centerY), 0.0f, 0.0f};
    const auto orient = [](std::array<float, 4>& axis, roi::Vec3 direction) {
        axis = {static_cast<float>(direction.x), static_cast<float>(direction.y),
                static_cast<float>(direction.z), axis[3]};
    };
    orient(camera.axisX, pose.axes[0]);
    orient(camera.axisY, pose.axes[1]);
    orient(camera.axisZ, pose.axes[2]);
    camera.projection[2] = projectedHalfSpan(camera, 2) + 1e-4f;
    return true;
}

template<class Scalar>
void writeNormalizedVoxels(const void* source, std::size_t count, float* destination) {
    const auto* bytes = static_cast<const std::uint8_t*>(source);
    const auto read = [bytes](std::size_t index) {
        Scalar voxel;
        std::memcpy(&voxel, bytes + index * sizeof(Scalar), sizeof(Scalar));
        return static_cast<double>(voxel);
    };
    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    for (std::size_t index = 0; index < count; ++index) {
        const double value = read(index);
        if (std::isfinite(value)) {
            low = std::min(low, value);
            high = std::max(high, value);
        }
    }

    const double range = high - low;
    for (std::size_t index = 0; index < count; ++index) {
        const double value = read(index);
        if (!std::isfinite(value))
            destination[index] = 0.0f;
        else if (range == 0.0)
            destination[index] = value == 0.0 ? 0.0f : 1.0f;
        else
            destination[index] = static_cast<float>((value - low) / range);
    }
}

void writeTexture(const vg::mpr::VolumeView& volume, std::size_t count, void* destination) {
    if (volume.scalarType == vg::mpr::ScalarType::Float16) {
        const auto* bytes = static_cast<const std::uint8_t*>(volume.data);
        const auto read = [bytes](std::size_t index) {
            std::uint16_t half;
            std::memcpy(&half, bytes + index * sizeof(half), sizeof(half));
            return static_cast<double>(vg::imaging::Float16ToFloat(half));
        };
        double low = std::numeric_limits<double>::infinity();
        double high = -low;
        for (std::size_t index = 0; index < count; ++index) {
            const double value = read(index);
            if (std::isfinite(value)) {
                low = std::min(low, value);
                high = std::max(high, value);
            }
        }
        const double range = high - low;
        auto* halfDestination = static_cast<std::uint16_t*>(destination);
        for (std::size_t index = 0; index < count; ++index) {
            const double value = read(index);
            const float normalized = !std::isfinite(value) ? 0.0f
                : range == 0.0 ? (value == 0.0 ? 0.0f : 1.0f)
                               : static_cast<float>((value - low) / range);
            halfDestination[index] = floatToHalf(normalized);
        }
        return;
    }

    auto* floatDestination = static_cast<float*>(destination);
    switch (volume.scalarType) {
    case vg::mpr::ScalarType::UInt8: return writeNormalizedVoxels<std::uint8_t>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::Int8: return writeNormalizedVoxels<std::int8_t>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::UInt16: return writeNormalizedVoxels<std::uint16_t>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::Int16: return writeNormalizedVoxels<std::int16_t>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::UInt32: return writeNormalizedVoxels<std::uint32_t>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::Int32: return writeNormalizedVoxels<std::int32_t>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::Float32: return writeNormalizedVoxels<float>(volume.data, count, floatDestination);
    case vg::mpr::ScalarType::Float16: return;
    }
}

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
namespace cudaInterop = vg::volume3d::cuda;
using DeviceStatus = Volume3DCanvas::DeviceVolumeStatus;
constexpr auto kExternalMemory = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr auto kExternalSemaphore = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr auto kExternalMemoryExtension = VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME;
constexpr auto kExternalSemaphoreExtension = VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME;
constexpr auto kExternalMemoryHostExtension = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
constexpr auto kBufferDeviceAddressExtension = VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME;
constexpr auto kMemoryBudgetExtension = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;

template<typename Function>
Function instanceProc(QVulkanInstance* instance, const char* name) {
    return reinterpret_cast<Function>(instance->getInstanceProcAddr(name));
}

bool sameAdapter(QVulkanInstance* instance, VkPhysicalDevice physical, const cudaInterop::DeviceId& cuda) {
    const auto query = instanceProc<PFN_vkGetPhysicalDeviceProperties2>(instance, "vkGetPhysicalDeviceProperties2");
    if (!query || !physical)
        return false;
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &id;
    query(physical, &properties);
    return properties.properties.apiVersion >= VK_API_VERSION_1_1 && id.deviceLUIDValid &&
           id.deviceNodeMask == cuda.nodeMask && std::memcmp(id.deviceLUID, cuda.luid.data(), VK_LUID_SIZE) == 0 &&
           std::memcmp(id.deviceUUID, cuda.uuid.data(), VK_UUID_SIZE) == 0;
}

bool cudaGeometry(const vg::app::CudaVolumeView& view, vg::mpr::VolumeView& geometry) {
    const std::size_t scalarBytes = vg::imaging::ScalarTypeSize(view.scalarType);
    if (!view.deviceAddress || !scalarBytes || view.deviceAddress % scalarBytes || !view.context ||
        view.deviceOrdinal < 0 ||
        (view.scalarType != vg::mpr::ScalarType::Float32 && view.scalarType != vg::mpr::ScalarType::Float16 &&
         view.scalarType != vg::mpr::ScalarType::UInt16) ||
        view.byteLength > std::numeric_limits<std::size_t>::max())
        return false;
    const auto vec = [](const std::array<double, 3>& a) { return vg::mpr::Vec3d{a[0], a[1], a[2]}; };
    const auto& g = view.geometry;
    // ValidateVolume only checks dimensions and metadata. Never supply the device
    // address to a Host helper, even one that doesn't currently dereference it.
    const char nonNullTag = 0;
    geometry = {&nonNullTag, static_cast<std::size_t>(view.byteLength), g.sizeXYZ[0], g.sizeXYZ[1], g.sizeXYZ[2],
                view.scalarType, g.spacingMm[0], g.spacingMm[1], g.spacingMm[2], vec(g.centerMm),
                vec(g.axisX), vec(g.axisY), vec(g.axisZ)};
    const bool valid = vg::mpr::ValidateVolume(geometry);
    geometry.data = nullptr;
    return valid && geometry.byteLength == geometry.sizeX * geometry.sizeY * geometry.sizeZ * scalarBytes;
}

struct NtHandle {
    HANDLE value = nullptr;
    ~NtHandle() { if (value) CloseHandle(value); }
};

struct SharedStorage final {
    QVulkanDeviceFunctions* functions = nullptr;
    VkDevice device = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory allocation = VK_NULL_HANDLE;
    VkSemaphore ready = VK_NULL_HANDLE;
    VkSemaphore writable = VK_NULL_HANDLE;
    std::uint64_t address = 0;
    std::uint64_t bytes = 0;
    VkDeviceSize barrierBytes = 0;
    int deviceOrdinal = -1;
    std::uint32_t memoryTypeIndex = 0;
    VkDeviceSize allocationBytes = 0;
    bool systemMemory = false;
    std::atomic_bool readyPending{false};
    void* host = nullptr;
    std::shared_ptr<std::atomic_bool> deviceAlive;
    std::shared_ptr<cudaInterop::BufferMapping> mapping;

    void destroyVulkanResources() noexcept {
        if (functions) {
            if (ready) functions->vkDestroySemaphore(device, ready, nullptr);
            if (writable) functions->vkDestroySemaphore(device, writable, nullptr);
            if (buffer) functions->vkDestroyBuffer(device, buffer, nullptr);
            if (allocation) functions->vkFreeMemory(device, allocation, nullptr);
        }
        ready = VK_NULL_HANDLE;
        writable = VK_NULL_HANDLE;
        buffer = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
        address = 0;
    }

    ~SharedStorage() {
        if (mapping && !mapping->drain()) {
            qCritical("Volume3DCanvas: shared volume CUDA work could not be drained; quarantining its resources.");
            (void)new SharedStorage(std::move(*this));
            return;
        }
        mapping.reset();
        if (deviceAlive && deviceAlive->load(std::memory_order_acquire)) {
            destroyVulkanResources();
        }
        if (host)
            _aligned_free(host);
    }

    SharedStorage() = default;
    SharedStorage(const SharedStorage&) = delete;
    SharedStorage& operator=(const SharedStorage&) = delete;
    SharedStorage(SharedStorage&& other) noexcept
        : functions(std::exchange(other.functions, nullptr)), device(std::exchange(other.device, VK_NULL_HANDLE)),
          buffer(std::exchange(other.buffer, VK_NULL_HANDLE)), allocation(std::exchange(other.allocation, VK_NULL_HANDLE)),
          ready(std::exchange(other.ready, VK_NULL_HANDLE)), writable(std::exchange(other.writable, VK_NULL_HANDLE)),
          address(std::exchange(other.address, 0)), bytes(std::exchange(other.bytes, 0)),
          barrierBytes(std::exchange(other.barrierBytes, 0)),
          deviceOrdinal(std::exchange(other.deviceOrdinal, -1)), memoryTypeIndex(std::exchange(other.memoryTypeIndex, 0)),
          allocationBytes(std::exchange(other.allocationBytes, 0)), systemMemory(std::exchange(other.systemMemory, false)),
          readyPending(other.readyPending.load(std::memory_order_acquire)), host(std::exchange(other.host, nullptr)),
          deviceAlive(std::move(other.deviceAlive)), mapping(std::move(other.mapping)) {}
};

struct VulkanOutputExceptionCleanup final {
    QVulkanDeviceFunctions* functions = nullptr;
    VkDevice device = VK_NULL_HANDLE;
    VkBuffer& buffer;
    VkDeviceMemory& allocation;
    VkSemaphore& ready;
    VkSemaphore& writable;
    const bool& ownershipTransferred;
    int uncaughtExceptions = std::uncaught_exceptions();

    ~VulkanOutputExceptionCleanup() {
        if (std::uncaught_exceptions() <= uncaughtExceptions || ownershipTransferred || !functions)
            return;
        if (ready) functions->vkDestroySemaphore(device, ready, nullptr);
        if (writable) functions->vkDestroySemaphore(device, writable, nullptr);
        if (buffer) functions->vkDestroyBuffer(device, buffer, nullptr);
        if (allocation) functions->vkFreeMemory(device, allocation, nullptr);
    }
};

template<typename Handle, typename Create>
bool createInteropObject(Handle& out, const char* operation, Create create) {
    Handle value{};
    if (!checkVk(create(&value), operation))
        return false;
    out = value;
    return true;
}

class VulkanUpload {
public:
    VulkanUpload(Volume3DCanvas& window, QVulkanDeviceFunctions* f)
        : window_(window), f_(f), device_(window.device()) {}

    ~VulkanUpload() {
        Q_ASSERT(!pending_);
        if (pool_) f_->vkDestroyCommandPool(device_, pool_, nullptr);
        if (fence_) f_->vkDestroyFence(device_, fence_, nullptr);
        if (ready_) f_->vkDestroySemaphore(device_, ready_, nullptr);
        if (released_) f_->vkDestroySemaphore(device_, released_, nullptr);
    }

    bool create() {
        VkExportSemaphoreCreateInfo external{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        external.handleTypes = kExternalSemaphore;
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        sem.pNext = &external;
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = window_.graphicsQueueFamilyIndex();
        const auto createSemaphore = [&](VkSemaphore* s) { return f_->vkCreateSemaphore(device_, &sem, nullptr, s); };
        if (!createInteropObject(released_, "create external release semaphore", createSemaphore) ||
            !createInteropObject(ready_, "create external ready semaphore", createSemaphore) ||
            !createInteropObject(fence_, "create interop fence", [&](VkFence* out) {
                return f_->vkCreateFence(device_, &fence, nullptr, out);
            }) || !createInteropObject(pool_, "create interop command pool", [&](VkCommandPool* out) {
                return f_->vkCreateCommandPool(device_, &pool, nullptr, out);
            }))
            return false;
        VkCommandBufferAllocateInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cmd.commandPool = pool_;
        cmd.commandBufferCount = 1;
        return checkVk(f_->vkAllocateCommandBuffers(device_, &cmd, &cmd_), "allocate interop command buffer");
    }

    bool exportSemaphores(PFN_vkGetSemaphoreWin32HandleKHR get, NtHandle& released, NtHandle& ready) const {
        VkSemaphoreGetWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        info.handleType = kExternalSemaphore;
        const auto exportHandle = [&](HANDLE* out) { return get(device_, &info, out); };
        info.semaphore = released_;
        if (!createInteropObject(released.value, "export Vulkan release semaphore", exportHandle))
            return false;
        info.semaphore = ready_;
        return createInteropObject(ready.value, "export CUDA ready semaphore", exportHandle);
    }

    bool submit(VkImage image, bool release) {
        if (!release &&
            (!checkVk(f_->vkResetFences(device_, 1, &fence_), "reset interop fence") ||
             !checkVk(f_->vkResetCommandBuffer(cmd_, 0), "reset interop command buffer")))
            return false;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (!checkVk(f_->vkBeginCommandBuffer(cmd_, &begin), "begin interop command buffer"))
            return false;
        const auto family = window_.graphicsQueueFamilyIndex();
        if (release) {
            barrier(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
                    VK_QUEUE_FAMILY_IGNORED, 0, 0);
            barrier(image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, family, VK_QUEUE_FAMILY_EXTERNAL, 0, 0);
        } else {
            barrier(image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, family, 0,
                    VK_ACCESS_SHADER_READ_BIT);
            barrier(image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                    VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
        }
        if (!checkVk(f_->vkEndCommandBuffer(cmd_), "end interop command buffer"))
            return false;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        if (release) {
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &released_;
        } else {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &ready_;
            submit.pWaitDstStageMask = &all;
        }
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd_;
        const VkResult submitted = f_->vkQueueSubmit(window_.graphicsQueue(), 1, &submit, fence_);
        if (!checkVk(submitted, "submit CUDA image ownership transfer")) {
            deviceLost_ = submitted == VK_ERROR_DEVICE_LOST;
            return false;
        }
        pending_ = true;
        const VkResult waited = f_->vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
        deviceLost_ = waited == VK_ERROR_DEVICE_LOST;
        pending_ = waited != VK_SUCCESS && !deviceLost_;
        return checkVk(waited, "join CUDA image ownership transfer");
    }

    void confirmIdle() noexcept { pending_ = false; }
    bool pending() const noexcept { return pending_; }
    bool deviceLost() const noexcept { return deviceLost_; }

    bool waitForTeardown() {
        if (!pending_)
            return true;
        // Qt has also tried to idle the device, but its release hook doesn't
        // expose that VkResult. Do not infer that an uncertain submit is done.
        const VkResult waited = f_->vkQueueWaitIdle(window_.graphicsQueue());
        deviceLost_ = waited == VK_ERROR_DEVICE_LOST;
        pending_ = waited != VK_SUCCESS && !deviceLost_;
        return !pending_;
    }

private:
    void barrier(VkImage image, VkImageLayout from, VkImageLayout to, std::uint32_t src, std::uint32_t dst,
                 VkAccessFlags srcAccess, VkAccessFlags dstAccess) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image = image;
        b.subresourceRange = kVolumeRange;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = src;
        b.dstQueueFamilyIndex = dst;
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = dstAccess;
        f_->vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    Volume3DCanvas& window_;
    QVulkanDeviceFunctions* f_;
    VkDevice device_;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkSemaphore released_ = VK_NULL_HANDLE;
    VkSemaphore ready_ = VK_NULL_HANDLE;
    bool pending_ = false;
    bool deviceLost_ = false;
};
#endif

} // namespace

class Volume3DCanvasRenderer final : public QVulkanWindowRenderer {
public:
    friend class Volume3DCanvas;
    Volume3DCanvasRenderer(Volume3DCanvas& window, const QColor& background)
        : window_(window), clearColor_{{background.redF(), background.greenF(),
                                       background.blueF(), 1.0f}} {}

    void initResources() override;
    void initSwapChainResources() override;
    void releaseSwapChainResources() override;
    void releaseResources() override;
    void logicalDeviceLost() override { deviceLost_ = true; }

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    DeviceStatus installDeviceVolume(const Volume3DCanvas::DeviceState& state, std::uint64_t revision,
                                     std::stop_token stop);
#endif

    bool retireVolume() {
        // An idle wait does not cover unsubmitted commands in startNextFrame().
        if (volumeBusy_)
            return false;
        const QScopedValueRollback volumeGuard(volumeBusy_, true);
        if (!releaseVolumeAfterIdle())
            return false;
        attemptedRevision_.reset();
        return true;
    }

    void startNextFrame() override {
        // A nested callback while retiring may only draw the background.
        const bool useVolume = !volumeBusy_;
        const QScopedValueRollback volumeGuard(volumeBusy_, true);
        const VkCommandBuffer commandBuffer = window_.currentCommandBuffer();
        const VkRenderPass renderPass = window_.defaultRenderPass();
        const VkFramebuffer framebuffer = window_.currentFramebuffer();
        const QSize size = window_.swapChainImageSize();
        if (!functions_ || commandBuffer == VK_NULL_HANDLE || renderPass == VK_NULL_HANDLE ||
            framebuffer == VK_NULL_HANDLE || size.isEmpty()) {
            window_.frameReady();
            return;
        }

        // Qt waits on the frame slot before calling startNextFrame().
        if (useVolume && stagingFrame_ == window_.currentFrame())
            destroyStaging();
        if (useVolume && pipeline_)
            syncVolume(commandBuffer);

        const auto interactionState = window_.interactionState();
        const int frameIndex = std::clamp(window_.currentFrame(), 0,
                                          QVulkanWindow::MAX_CONCURRENT_FRAME_COUNT - 1);
        const std::size_t qualityIndex = interactionState.renderScale >= 0.75f ? 0u
            : interactionState.renderScale >= 0.375f ? 1u : 2u;
        auto& target = offscreenTargets_[static_cast<std::size_t>(frameIndex)][qualityIndex];
        const bool hasTarget = target.framebuffer && target.descriptorSet && offscreenRenderPass_ &&
                               compositePipeline_ && pipeline_;

        if (hasTarget) {
            lastCameraValid_ = false;
            VkClearValue volumeClear{};
            volumeClear.color = clearColor_;
            VkRenderPassBeginInfo volumePass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            volumePass.renderPass = offscreenRenderPass_;
            volumePass.framebuffer = target.framebuffer;
            volumePass.renderArea.extent = {static_cast<std::uint32_t>(target.extent.width()),
                                            static_cast<std::uint32_t>(target.extent.height())};
            volumePass.clearValueCount = 1;
            volumePass.pClearValues = &volumeClear;
            functions_->vkCmdBeginRenderPass(commandBuffer, &volumePass, VK_SUBPASS_CONTENTS_INLINE);
            if (useVolume && textureReady_ && !deviceLost_)
                drawVolume(commandBuffer, volumePass.renderArea);
            functions_->vkCmdEndRenderPass(commandBuffer);
        }

        VkClearValue clearValues[3]{};
        clearValues[0].color = clearColor_;
        clearValues[1].depthStencil = {1.0f, 0};
        clearValues[2].color = clearColor_;
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = renderPass;
        pass.framebuffer = framebuffer;
        pass.renderArea.extent = {static_cast<std::uint32_t>(size.width()),
                                  static_cast<std::uint32_t>(size.height())};
        pass.clearValueCount = window_.sampleCountFlagBits() > VK_SAMPLE_COUNT_1_BIT ? 3u : 2u;
        pass.pClearValues = clearValues;
        functions_->vkCmdBeginRenderPass(commandBuffer, &pass, VK_SUBPASS_CONTENTS_INLINE);
        if (hasTarget) {
            VkViewport viewport{0.0f, 0.0f, static_cast<float>(size.width()),
                                static_cast<float>(size.height()), 0.0f, 1.0f};
            const VkRect2D fullArea{{0, 0}, {static_cast<std::uint32_t>(size.width()),
                                              static_cast<std::uint32_t>(size.height())}};
            functions_->vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
            functions_->vkCmdSetScissor(commandBuffer, 0, 1, &fullArea);
            functions_->vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipeline_);
            functions_->vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                compositePipelineLayout_, 0, 1, &target.descriptorSet, 0, nullptr);
            functions_->vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        }
        if (hasTarget && useVolume && pipeline_ && textureReady_ && !deviceLost_ && lastCameraValid_) {
            const auto display = window_.displayState(attemptedRevision_);
            if (display.showReconstructionRoi)
                drawRoi(commandBuffer, lastCamera_, display.roiPose, static_cast<float>(size.width()),
                        static_cast<float>(size.height()));
        }
        functions_->vkCmdEndRenderPass(commandBuffer);
        window_.frameReady();
    }

private:
    static constexpr std::size_t kRenderScaleCount = 3;
    struct OffscreenTarget {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        QSize extent;
    };
    enum class BarrierResult { Failed, Complete, Uncertain };
    bool createBindings();
    bool createOffscreenRenderPass();
    bool createOffscreenTargets(const QSize& swapchainSize);
    bool createCompositePipeline();
    void destroyOffscreenTargets();
    vg::app::SharedVolumeOutput createSharedOutput(std::uint64_t byteLength);
    bool installSharedVolume(const Volume3DCanvas::DeviceState& state, std::uint64_t revision, std::stop_token stop);
    BarrierResult submitBufferBarrier(VkBuffer buffer, VkDeviceSize byteLength, std::uint32_t sourceFamily,
                            std::uint32_t destinationFamily, VkSemaphore waitSemaphore,
                            VkSemaphore signalSemaphore, VkAccessFlags sourceAccess,
                            VkAccessFlags destinationAccess, bool hostMemory = false);
    bool allocateVolumeDescriptor();
    VkDeviceAddress getBufferDeviceAddress(VkBuffer buffer) const;
    VkShaderModule createShader(const std::uint32_t* code, std::size_t bytes);
    bool allocateMemory(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags required,
                        VkMemoryPropertyFlags preferred, VkDeviceMemory& memory,
                        VkMemoryPropertyFlags* actualFlags = nullptr, const void* next = nullptr);
    bool createImage(const VkExtent3D& extent);
    bool createVolumeView();
    void updateVolumeDescriptor();
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    DeviceStatus loadDeviceTexture(const Volume3DCanvas::DeviceState& state, std::stop_token stop);
    bool finishInteropTransfer();
#endif
    bool prepareStaging(const vg::mpr::VolumeView& volume, std::size_t count);
    bool prepareRawStaging(const void* source, VkDeviceSize sourceBytes, VkDeviceSize bufferBytes);
    void recordUpload(VkCommandBuffer commandBuffer, const VkExtent3D& extent);
    void syncVolume(VkCommandBuffer commandBuffer);
    void drawVolume(VkCommandBuffer commandBuffer, const VkRect2D& area);
    void drawRoi(VkCommandBuffer commandBuffer, const Camera& camera,
                 const std::optional<roi::VolumePose>& pose, float width, float height);
    bool releaseVolumeAfterIdle();
    void destroyStaging();
    void destroyTexture();
    void destroySharedBuffer();
    bool createRenderBuffer(VkDeviceSize byteLength);

    Volume3DCanvas& window_;
    const VkClearColorValue clearColor_;
    VkDevice device_ = VK_NULL_HANDLE;
    QVulkanDeviceFunctions* functions_ = nullptr;
    VkPhysicalDeviceMemoryProperties memoryProperties_{};
    VkDescriptorSetLayout descriptorLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkRenderPass offscreenRenderPass_ = VK_NULL_HANDLE;
    VkPipeline compositePipeline_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout compositeDescriptorLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool compositeDescriptorPool_ = VK_NULL_HANDLE;
    VkPipelineLayout compositePipelineLayout_ = VK_NULL_HANDLE;
    VkSampler compositeSampler_ = VK_NULL_HANDLE;
    std::array<std::array<OffscreenTarget, kRenderScaleCount>, QVulkanWindow::MAX_CONCURRENT_FRAME_COUNT>
        offscreenTargets_{};
    bool lastCameraValid_ = false;
    Camera lastCamera_{};
    roi::Lines roiLines_;
    VkImage texture_ = VK_NULL_HANDLE;
    VkDeviceMemory textureMemory_ = VK_NULL_HANDLE;
    VkImageView textureView_ = VK_NULL_HANDLE;
    VkBuffer sharedBuffer_ = VK_NULL_HANDLE;
    VkDeviceAddress sharedAddress_ = 0;
    VkDeviceSize sharedBytes_ = 0;
    vg::app::CudaVolume sharedSource_;
    std::shared_ptr<SharedStorage> sharedStorage_;
    bool sharedSystemMemory_ = false;
    bool sharedNeedsReadyWait_ = false;
    VkSemaphore sharedReadySemaphore_ = VK_NULL_HANDLE;
    VkBuffer renderBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory renderMemory_ = VK_NULL_HANDLE;
    VkDeviceAddress renderAddress_ = 0;
    VkDeviceSize renderBytes_ = 0;
    VkMemoryPropertyFlags renderMemoryFlags_ = 0;
    VkBuffer stagingBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE;
    int stagingFrame_ = -1;
    VolumeFrame volumeFrame_{};
    std::optional<std::uint64_t> attemptedRevision_;
    bool textureReady_ = false;
    bool volumeBusy_ = false;
    bool deviceLost_ = false;
    std::shared_ptr<std::atomic_bool> deviceAlive_ = std::make_shared<std::atomic_bool>(true);
    VkFormat volumeFormat_ = VK_FORMAT_UNDEFINED;
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    std::unique_ptr<VulkanUpload> interopUpload_;
    std::unique_ptr<cudaInterop::Transfer> cudaTransfer_;
    bool interopQuarantined_ = false;
#endif
};

void Volume3DCanvasRenderer::initResources() {
    deviceLost_ = false;
    deviceAlive_ = std::make_shared<std::atomic_bool>(true);
    device_ = window_.device();
    QVulkanInstance* instance = window_.vulkanInstance();
    functions_ = instance->deviceFunctions(device_);
    if (!functions_)
        return;
    instance->functions()->vkGetPhysicalDeviceMemoryProperties(window_.physicalDevice(), &memoryProperties_);
    createBindings();
}

bool Volume3DCanvasRenderer::createBindings() {
    VkDescriptorSetLayoutCreateInfo descriptorInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPushConstantRange cameraRange{kCameraStages, 0, sizeof(Camera)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &cameraRange;
    if (!checkVk(functions_->vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_),
                 "create volume pipeline layout")) {
        pipelineLayout_ = VK_NULL_HANDLE;
        return false;
    }

    VkDescriptorSetLayoutBinding samplerBinding{};
    samplerBinding.binding = 0;
    samplerBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    samplerBinding.descriptorCount = 1;
    samplerBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo compositeDescriptorInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    compositeDescriptorInfo.bindingCount = 1;
    compositeDescriptorInfo.pBindings = &samplerBinding;
    if (!checkVk(functions_->vkCreateDescriptorSetLayout(device_, &compositeDescriptorInfo, nullptr,
                                                          &compositeDescriptorLayout_),
                 "create volume composite descriptor layout"))
        return false;

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        static_cast<std::uint32_t>(QVulkanWindow::MAX_CONCURRENT_FRAME_COUNT * kRenderScaleCount)};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = poolSize.descriptorCount;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (!checkVk(functions_->vkCreateDescriptorPool(device_, &poolInfo, nullptr, &compositeDescriptorPool_),
                 "create volume composite descriptor pool"))
        return false;

    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxLod = 0.0f;
    if (!checkVk(functions_->vkCreateSampler(device_, &samplerInfo, nullptr, &compositeSampler_),
                 "create volume composite sampler"))
        return false;

    VkPipelineLayoutCreateInfo compositeLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    compositeLayoutInfo.setLayoutCount = 1;
    compositeLayoutInfo.pSetLayouts = &compositeDescriptorLayout_;
    if (!checkVk(functions_->vkCreatePipelineLayout(device_, &compositeLayoutInfo, nullptr,
                                                     &compositePipelineLayout_),
                 "create volume composite pipeline layout"))
        return false;
    return true;
}

bool Volume3DCanvasRenderer::createRenderBuffer(VkDeviceSize byteLength) {
    if (renderBuffer_)
        return renderBytes_ == byteLength;
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = byteLength;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!checkVk(functions_->vkCreateBuffer(device_, &bufferInfo, nullptr, &renderBuffer_),
                 "create 3D rendering buffer"))
        return false;
    VkMemoryRequirements requirements{};
    functions_->vkGetBufferMemoryRequirements(device_, renderBuffer_, &requirements);
    VkMemoryAllocateFlagsInfo addressFlags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    addressFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    if (!allocateMemory(requirements, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                        renderMemory_, &renderMemoryFlags_, &addressFlags))
        return false;
    if (!checkVk(functions_->vkBindBufferMemory(device_, renderBuffer_, renderMemory_, 0),
                 "bind 3D rendering buffer"))
        return false;
    renderAddress_ = getBufferDeviceAddress(renderBuffer_);
    if (!renderAddress_) return false;
    renderBytes_ = byteLength;
    return true;
}

bool Volume3DCanvasRenderer::prepareRawStaging(const void* source, VkDeviceSize sourceBytes,
                                               VkDeviceSize bufferBytes) {
    if (!source || !sourceBytes || bufferBytes < sourceBytes)
        return false;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bufferBytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (!checkVk(functions_->vkCreateBuffer(device_, &info, nullptr, &stagingBuffer_),
                 "create 3D volume upload buffer")) {
        stagingBuffer_ = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements{};
    functions_->vkGetBufferMemoryRequirements(device_, stagingBuffer_, &requirements);
    VkMemoryPropertyFlags flags = 0;
    if (!allocateMemory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        stagingMemory_, &flags) ||
        !checkVk(functions_->vkBindBufferMemory(device_, stagingBuffer_, stagingMemory_, 0),
                 "bind 3D volume upload buffer"))
        return false;

    void* mapped = nullptr;
    if (!checkVk(functions_->vkMapMemory(device_, stagingMemory_, 0, VK_WHOLE_SIZE, 0, &mapped),
                 "map 3D volume upload buffer"))
        return false;
    std::memcpy(mapped, source, static_cast<std::size_t>(sourceBytes));
    if (bufferBytes > sourceBytes)
        std::memset(static_cast<std::uint8_t*>(mapped) + sourceBytes, 0,
                    static_cast<std::size_t>(bufferBytes - sourceBytes));
    bool flushed = true;
    if (!(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = stagingMemory_;
        range.size = VK_WHOLE_SIZE;
        flushed = checkVk(functions_->vkFlushMappedMemoryRanges(device_, 1, &range),
                           "flush 3D volume upload buffer");
    }
    functions_->vkUnmapMemory(device_, stagingMemory_);
    return flushed;
}

VkDeviceAddress Volume3DCanvasRenderer::getBufferDeviceAddress(VkBuffer buffer) const {
    if (!buffer || !device_ || !window_.vulkanInstance())
        return 0;
    const auto getAddress = reinterpret_cast<PFN_vkGetBufferDeviceAddressKHR>(
        window_.vulkanInstance()->functions()->vkGetDeviceProcAddr(device_, "vkGetBufferDeviceAddressKHR"));
    if (!getAddress)
        return 0;
    VkBufferDeviceAddressInfo addressInfo{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    addressInfo.buffer = buffer;
    return getAddress(device_, &addressInfo);
}

bool Volume3DCanvasRenderer::allocateVolumeDescriptor() {
    return true;
}

Volume3DCanvasRenderer::BarrierResult Volume3DCanvasRenderer::submitBufferBarrier(VkBuffer buffer, VkDeviceSize byteLength,
        std::uint32_t sourceFamily, std::uint32_t destinationFamily, VkSemaphore waitSemaphore,
        VkSemaphore signalSemaphore, VkAccessFlags sourceAccess, VkAccessFlags destinationAccess,
        bool hostMemory) {
    if (!buffer || !functions_) return BarrierResult::Failed;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = window_.graphicsQueueFamilyIndex();
    if (!checkVk(functions_->vkCreateCommandPool(device_, &poolInfo, nullptr, &pool), "create shared volume barrier pool"))
        return BarrierResult::Failed;
    VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = pool;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = 1;
    bool success = checkVk(functions_->vkAllocateCommandBuffers(device_, &allocation, &command), "allocate shared volume barrier command");
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (success) success = checkVk(functions_->vkCreateFence(device_, &fenceInfo, nullptr, &fence), "create shared volume barrier fence");
    bool submitAttempted = false;
    if (success) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        success = checkVk(functions_->vkBeginCommandBuffer(command, &begin), "begin shared volume barrier command");
    }
    if (success) {
        VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        barrier.srcAccessMask = sourceAccess;
        barrier.dstAccessMask = destinationAccess;
        barrier.srcQueueFamilyIndex = hostMemory ? VK_QUEUE_FAMILY_IGNORED : sourceFamily;
        barrier.dstQueueFamilyIndex = hostMemory ? VK_QUEUE_FAMILY_IGNORED : destinationFamily;
        barrier.buffer = buffer;
        barrier.offset = 0;
        barrier.size = byteLength;
        const auto sourceStage = hostMemory ? (sourceAccess & VK_ACCESS_HOST_WRITE_BIT
            ? VK_PIPELINE_STAGE_HOST_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
            : sourceFamily == VK_QUEUE_FAMILY_EXTERNAL ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                                       : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        const auto destinationStage = (destinationFamily == VK_QUEUE_FAMILY_EXTERNAL ||
                                       (hostMemory && (destinationAccess & VK_ACCESS_MEMORY_WRITE_BIT)))
            ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        functions_->vkCmdPipelineBarrier(command, sourceStage, destinationStage,
            0, 0, nullptr, 1, &barrier, 0, nullptr);
        success = checkVk(functions_->vkEndCommandBuffer(command), "end shared volume barrier command");
    }
    if (success) {
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (waitSemaphore) {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &waitSemaphore;
            submit.pWaitDstStageMask = &stage;
        }
        if (signalSemaphore) {
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &signalSemaphore;
        }
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        submitAttempted = true;
        const VkResult submitResult = functions_->vkQueueSubmit(window_.graphicsQueue(), 1, &submit, fence);
        success = checkVk(submitResult, "submit shared volume barrier");
    }
    bool uncertain = false;
    if (success) {
        const VkResult waitResult = functions_->vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX);
        success = checkVk(waitResult, "join shared volume barrier");
        if (!success) {
            const VkResult idleResult = functions_->vkQueueWaitIdle(window_.graphicsQueue());
            if (idleResult == VK_SUCCESS)
                success = true;
            else
                uncertain = true;
        }
    } else if (submitAttempted && functions_->vkQueueWaitIdle(window_.graphicsQueue()) != VK_SUCCESS) {
        uncertain = true;
    }
    if (uncertain) {
        qCritical("Volume3DCanvas: shared volume barrier completion is uncertain; quarantining its command resources.");
        (void)new VkCommandPool(pool);
        (void)new VkFence(fence);
        return BarrierResult::Uncertain;
    }
    if (fence) functions_->vkDestroyFence(device_, fence, nullptr);
    functions_->vkDestroyCommandPool(device_, pool, nullptr);
    return success ? BarrierResult::Complete : BarrierResult::Failed;
}

bool Volume3DCanvasRenderer::installSharedVolume(const Volume3DCanvas::DeviceState& state,
        std::uint64_t revision, std::stop_token stop) {
    const auto* source = state.source.view();
    vg::mpr::VolumeView geometry;
    VolumeFrame frame{};
    if (!source || !source->sharedStorage ||
        source->vulkanReadySemaphore == 0 || !cudaGeometry(*source, geometry) || !makeCamera(geometry, frame))
        return false;
    cudaInterop::DeviceId id;
    if (!cudaInterop::deviceId(source->deviceOrdinal, id) ||
        !sameAdapter(window_.vulkanInstance(), window_.physicalDevice(), id))
        return false;
    auto storage = std::static_pointer_cast<SharedStorage>(source->sharedStorage);
    if (!storage || !storage->deviceAlive || !storage->deviceAlive->load(std::memory_order_acquire) ||
        storage->device != device_ || storage->buffer == VK_NULL_HANDLE || storage->address != source->vulkanDeviceAddress ||
        storage->bytes != source->byteLength || storage->deviceOrdinal != source->deviceOrdinal)
        return false;
    if (stop.stop_requested()) return false;
    const bool waitForCuda = storage->readyPending.exchange(false, std::memory_order_acq_rel);
    const VkSemaphore waitSemaphore = waitForCuda ? storage->ready : VK_NULL_HANDLE;
    const bool systemMemory = source->systemMemory;
    if (systemMemory) {
        const auto result = submitBufferBarrier(storage->buffer, storage->barrierBytes, VK_QUEUE_FAMILY_IGNORED,
                                 VK_QUEUE_FAMILY_IGNORED, waitSemaphore, VK_NULL_HANDLE,
                                 VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, true);
        if (result != BarrierResult::Complete) {
            if (result == BarrierResult::Uncertain) {
                deviceLost_ = true;
                interopQuarantined_ = true;
                (void)new std::shared_ptr<SharedStorage>(storage);
            } else {
                storage->readyPending.store(true, std::memory_order_release);
            }
            return false;
        }
    } else {
        const auto result = submitBufferBarrier(storage->buffer, storage->barrierBytes, VK_QUEUE_FAMILY_EXTERNAL,
                                    window_.graphicsQueueFamilyIndex(), waitSemaphore, VK_NULL_HANDLE, 0,
                                    VK_ACCESS_SHADER_READ_BIT);
        if (result != BarrierResult::Complete) {
            if (result == BarrierResult::Uncertain) {
                deviceLost_ = true;
                interopQuarantined_ = true;
                (void)new std::shared_ptr<SharedStorage>(storage);
            } else {
                storage->readyPending.store(true, std::memory_order_release);
            }
            return false;
        }
    }
    frame.camera.window = source->scalarType == vg::imaging::ScalarType::UInt16
        ? std::array<float, 4>{0.0f, 1.0f, 0.0f, 0.0f}
        : std::array<float, 4>{state.displayLow, state.displayHigh - state.displayLow, 1.0f, 0.0f};
    setVolumeAddress(frame.camera, *source);
    sharedBuffer_ = storage->buffer;
    sharedStorage_ = storage;
    sharedReadySemaphore_ = storage->ready;
    sharedAddress_ = storage->address;
    sharedBytes_ = storage->barrierBytes;
    sharedSource_ = state.source;
    sharedSystemMemory_ = systemMemory;
    sharedNeedsReadyWait_ = false;
    storage->readyPending.store(false, std::memory_order_release);
    volumeFrame_ = frame;
    attemptedRevision_ = revision;
    textureReady_ = true;
    return true;
}

vg::app::SharedVolumeOutput Volume3DCanvasRenderer::createSharedOutput(std::uint64_t byteLength) {
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (!functions_ || !device_ || byteLength == 0 || sharedBuffer_ || texture_ || sharedSource_)
        return {};
    if (byteLength > std::numeric_limits<VkDeviceSize>::max() - 3)
        return {};
    const VkDeviceSize bufferBytes = (static_cast<VkDeviceSize>(byteLength) + 3) & ~VkDeviceSize{3};
    const auto instance = window_.vulkanInstance();
    const auto physical = window_.physicalDevice();
    const auto deviceProc = [this, instance](const char* name) {
        return instance->functions()->vkGetDeviceProcAddr(device_, name);
    };
    const auto exportMemory = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(deviceProc("vkGetMemoryWin32HandleKHR"));
    const auto exportSemaphore = reinterpret_cast<PFN_vkGetSemaphoreWin32HandleKHR>(deviceProc("vkGetSemaphoreWin32HandleKHR"));
    const auto getExternalBufferProperties = instanceProc<PFN_vkGetPhysicalDeviceExternalBufferProperties>(
        instance, "vkGetPhysicalDeviceExternalBufferProperties");
    const auto getSemaphoreProperties = instanceProc<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
        instance, "vkGetPhysicalDeviceExternalSemaphoreProperties");
    if (!exportMemory || !exportSemaphore || !getExternalBufferProperties || !getSemaphoreProperties)
        return {};
    VkPhysicalDeviceExternalBufferInfo externalInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    externalInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    externalInfo.handleType = kExternalMemory;
    VkExternalBufferProperties externalProperties{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    getExternalBufferProperties(physical, &externalInfo, &externalProperties);
    if (!(externalProperties.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ||
        !(externalProperties.externalMemoryProperties.compatibleHandleTypes & kExternalMemory))
        return {};

    VkPhysicalDeviceExternalSemaphoreInfo semaphoreInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    semaphoreInfo.handleType = kExternalSemaphore;
    VkExternalSemaphoreProperties semaphoreProperties{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    getSemaphoreProperties(physical, &semaphoreInfo, &semaphoreProperties);
    if (!(semaphoreProperties.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT) ||
        !(semaphoreProperties.compatibleHandleTypes & kExternalSemaphore))
        return {};

    const auto findDeviceMemoryType = [&](const VkMemoryRequirements& requirements) {
        if (window_.memoryBudgetEnabled_) {
            const auto queryBudget = instanceProc<PFN_vkGetPhysicalDeviceMemoryProperties2>(
                instance, "vkGetPhysicalDeviceMemoryProperties2");
            if (!queryBudget) return memoryProperties_.memoryTypeCount;
            VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
            properties.pNext = &budget;
            queryBudget(physical, &properties);
            for (std::uint32_t index = 0; index < properties.memoryProperties.memoryTypeCount; ++index) {
                if (!(requirements.memoryTypeBits & (1u << index)) ||
                    !(properties.memoryProperties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                    continue;
                const auto heapIndex = properties.memoryProperties.memoryTypes[index].heapIndex;
                if (budget.heapBudget[heapIndex] > budget.heapUsage[heapIndex] &&
                    requirements.size <= budget.heapBudget[heapIndex] - budget.heapUsage[heapIndex])
                    return index;
            }
            return properties.memoryProperties.memoryTypeCount;
        }
        for (std::uint32_t index = 0; index < memoryProperties_.memoryTypeCount; ++index)
            if ((requirements.memoryTypeBits & (1u << index)) &&
                (memoryProperties_.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                return index;
        return memoryProperties_.memoryTypeCount;
    };

    auto fillOutput = [&](const std::shared_ptr<SharedStorage>& storage, const HANDLE writableHandle,
                          const HANDLE readyHandle) {
        vg::app::SharedVolumeOutput output;
        output.devicePointer = storage->mapping->devicePointer();
        output.hostPointer = storage->host;
        output.vulkanDeviceAddress = storage->address;
        output.vulkanReadySemaphore = reinterpret_cast<std::uintptr_t>(storage->ready);
        output.byteLength = storage->bytes;
        output.deviceOrdinal = storage->deviceOrdinal;
        output.context = storage->mapping->context();
        output.cudaReleaseSemaphoreHandle = writableHandle;
        output.cudaReadySemaphoreHandle = readyHandle;
        output.systemMemory = storage->systemMemory;
        output.waitWritable = [mapping = storage->mapping] { return mapping && mapping->waitWritable(); };
        output.signalReady = [storage] {
            if (!storage->mapping || !storage->mapping->signalReady()) return false;
            storage->readyPending.store(true, std::memory_order_release);
            return true;
        };
        output.owner = storage;
        return output;
    };

    bool deviceResourcesOwned = false;
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory allocation = VK_NULL_HANDLE;
        VkSemaphore ready = VK_NULL_HANDLE;
        VkSemaphore writable = VK_NULL_HANDLE;
        VulkanOutputExceptionCleanup exceptionCleanup{
            functions_, device_, buffer, allocation, ready, writable, deviceResourcesOwned};
        VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        external.handleTypes = kExternalMemory;
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.pNext = &external;
        bufferInfo.size = bufferBytes;
        bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        if (functions_->vkCreateBuffer(device_, &bufferInfo, nullptr, &buffer) == VK_SUCCESS) {
            VkMemoryRequirements requirements{};
            functions_->vkGetBufferMemoryRequirements(device_, buffer, &requirements);
            const std::uint32_t typeIndex = findDeviceMemoryType(requirements);
            if (typeIndex != memoryProperties_.memoryTypeCount) {
                VkExportMemoryAllocateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
                exportInfo.handleTypes = kExternalMemory;
                VkMemoryDedicatedAllocateInfo dedicatedInfo{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
                dedicatedInfo.buffer = buffer;
                dedicatedInfo.pNext = &exportInfo;
                VkMemoryAllocateFlagsInfo addressFlags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
                addressFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
                addressFlags.pNext = &dedicatedInfo;
                VkMemoryAllocateInfo allocationInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                allocationInfo.pNext = &addressFlags;
                allocationInfo.allocationSize = requirements.size;
                allocationInfo.memoryTypeIndex = typeIndex;
                const bool allocationReady =
                    functions_->vkAllocateMemory(device_, &allocationInfo, nullptr, &allocation) == VK_SUCCESS &&
                    functions_->vkBindBufferMemory(device_, buffer, allocation, 0) == VK_SUCCESS;
                if (allocationReady) {
                    const VkDeviceAddress address = getBufferDeviceAddress(buffer);
                    VkExportSemaphoreCreateInfo externalSemaphore{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
                    externalSemaphore.handleTypes = kExternalSemaphore;
                    VkSemaphoreCreateInfo semaphoreInfoCreate{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                    semaphoreInfoCreate.pNext = &externalSemaphore;
                    if (address && functions_->vkCreateSemaphore(device_, &semaphoreInfoCreate, nullptr, &ready) == VK_SUCCESS &&
                        functions_->vkCreateSemaphore(device_, &semaphoreInfoCreate, nullptr, &writable) == VK_SUCCESS) {
                        NtHandle memoryHandle, writableHandle, readyHandle;
                        VkMemoryGetWin32HandleInfoKHR getMemory{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
                        getMemory.memory = allocation;
                        getMemory.handleType = kExternalMemory;
                        VkSemaphoreGetWin32HandleInfoKHR getWritable{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
                        getWritable.semaphore = writable;
                        getWritable.handleType = kExternalSemaphore;
                        VkSemaphoreGetWin32HandleInfoKHR getReady{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
                        getReady.semaphore = ready;
                        getReady.handleType = kExternalSemaphore;
                        if (exportMemory(device_, &getMemory, &memoryHandle.value) == VK_SUCCESS &&
                            exportSemaphore(device_, &getWritable, &writableHandle.value) == VK_SUCCESS &&
                            exportSemaphore(device_, &getReady, &readyHandle.value) == VK_SUCCESS) {
                            auto mapping = cudaInterop::importBuffer(window_.cudaDeviceOrdinal_, memoryHandle.value,
                                requirements.size, writableHandle.value, readyHandle.value);
                            if (mapping) {
                                auto storage = std::make_shared<SharedStorage>();
                                deviceResourcesOwned = true;
                                storage->device = device_;
                                storage->functions = functions_;
                                storage->buffer = buffer;
                                storage->allocation = allocation;
                                storage->ready = ready;
                                storage->writable = writable;
                                storage->address = address;
                                storage->bytes = byteLength;
                                storage->barrierBytes = bufferBytes;
                                storage->deviceOrdinal = window_.cudaDeviceOrdinal_;
                                storage->memoryTypeIndex = typeIndex;
                                storage->allocationBytes = requirements.size;
                                storage->deviceAlive = deviceAlive_;
                                storage->mapping = std::move(mapping);
                                const auto barrier = submitBufferBarrier(buffer, bufferBytes,
                                    window_.graphicsQueueFamilyIndex(), VK_QUEUE_FAMILY_EXTERNAL,
                                    VK_NULL_HANDLE, writable, 0, 0);
                                if (barrier == BarrierResult::Uncertain) {
                                    deviceLost_ = true;
                                    deviceAlive_->store(false, std::memory_order_release);
                                    (void)new std::shared_ptr<SharedStorage>(std::move(storage));
                                    return {};
                                } else if (barrier == BarrierResult::Failed) {
                                    storage.reset();
                                } else {
                                    return fillOutput(storage, writableHandle.value, readyHandle.value);
                                }
                            }
                        }
                        if (!deviceResourcesOwned) {
                            if (ready) functions_->vkDestroySemaphore(device_, ready, nullptr);
                            if (writable) functions_->vkDestroySemaphore(device_, writable, nullptr);
                        }
                    } else {
                        if (ready) functions_->vkDestroySemaphore(device_, ready, nullptr);
                        if (writable) functions_->vkDestroySemaphore(device_, writable, nullptr);
                    }
                    if (!deviceResourcesOwned && allocation) functions_->vkFreeMemory(device_, allocation, nullptr);
                } else if (allocation) {
                    functions_->vkFreeMemory(device_, allocation, nullptr);
                }
            }
            if (!deviceResourcesOwned) functions_->vkDestroyBuffer(device_, buffer, nullptr);
        }
    }

    VkPhysicalDeviceExternalBufferInfo hostExternalInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    hostExternalInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    hostExternalInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkExternalBufferProperties hostExternalProperties{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    getExternalBufferProperties(physical, &hostExternalInfo, &hostExternalProperties);
    if (!window_.externalHostMemoryEnabled_ || window_.externalHostProperties_.minImportedHostPointerAlignment == 0 ||
        !(hostExternalProperties.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
        !(hostExternalProperties.externalMemoryProperties.compatibleHandleTypes & VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT))
        return {};
    const VkDeviceSize hostAlignment = std::max<VkDeviceSize>(
        window_.externalHostProperties_.minImportedHostPointerAlignment, alignof(void*));
    if (byteLength > std::numeric_limits<std::size_t>::max() ||
        hostAlignment > std::numeric_limits<std::size_t>::max())
        return {};
    const auto getHostPointerProperties = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
        deviceProc("vkGetMemoryHostPointerPropertiesEXT"));
    if (!getHostPointerProperties) return {};
    VkExternalMemoryBufferCreateInfo externalHost{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    externalHost.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.pNext = &externalHost;
    bufferInfo.size = bufferBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory allocation = VK_NULL_HANDLE;
    VkSemaphore ready = VK_NULL_HANDLE;
    VkSemaphore writable = VK_NULL_HANDLE;
    bool hostResourcesOwned = false;
    VulkanOutputExceptionCleanup hostExceptionCleanup{
        functions_, device_, buffer, allocation, ready, writable, hostResourcesOwned};
    if (functions_->vkCreateBuffer(device_, &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
        return {};
    VkMemoryRequirements requirements{};
    functions_->vkGetBufferMemoryRequirements(device_, buffer, &requirements);
    const VkDeviceSize importAlignment = std::max<VkDeviceSize>(requirements.alignment, hostAlignment);
    if (requirements.alignment == 0 || importAlignment > std::numeric_limits<std::size_t>::max() ||
        byteLength > std::numeric_limits<VkDeviceSize>::max() - (requirements.alignment - 1)) {
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    const VkDeviceSize requirementSize = std::max<VkDeviceSize>(requirements.size,
        ((byteLength + requirements.alignment - 1) / requirements.alignment) * requirements.alignment);
    if (requirementSize > std::numeric_limits<std::size_t>::max() ||
        requirementSize > std::numeric_limits<std::size_t>::max() - static_cast<std::size_t>(importAlignment - 1)) {
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    const auto hostAllocationSize = ((static_cast<std::size_t>(requirementSize) +
        static_cast<std::size_t>(importAlignment) - 1) / static_cast<std::size_t>(importAlignment)) *
        static_cast<std::size_t>(importAlignment);
    std::unique_ptr<void, decltype(&_aligned_free)> host(
        _aligned_malloc(hostAllocationSize, static_cast<std::size_t>(importAlignment)), &_aligned_free);
    if (!host) {
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    VkMemoryHostPointerPropertiesEXT refreshedHostPointerProperties{
        VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (getHostPointerProperties(device_, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                 host.get(), &refreshedHostPointerProperties) != VK_SUCCESS) {
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    const auto supportedTypes = requirements.memoryTypeBits & refreshedHostPointerProperties.memoryTypeBits;
    std::uint32_t typeIndex = memoryProperties_.memoryTypeCount;
    for (std::uint32_t index = 0; index < memoryProperties_.memoryTypeCount; ++index) {
        if ((supportedTypes & (1u << index)) &&
            (memoryProperties_.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            typeIndex = index;
            break;
        }
    }
    if (typeIndex == memoryProperties_.memoryTypeCount) {
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    VkImportMemoryHostPointerInfoEXT importHost{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    importHost.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    importHost.pHostPointer = host.get();
    VkMemoryDedicatedAllocateInfo dedicatedHost{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicatedHost.buffer = buffer;
    dedicatedHost.pNext = &importHost;
    VkMemoryAllocateFlagsInfo addressFlags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    addressFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    addressFlags.pNext = &dedicatedHost;
    VkMemoryAllocateInfo allocationInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocationInfo.pNext = &addressFlags;
    allocationInfo.allocationSize = static_cast<VkDeviceSize>(hostAllocationSize);
    allocationInfo.memoryTypeIndex = typeIndex;
    if (functions_->vkAllocateMemory(device_, &allocationInfo, nullptr, &allocation) != VK_SUCCESS ||
        functions_->vkBindBufferMemory(device_, buffer, allocation, 0) != VK_SUCCESS) {
        if (allocation) functions_->vkFreeMemory(device_, allocation, nullptr);
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    const VkDeviceAddress address = getBufferDeviceAddress(buffer);
    VkExportSemaphoreCreateInfo externalSemaphore{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    externalSemaphore.handleTypes = kExternalSemaphore;
    VkSemaphoreCreateInfo semaphoreInfoCreate{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    semaphoreInfoCreate.pNext = &externalSemaphore;
    if (!address || functions_->vkCreateSemaphore(device_, &semaphoreInfoCreate, nullptr, &ready) != VK_SUCCESS ||
        functions_->vkCreateSemaphore(device_, &semaphoreInfoCreate, nullptr, &writable) != VK_SUCCESS) {
        if (ready) functions_->vkDestroySemaphore(device_, ready, nullptr);
        functions_->vkFreeMemory(device_, allocation, nullptr);
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    NtHandle writableHandle, readyHandle;
    VkSemaphoreGetWin32HandleInfoKHR getWritable{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
    getWritable.semaphore = writable;
    getWritable.handleType = kExternalSemaphore;
    VkSemaphoreGetWin32HandleInfoKHR getReady{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
    getReady.semaphore = ready;
    getReady.handleType = kExternalSemaphore;
    if (exportSemaphore(device_, &getWritable, &writableHandle.value) != VK_SUCCESS ||
        exportSemaphore(device_, &getReady, &readyHandle.value) != VK_SUCCESS) {
        functions_->vkDestroySemaphore(device_, writable, nullptr);
        functions_->vkDestroySemaphore(device_, ready, nullptr);
        functions_->vkFreeMemory(device_, allocation, nullptr);
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    auto mapping = cudaInterop::registerHostBuffer(window_.cudaDeviceOrdinal_, host.get(), bufferBytes,
                                                   writableHandle.value, readyHandle.value);
    if (!mapping) {
        functions_->vkDestroySemaphore(device_, writable, nullptr);
        functions_->vkDestroySemaphore(device_, ready, nullptr);
        functions_->vkFreeMemory(device_, allocation, nullptr);
        functions_->vkDestroyBuffer(device_, buffer, nullptr);
        return {};
    }
    auto storage = std::make_shared<SharedStorage>();
    storage->host = host.release();
    hostResourcesOwned = true;
    storage->device = device_;
    storage->functions = functions_;
    storage->buffer = buffer;
    storage->allocation = allocation;
    storage->ready = ready;
    storage->writable = writable;
    storage->address = address;
    storage->bytes = byteLength;
    storage->barrierBytes = bufferBytes;
    storage->deviceOrdinal = window_.cudaDeviceOrdinal_;
    storage->systemMemory = true;
    storage->deviceAlive = deviceAlive_;
    storage->mapping = std::move(mapping);
    const auto barrier = submitBufferBarrier(buffer, bufferBytes, VK_QUEUE_FAMILY_IGNORED,
        VK_QUEUE_FAMILY_IGNORED, VK_NULL_HANDLE, writable, 0, 0, true);
    if (barrier != BarrierResult::Complete) {
        if (barrier == BarrierResult::Uncertain) {
            deviceAlive_->store(false, std::memory_order_release);
            deviceLost_ = true;
            (void)new SharedStorage(std::move(*storage));
        }
        return {};
    }
    return fillOutput(storage, writableHandle.value, readyHandle.value);
#else
    Q_UNUSED(byteLength);
    return {};
#endif
}

VkShaderModule Volume3DCanvasRenderer::createShader(const std::uint32_t* code, std::size_t bytes) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule shader = VK_NULL_HANDLE;
    if (!checkVk(functions_->vkCreateShaderModule(device_, &info, nullptr, &shader), "create volume shader"))
        return VK_NULL_HANDLE;
    return shader;
}

bool Volume3DCanvasRenderer::createOffscreenRenderPass() {
    VkAttachmentDescription attachment{};
    attachment.format = window_.colorFormat();
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference colorReference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;

    std::array<VkSubpassDependency, 2> dependencies{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = static_cast<std::uint32_t>(dependencies.size());
    info.pDependencies = dependencies.data();
    return checkVk(functions_->vkCreateRenderPass(device_, &info, nullptr, &offscreenRenderPass_),
                   "create 3D offscreen render pass");
}

bool Volume3DCanvasRenderer::createOffscreenTargets(const QSize& swapchainSize) {
    if (swapchainSize.isEmpty() || !offscreenRenderPass_ || !compositeDescriptorPool_)
        return false;
    constexpr std::array<float, kRenderScaleCount> scales{1.0f, 0.5f, 0.25f};
    const auto imageCount = std::min(window_.concurrentFrameCount(),
                                     QVulkanWindow::MAX_CONCURRENT_FRAME_COUNT);
    for (int frameIndex = 0; frameIndex < imageCount; ++frameIndex) {
        for (std::size_t qualityIndex = 0; qualityIndex < kRenderScaleCount; ++qualityIndex) {
            auto& target = offscreenTargets_[static_cast<std::size_t>(frameIndex)][qualityIndex];
            target.extent = QSize(std::max(1, static_cast<int>(std::lround(swapchainSize.width() * scales[qualityIndex]))),
                                  std::max(1, static_cast<int>(std::lround(swapchainSize.height() * scales[qualityIndex]))));
            VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = window_.colorFormat();
            imageInfo.extent = {static_cast<std::uint32_t>(target.extent.width()),
                                static_cast<std::uint32_t>(target.extent.height()), 1};
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (!checkVk(functions_->vkCreateImage(device_, &imageInfo, nullptr, &target.image),
                         "create 3D offscreen color image"))
                return false;

            VkMemoryRequirements requirements{};
            functions_->vkGetImageMemoryRequirements(device_, target.image, &requirements);
            if (!allocateMemory(requirements, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, target.memory) ||
                !checkVk(functions_->vkBindImageMemory(device_, target.image, target.memory, 0),
                         "bind 3D offscreen color image"))
                return false;

            VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            viewInfo.image = target.image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = window_.colorFormat();
            viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (!checkVk(functions_->vkCreateImageView(device_, &viewInfo, nullptr, &target.view),
                         "create 3D offscreen image view"))
                return false;

            VkFramebufferCreateInfo framebufferInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            framebufferInfo.renderPass = offscreenRenderPass_;
            framebufferInfo.attachmentCount = 1;
            framebufferInfo.pAttachments = &target.view;
            framebufferInfo.width = static_cast<std::uint32_t>(target.extent.width());
            framebufferInfo.height = static_cast<std::uint32_t>(target.extent.height());
            framebufferInfo.layers = 1;
            if (!checkVk(functions_->vkCreateFramebuffer(device_, &framebufferInfo, nullptr,
                                                          &target.framebuffer),
                         "create 3D offscreen framebuffer"))
                return false;

            VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            setInfo.descriptorPool = compositeDescriptorPool_;
            setInfo.descriptorSetCount = 1;
            setInfo.pSetLayouts = &compositeDescriptorLayout_;
            if (!checkVk(functions_->vkAllocateDescriptorSets(device_, &setInfo, &target.descriptorSet),
                         "allocate 3D composite descriptor set"))
                return false;
            VkDescriptorImageInfo descriptorImage{};
            descriptorImage.sampler = compositeSampler_;
            descriptorImage.imageView = target.view;
            descriptorImage.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = target.descriptorSet;
            write.dstBinding = 0;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &descriptorImage;
            functions_->vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        }
    }
    return true;
}

bool Volume3DCanvasRenderer::createCompositePipeline() {
    using namespace volume_3d_shader;
    const VkShaderModule vertex = createShader(kCompositeVertex, sizeof(kCompositeVertex));
    const VkShaderModule fragment = createShader(kCompositeFragment, sizeof(kCompositeFragment));
    if (!vertex || !fragment) {
        if (vertex) functions_->vkDestroyShaderModule(device_, vertex, nullptr);
        if (fragment) functions_->vkDestroyShaderModule(device_, fragment, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[0].pName = stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = window_.sampleCountFlagBits();
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    constexpr VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = compositePipelineLayout_;
    info.renderPass = window_.defaultRenderPass();
    const bool success = checkVk(functions_->vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1,
        &info, nullptr, &compositePipeline_), "create 3D composite pipeline");
    functions_->vkDestroyShaderModule(device_, fragment, nullptr);
    functions_->vkDestroyShaderModule(device_, vertex, nullptr);
    return success;
}

void Volume3DCanvasRenderer::destroyOffscreenTargets() {
    if (!functions_)
        return;
    for (auto& frame : offscreenTargets_) {
        for (auto& target : frame) {
            if (target.descriptorSet && compositeDescriptorPool_)
                functions_->vkFreeDescriptorSets(device_, compositeDescriptorPool_, 1, &target.descriptorSet);
            if (target.framebuffer) functions_->vkDestroyFramebuffer(device_, target.framebuffer, nullptr);
            if (target.view) functions_->vkDestroyImageView(device_, target.view, nullptr);
            if (target.image) functions_->vkDestroyImage(device_, target.image, nullptr);
            if (target.memory) functions_->vkFreeMemory(device_, target.memory, nullptr);
            target = {};
        }
    }
}

void Volume3DCanvasRenderer::initSwapChainResources() {
    if (!pipelineLayout_)
        return;

    if (!createOffscreenRenderPass())
        return;

    using namespace volume_3d_shader;
    const VkShaderModule vertex = createShader(kVertex, sizeof(kVertex));
    const VkShaderModule fragment = createShader(kFragment, sizeof(kFragment));
    if (vertex && fragment) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment;
        stages[0].pName = stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &attachment;
        constexpr VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = states;

        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = pipelineLayout_;
        info.renderPass = offscreenRenderPass_;
        if (!checkVk(functions_->vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_),
                     "create volume graphics pipeline")) {
            functions_->vkDestroyPipeline(device_, pipeline_, nullptr);
            pipeline_ = VK_NULL_HANDLE;
        }
    }
    functions_->vkDestroyShaderModule(device_, fragment, nullptr);
    functions_->vkDestroyShaderModule(device_, vertex, nullptr);
    if (!pipeline_)
        return;
    if (!createOffscreenTargets(window_.swapChainImageSize())) {
        qWarning("Volume3DCanvas: could not create reduced-resolution render targets.");
        destroyOffscreenTargets();
        return;
    }
    if (!createCompositePipeline()) {
        destroyOffscreenTargets();
        return;
    }
    if (!roiLines_.create(*functions_, device_, window_.defaultRenderPass(), window_.sampleCountFlagBits()))
        qWarning("Volume3DCanvas: could not create the reconstruction ROI overlay pipeline.");
}

void Volume3DCanvasRenderer::releaseSwapChainResources() {
    // QVulkanWindow has drained its device before invoking the release hooks.
    if (!functions_)
        return;
    destroyStaging();
    roiLines_.release(*functions_, device_);
    destroyOffscreenTargets();
    if (compositePipeline_)
        functions_->vkDestroyPipeline(device_, compositePipeline_, nullptr);
    compositePipeline_ = VK_NULL_HANDLE;
    if (pipeline_)
        functions_->vkDestroyPipeline(device_, pipeline_, nullptr);
    pipeline_ = VK_NULL_HANDLE;
    if (offscreenRenderPass_)
        functions_->vkDestroyRenderPass(device_, offscreenRenderPass_, nullptr);
    offscreenRenderPass_ = VK_NULL_HANDLE;
}

void Volume3DCanvasRenderer::releaseResources() {
    deviceAlive_->store(false, std::memory_order_release);
    if (functions_) {
        releaseSwapChainResources();
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
        // CUDA only has an imported payload, never owns a Vk object. When its
        // completion cannot be established, keep the CUDA import and source
        // pinned for the process lifetime instead of freeing a possibly live
        // allocation; its imported Win32 payload retains the underlying memory.
        if (interopUpload_ && !interopUpload_->waitForTeardown()) {
            // Qt will destroy its VkDevice as soon as this callback returns.
            // There is no safe recovery from an unresolved Vulkan submission here.
            qFatal("Volume3DCanvas: cannot establish that the interop queue stopped before device destruction.");
        }
        if (!finishInteropTransfer()) {
            qCritical("Volume3DCanvas: CUDA transfer could not be drained during teardown; quarantining its allocations.");
            (void)cudaTransfer_.release();
            interopUpload_.reset();
            interopQuarantined_ = true;
        }
        if (sharedStorage_ && sharedStorage_->mapping && !sharedStorage_->mapping->drain()) {
            qCritical("Volume3DCanvas: CUDA did not drain before Vulkan teardown; quarantining shared storage.");
            (void)new std::shared_ptr<SharedStorage>(std::move(sharedStorage_));
        } else if (sharedStorage_) {
            // Other application-side volume tokens may outlive this Vulkan
            // device. Destroy its objects here while the device is still valid;
            // keep only their CUDA mapping and host allocation alive.
            sharedStorage_->destroyVulkanResources();
        }
#endif
        destroyTexture();
        destroySharedBuffer();
        if (renderBuffer_) functions_->vkDestroyBuffer(device_, renderBuffer_, nullptr);
        if (renderMemory_) functions_->vkFreeMemory(device_, renderMemory_, nullptr);
        renderBuffer_ = VK_NULL_HANDLE;
        renderMemory_ = VK_NULL_HANDLE;
        renderAddress_ = 0;
        renderBytes_ = 0;
        renderMemoryFlags_ = 0;
        if (compositePipelineLayout_)
            functions_->vkDestroyPipelineLayout(device_, compositePipelineLayout_, nullptr);
        if (compositeSampler_)
            functions_->vkDestroySampler(device_, compositeSampler_, nullptr);
        if (compositeDescriptorPool_)
            functions_->vkDestroyDescriptorPool(device_, compositeDescriptorPool_, nullptr);
        if (compositeDescriptorLayout_)
            functions_->vkDestroyDescriptorSetLayout(device_, compositeDescriptorLayout_, nullptr);
        functions_->vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
    }
    pipelineLayout_ = VK_NULL_HANDLE;
    descriptorLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    descriptorPool_ = VK_NULL_HANDLE;
    descriptorSet_ = VK_NULL_HANDLE;
    compositePipelineLayout_ = VK_NULL_HANDLE;
    compositeSampler_ = VK_NULL_HANDLE;
    compositeDescriptorPool_ = VK_NULL_HANDLE;
    compositeDescriptorLayout_ = VK_NULL_HANDLE;
    attemptedRevision_.reset();
    functions_ = nullptr;
    device_ = VK_NULL_HANDLE;
}

bool Volume3DCanvasRenderer::allocateMemory(const VkMemoryRequirements& requirements,
                                            VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred,
                                            VkDeviceMemory& memory, VkMemoryPropertyFlags* actualFlags,
                                            const void* next) {
    std::uint32_t matchingType = memoryProperties_.memoryTypeCount;
    for (std::uint32_t index = 0; index < memoryProperties_.memoryTypeCount; ++index) {
        const auto flags = memoryProperties_.memoryTypes[index].propertyFlags;
        if (!(requirements.memoryTypeBits & (1u << index)) || (flags & required) != required)
            continue;
        matchingType = index;
        if ((flags & preferred) == preferred)
            break;
    }
    if (matchingType == memoryProperties_.memoryTypeCount) {
        qWarning("Volume3DCanvas: no compatible Vulkan memory type for volume resources.");
        return false;
    }
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.pNext = next;
    info.allocationSize = requirements.size;
    info.memoryTypeIndex = matchingType;
    if (actualFlags)
        *actualFlags = memoryProperties_.memoryTypes[matchingType].propertyFlags;
    VkDeviceMemory allocation = VK_NULL_HANDLE;
    const VkResult result = functions_->vkAllocateMemory(device_, &info, nullptr, &allocation);
    if (result != VK_SUCCESS) {
        qWarning("Volume3DCanvas: could not allocate %llu bytes for %s (VkResult %d).",
                 static_cast<unsigned long long>(requirements.size),
                 actualFlags ? "volume staging" : "the device-local 3D image", static_cast<int>(result));
        return false;
    }
    memory = allocation;
    return true;
}

bool Volume3DCanvasRenderer::createImage(const VkExtent3D& extent) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_3D;
    info.format = volumeFormat_;
    info.extent = extent;
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = kVolumeUsage;
    if (!checkVk(functions_->vkCreateImage(device_, &info, nullptr, &texture_), "create 3D volume image")) {
        texture_ = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements{};
    functions_->vkGetImageMemoryRequirements(device_, texture_, &requirements);
    if (!allocateMemory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, textureMemory_) ||
        !checkVk(functions_->vkBindImageMemory(device_, texture_, textureMemory_, 0), "bind 3D volume image memory"))
        return false;

    return createVolumeView();
}

bool Volume3DCanvasRenderer::createVolumeView() {
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = texture_;
    view.viewType = VK_IMAGE_VIEW_TYPE_3D;
    view.format = volumeFormat_;
    view.subresourceRange = kVolumeRange;
    if (!checkVk(functions_->vkCreateImageView(device_, &view, nullptr, &textureView_), "create 3D volume image view")) {
        textureView_ = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool Volume3DCanvasRenderer::prepareStaging(const vg::mpr::VolumeView& volume, std::size_t count) {
    const std::size_t bytesPerVoxel = volumeFormatBytes(volumeFormat_);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = static_cast<VkDeviceSize>(count) * bytesPerVoxel;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (!checkVk(functions_->vkCreateBuffer(device_, &info, nullptr, &stagingBuffer_), "create volume staging buffer")) {
        stagingBuffer_ = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements{};
    functions_->vkGetBufferMemoryRequirements(device_, stagingBuffer_, &requirements);
    VkMemoryPropertyFlags flags = 0;
    if (!allocateMemory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        stagingMemory_, &flags) ||
        !checkVk(functions_->vkBindBufferMemory(device_, stagingBuffer_, stagingMemory_, 0), "bind volume staging memory"))
        return false;

    void* mapped = nullptr;
    if (!checkVk(functions_->vkMapMemory(device_, stagingMemory_, 0, VK_WHOLE_SIZE, 0, &mapped), "map volume staging memory"))
        return false;
    writeTexture(volume, count, mapped);
    bool flushed = true;
    if (!(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = stagingMemory_;
        range.size = VK_WHOLE_SIZE;
        flushed = checkVk(functions_->vkFlushMappedMemoryRanges(device_, 1, &range), "flush volume staging memory");
    }
    functions_->vkUnmapMemory(device_, stagingMemory_);
    return flushed;
}

void Volume3DCanvasRenderer::recordUpload(VkCommandBuffer commandBuffer, const VkExtent3D& extent) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = texture_;
    barrier.subresourceRange = kVolumeRange;
    functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &barrier);

    VkBufferImageCopy copy{};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent = extent;
    functions_->vkCmdCopyBufferToImage(commandBuffer, stagingBuffer_, texture_, barrier.newLayout, 1, &copy);

    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &barrier);
    stagingFrame_ = window_.currentFrame();

    updateVolumeDescriptor();
}

void Volume3DCanvasRenderer::updateVolumeDescriptor() {
}

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
DeviceStatus Volume3DCanvasRenderer::installDeviceVolume(const Volume3DCanvas::DeviceState& state,
                                                         std::uint64_t revision, std::stop_token stop) {
    if (volumeBusy_ || texture_ || sharedBuffer_ || interopQuarantined_)
        return DeviceStatus::Busy;
    if (!functions_ || !pipeline_ || deviceLost_)
        return DeviceStatus::NotReady;
    const QScopedValueRollback guard(volumeBusy_, true);
    const auto status = installSharedVolume(state, revision, stop)
        ? DeviceStatus::Installed : stop.stop_requested() ? DeviceStatus::Cancelled : DeviceStatus::TransferFailed;
    if (status == DeviceStatus::Installed)
        attemptedRevision_ = revision;
    return status;
}

DeviceStatus Volume3DCanvasRenderer::loadDeviceTexture(const Volume3DCanvas::DeviceState& state,
                                                       std::stop_token stop) {
    Q_UNUSED(state);
    Q_UNUSED(stop);
    return DeviceStatus::Unsupported;
}

bool Volume3DCanvasRenderer::finishInteropTransfer() {
    return true;
}
#endif

void Volume3DCanvasRenderer::syncVolume(VkCommandBuffer commandBuffer) {
    if (deviceLost_)
        return;
    const auto state = window_.volumeState();
    if (attemptedRevision_ == state.revision)
        return;

    textureReady_ = false;
    // This is before this frame records any references to the old volume.
    if (!releaseVolumeAfterIdle())
        return;
    window_.resetInteractionLocked();
    attemptedRevision_ = state.revision;
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (!deviceLost_ && state.device.source) {
        const auto status = installSharedVolume(state.device, state.revision, {});
        if (!status)
            qWarning("Volume3DCanvas: could not restore CUDA 3D image (status %d).", static_cast<int>(status));
        return;
    }
#endif
    if (deviceLost_ || !state.snapshot.hasVolume())
        return;

    const auto volume = state.snapshot.view();
    // Host integer volumes keep the existing min/max normalization into R32.
    // CUDA resident UInt16 volumes use R16_UNORM without an intermediate copy.
    const std::size_t sourceBytesPerVoxel = vg::imaging::ScalarTypeSize(volume.scalarType);
    const std::size_t count = volume.byteLength / sourceBytesPerVoxel;
    if (count > std::numeric_limits<std::size_t>::max() / sourceBytesPerVoxel) {
        qWarning("Volume3DCanvas: host volume byte count exceeds addressable memory.");
        return;
    }
    if (!makeCamera(volume, volumeFrame_)) {
        qWarning("Volume3DCanvas: physical volume extents exceed the precision of the ray caster.");
        return;
    }
    {
        const auto& camera = volumeFrame_.camera;
        QMutexLocker locker(&window_.volumeMutex_);
        const interaction::Vec2 projection{camera.projection[0], camera.projection[1]};
        const interaction::Vec2 projectedHalfSpanValue{
            projectedHalfSpan(camera, 0), projectedHalfSpan(camera, 1)};
        const auto trackballRadiusMm = interaction::VolumeTrackballRadiusMm(volumeFrame_.grid, {});
        const double trackballRadius = trackballRadiusMm
            ? *trackballRadiusMm / volumeFrame_.unitMm : 0.0;
        const bool changed = !window_.interactionViewValid_ ||
            window_.interactionBaseProjection_.x != projection.x ||
            window_.interactionBaseProjection_.y != projection.y ||
            window_.interactionProjectedHalfSpan_.x != projectedHalfSpanValue.x ||
            window_.interactionProjectedHalfSpan_.y != projectedHalfSpanValue.y ||
            window_.interactionTrackballRadiusUnits_ != trackballRadius;
        if (changed) {
            const bool dragInProgress = window_.interactionDragging_;
            window_.interactionBaseProjection_ = projection;
            window_.interactionBaseCameraCenter_ = {};
            window_.interactionProjectedHalfSpan_ = projectedHalfSpanValue;
            window_.interactionTrackballRadiusUnits_ = trackballRadius;
            window_.interactionUnitMm_ = volumeFrame_.unitMm;
            window_.interactionRotation_ = {};
            window_.interactionPan_ = {};
            window_.interactionZoom_ = minVolume3DZoom;
            window_.interactionActive_ = false;
            window_.interactionDragging_ = false;
            window_.interactionViewValid_ = false;
            ++window_.interactionViewGeneration_;
            locker.unlock();
            if (dragInProgress)
                window_.scheduleInteractionDragCancel();
        }
    }

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * sourceBytesPerVoxel;
    if (bytes > std::numeric_limits<VkDeviceSize>::max() - 3) {
        qWarning("Volume3DCanvas: host volume render buffer size overflows Vulkan limits.");
        return;
    }
    const VkDeviceSize bufferBytes = (bytes + 3) & ~VkDeviceSize{3};
    if (!createRenderBuffer(bufferBytes)) {
        return;
    }
    if (renderMemoryFlags_ & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        void* mapped = nullptr;
        if (!checkVk(functions_->vkMapMemory(device_, renderMemory_, 0, VK_WHOLE_SIZE, 0, &mapped),
                     "map host volume render buffer"))
            return;
        std::memcpy(mapped, volume.data, static_cast<std::size_t>(bytes));
        if (bufferBytes > bytes)
            std::memset(static_cast<std::uint8_t*>(mapped) + bytes, 0,
                        static_cast<std::size_t>(bufferBytes - bytes));
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = renderMemory_;
        range.size = VK_WHOLE_SIZE;
        const auto status = (renderMemoryFlags_ & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
            ? VK_SUCCESS : functions_->vkFlushMappedMemoryRanges(device_, 1, &range);
        functions_->vkUnmapMemory(device_, renderMemory_);
        if (status != VK_SUCCESS) return;
        VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = renderBuffer_;
        barrier.size = bufferBytes;
        functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 1, &barrier, 0, nullptr);
    } else {
        if (!prepareRawStaging(volume.data, bytes, bufferBytes))
            return;
        VkBufferMemoryBarrier sourceBarrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        sourceBarrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        sourceBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        sourceBarrier.srcQueueFamilyIndex = sourceBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        sourceBarrier.buffer = stagingBuffer_;
        sourceBarrier.size = bufferBytes;
        functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &sourceBarrier, 0, nullptr);
        VkBufferMemoryBarrier before{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        before.srcAccessMask = 0;
        before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        before.srcQueueFamilyIndex = before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.buffer = renderBuffer_;
        before.size = bufferBytes;
        functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &before, 0, nullptr);
        VkBufferCopy copy{0, 0, bufferBytes};
        functions_->vkCmdCopyBuffer(commandBuffer, stagingBuffer_, renderBuffer_, 1, &copy);
        VkBufferMemoryBarrier after{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        after.srcQueueFamilyIndex = after.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        after.buffer = renderBuffer_;
        after.size = bufferBytes;
        functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 1, &after, 0, nullptr);
        stagingFrame_ = window_.currentFrame();
    }
    volumeFrame_.camera.volumeInfo = {static_cast<std::uint32_t>(volume.sizeX),
        static_cast<std::uint32_t>(volume.sizeY), static_cast<std::uint32_t>(volume.sizeZ),
        volume.scalarType == vg::mpr::ScalarType::UInt16 ? 1u : 0u};
    volumeFrame_.camera.volumeAddress = {static_cast<std::uint32_t>(renderAddress_),
        static_cast<std::uint32_t>(renderAddress_ >> 32)};
    volumeFrame_.camera.window = {0.0f, 1.0f, 0.0f, 0.0f};
    textureReady_ = true;
}

void Volume3DCanvasRenderer::drawVolume(VkCommandBuffer commandBuffer, const VkRect2D& area) {
    const float width = static_cast<float>(area.extent.width);
    const float height = static_cast<float>(area.extent.height);
    const auto outputSize = window_.swapChainImageSize();
    const float outputWidth = outputSize.isEmpty() ? width : static_cast<float>(outputSize.width());
    const float outputHeight = outputSize.isEmpty() ? height : static_cast<float>(outputSize.height());
    const float aspect = outputWidth / outputHeight;
    const auto display = window_.displayState(attemptedRevision_);
    const auto interactionState = window_.interactionState();
    const auto& original = volumeFrame_.camera;
    Camera fitted = original;
    if (display.pose && !applyDisplayPose(fitted, volumeFrame_, *display.pose))
        return;
    applyInteractionRotation(fitted, interactionState.rotation);
    fitted.projection[0] = std::max(projectedHalfSpan(fitted, 0),
                                    projectedHalfSpan(fitted, 1) * aspect) * 1.1f;
    fitted.projection[1] = fitted.projection[0] / aspect;
    fitted.projection[2] = projectedHalfSpan(fitted, 2) + 1e-4f;
    fitted.projection[3] = 2.0f * fitted.projection[2];
    if (display.showReconstructionRoi && display.roiPose && display.roiPose->halfLengthsMm) {
        const std::array halfLengths{
            (*display.roiPose->halfLengthsMm)[0] / volumeFrame_.unitMm,
            (*display.roiPose->halfLengthsMm)[1] / volumeFrame_.unitMm,
            (*display.roiPose->halfLengthsMm)[2] / volumeFrame_.unitMm};
        const auto projectedRoiHalfSpan = [&](std::size_t component) {
            return std::abs(fitted.axisX[component]) * halfLengths[0] +
                   std::abs(fitted.axisY[component]) * halfLengths[1] +
                   std::abs(fitted.axisZ[component]) * halfLengths[2];
        };
        const double horizontal = std::max(projectedRoiHalfSpan(0),
            static_cast<double>(std::abs(fitted.center[0]) + projectedHalfSpan(fitted, 0)));
        const double vertical = std::max(projectedRoiHalfSpan(1),
            static_cast<double>(std::abs(fitted.center[1]) + projectedHalfSpan(fitted, 1)));
        fitted.projection[0] = static_cast<float>(std::max<double>(fitted.projection[0],
            std::max(horizontal, vertical * aspect) * 1.1));
        fitted.projection[1] = fitted.projection[0] / aspect;
    }
    const float fitProjectionX = fitted.projection[0];
    const float fitProjectionY = fitted.projection[1];
    {
        QMutexLocker locker(&window_.volumeMutex_);
        window_.interactionBaseProjection_ = {fitProjectionX, fitProjectionY};
        window_.interactionBaseCameraCenter_ = {fitted.center[0], fitted.center[1]};
        window_.interactionProjectedHalfSpan_ = {projectedHalfSpan(fitted, 0), projectedHalfSpan(fitted, 1)};
        window_.interactionViewValid_ = true;
    }
    fitted.projection[0] = static_cast<float>(fitted.projection[0] / interactionState.zoom);
    fitted.projection[1] = static_cast<float>(fitted.projection[1] / interactionState.zoom);
    const auto boundedPan = clampCameraPan(interactionState.pan,
        {fitted.center[0], fitted.center[1]},
        {fitted.projection[0], fitted.projection[1]},
        {projectedHalfSpan(fitted, 0), projectedHalfSpan(fitted, 1)});
    fitted.center[0] += static_cast<float>(boundedPan.x);
    fitted.center[1] += static_cast<float>(boundedPan.y);
    {
        QMutexLocker locker(&window_.volumeMutex_);
        window_.interactionPan_ = boundedPan;
    }
    fitted.window[3] = interactionState.sampleQuality;
    lastCamera_ = fitted;
    lastCameraValid_ = true;
    const bool volumeFitsView = std::abs(fitted.center[0]) <= fitted.projection[0] + projectedHalfSpan(fitted, 0) &&
                                std::abs(fitted.center[1]) <= fitted.projection[1] + projectedHalfSpan(fitted, 1);

    VkViewport viewport{0.0f, 0.0f, width, height, 0.0f, 1.0f};
    functions_->vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    functions_->vkCmdSetScissor(commandBuffer, 0, 1, &area);
    functions_->vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    if (volumeFitsView) {
        functions_->vkCmdPushConstants(commandBuffer, pipelineLayout_, kCameraStages, 0, sizeof(fitted), &fitted);
        functions_->vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    }
}

void Volume3DCanvasRenderer::drawRoi(VkCommandBuffer commandBuffer, const Camera& camera,
                                     const std::optional<roi::VolumePose>& pose, float width, float height) {
    const auto halfAxis = [&](std::size_t index, const std::array<float, 4>& axis) {
        const double halfLength = pose && pose->halfLengthsMm
            ? (*pose->halfLengthsMm)[index] / volumeFrame_.unitMm : axis[3];
        return roi::Vec3{axis[0], axis[1], axis[2]} * halfLength;
    };
    const auto corners = roi::boxCorners({halfAxis(0, camera.axisX), halfAxis(1, camera.axisY),
                                          halfAxis(2, camera.axisZ)});
    const auto pixel = [&](roi::Vec3 offset) -> roi::Vec2 {
        return {0.5 * width * (1.0 + (offset.x + camera.center[0]) / camera.projection[0]),
                0.5 * height * (1.0 - (offset.y + camera.center[1]) / camera.projection[1])};
    };
    const roi::ClipRect clip{0.0f, 0.0f, width, height};
    std::array<roi::Segment, roi::BoxEdges.size()> segments;
    std::size_t count = 0;
    for (const auto& [first, second] : roi::BoxEdges)
        if (const auto segment = roi::screenSegment(pixel(corners[first]), pixel(corners[second]), clip))
            segments[count++] = *segment;
    roiLines_.draw(*functions_, commandBuffer, width, height, clip, std::span(segments).first(count));
}

bool Volume3DCanvasRenderer::releaseVolumeAfterIdle() {
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (interopQuarantined_)
        return false;
#endif
    if (!stagingBuffer_ && !stagingMemory_ && !sharedBuffer_ && !sharedReadySemaphore_ &&
        !descriptorPool_ && !textureView_ && !texture_ && !textureMemory_ && !renderBuffer_ && !renderMemory_)
        return true;
    if (!functions_)
        return false;

    // The upload and draws use QVulkanWindow's device; no other window/device
    // shares these resources. This also covers a staging slot that never cycles.
    const VkResult result = functions_->vkDeviceWaitIdle(device_);
    if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
        return checkVk(result, "wait before retiring volume resources");

    // Vulkan treats device loss as success for determining pending use.
    // Qt handles recovery; do not upload again on this logical device.
    if (result == VK_ERROR_DEVICE_LOST)
        deviceLost_ = true;
    if (sharedStorage_ && sharedBuffer_ && result == VK_SUCCESS) {
        const bool systemMemory = sharedStorage_->systemMemory;
        const auto barrier = submitBufferBarrier(sharedBuffer_, sharedBytes_, window_.graphicsQueueFamilyIndex(),
            systemMemory ? VK_QUEUE_FAMILY_IGNORED : VK_QUEUE_FAMILY_EXTERNAL,
            VK_NULL_HANDLE, sharedStorage_->writable, VK_ACCESS_SHADER_READ_BIT,
            0, systemMemory);
        if (barrier != BarrierResult::Complete) {
            if (barrier == BarrierResult::Uncertain) {
                deviceLost_ = true;
                interopQuarantined_ = true;
                (void)new std::shared_ptr<SharedStorage>(sharedStorage_);
            }
            return false;
        }
    }
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (interopUpload_) interopUpload_->confirmIdle();
    if (!finishInteropTransfer())
        return false;
#endif
    destroyStaging();
    destroyTexture();
    destroySharedBuffer();
    if (renderBuffer_) functions_->vkDestroyBuffer(device_, renderBuffer_, nullptr);
    if (renderMemory_) functions_->vkFreeMemory(device_, renderMemory_, nullptr);
    renderBuffer_ = VK_NULL_HANDLE;
    renderMemory_ = VK_NULL_HANDLE;
    renderAddress_ = 0;
    renderBytes_ = 0;
    renderMemoryFlags_ = 0;
    if (result == VK_ERROR_DEVICE_LOST)
        checkVk(result, "device lost while retiring the 3D volume");
    return true;
}

void Volume3DCanvasRenderer::destroyStaging() {
    if (stagingBuffer_)
        functions_->vkDestroyBuffer(device_, stagingBuffer_, nullptr);
    if (stagingMemory_)
        functions_->vkFreeMemory(device_, stagingMemory_, nullptr);
    stagingBuffer_ = VK_NULL_HANDLE;
    stagingMemory_ = VK_NULL_HANDLE;
    stagingFrame_ = -1;
}

void Volume3DCanvasRenderer::destroyTexture() {
    if (textureView_)
        functions_->vkDestroyImageView(device_, textureView_, nullptr);
    if (texture_)
        functions_->vkDestroyImage(device_, texture_, nullptr);
    if (textureMemory_)
        functions_->vkFreeMemory(device_, textureMemory_, nullptr);
    textureView_ = VK_NULL_HANDLE;
    texture_ = VK_NULL_HANDLE;
    textureMemory_ = VK_NULL_HANDLE;
    volumeFormat_ = VK_FORMAT_UNDEFINED;
    textureReady_ = false;
    volumeFrame_ = {};
}

void Volume3DCanvasRenderer::destroySharedBuffer() {
    if (!functions_)
        return;
    sharedStorage_.reset();
    sharedReadySemaphore_ = VK_NULL_HANDLE;
    sharedBuffer_ = VK_NULL_HANDLE;
    sharedAddress_ = 0;
    sharedBytes_ = 0;
    sharedSource_.reset();
    sharedSystemMemory_ = false;
    sharedNeedsReadyWait_ = false;
    textureReady_ = false;
    volumeFrame_ = {};
}

Volume3DSnapshot& Volume3DSnapshot::operator=(Volume3DSnapshot other) noexcept {
    bytes_.swap(other.bytes_);
    std::swap(metadata_, other.metadata_);
    readLease_.swap(other.readLease_);
    return *this;
}

std::span<const std::uint8_t> Volume3DSnapshot::bytes() const & noexcept {
    if (!hasVolume())
        return {};
    return {reinterpret_cast<const std::uint8_t*>(bytes_.constData()), static_cast<std::size_t>(bytes_.size())};
}

vg::mpr::VolumeView Volume3DSnapshot::view() const & noexcept {
    if (!hasVolume())
        return {};
    auto result = metadata_;
    result.data = bytes_.constData();
    return result;
}

Volume3DCanvas::Volume3DCanvas(QVulkanInstance* instance, QColor background)
    : background_(background.isValid() ? std::move(background) : QColor(12, 15, 18)) {
    setVulkanInstance(instance);
    setMinimumSize(QSize(180, 140));
    interactionQualityTimer_ = new QTimer(this);
    interactionQualityTimer_->setSingleShot(true);
    connect(interactionQualityTimer_, &QTimer::timeout, this, [this] {
        QMutexLocker locker(&volumeMutex_);
        if (!interactionDragButton_ && interactionActive_) {
            interactionActive_ = false;
            interactionDragging_ = false;
            locker.unlock();
            if (isExposed())
                requestUpdate();
        }
    });
}

bool Volume3DCanvas::configureHostRenderingDevice() {
    if (QThread::currentThread() != thread() || renderer_ || isExposed() || !vulkanInstance() ||
        !vulkanInstance()->isValid() || vulkanInstance()->apiVersion() < QVersionNumber(1, 1))
        return false;

    auto* instance = vulkanInstance();
    auto* functions = instance->functions();
    std::uint32_t count = 0;
    if (functions->vkEnumeratePhysicalDevices(instance->vkInstance(), &count, nullptr) != VK_SUCCESS || !count)
        return false;
    QList<VkPhysicalDevice> devices;
    devices.resize(count);
    if (functions->vkEnumeratePhysicalDevices(instance->vkInstance(), &count, devices.data()) != VK_SUCCESS ||
        count != static_cast<std::uint32_t>(availablePhysicalDevices().size()))
        return false;
    const auto getFeatures = instanceProc<PFN_vkGetPhysicalDeviceFeatures2>(instance,
        "vkGetPhysicalDeviceFeatures2");
    if (!getFeatures)
        return false;

    for (std::uint32_t index = 0; index < count; ++index) {
        const auto physical = devices.at(static_cast<qsizetype>(index));
        std::uint32_t extensionCount = 0;
        if (functions->vkEnumerateDeviceExtensionProperties(physical, nullptr, &extensionCount, nullptr) != VK_SUCCESS ||
            !extensionCount)
            continue;
        QList<VkExtensionProperties> extensions;
        extensions.resize(extensionCount);
        if (functions->vkEnumerateDeviceExtensionProperties(physical, nullptr, &extensionCount,
                                                              extensions.data()) != VK_SUCCESS)
            continue;
        const bool hasAddressExtension = std::any_of(extensions.cbegin(), extensions.cend(),
            [](const VkExtensionProperties& extension) {
                return std::strcmp(extension.extensionName,
                                   VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0;
            });
        if (!hasAddressExtension)
            continue;

        VkPhysicalDeviceBufferDeviceAddressFeatures supportedAddress{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
        VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        supported.pNext = &supportedAddress;
        getFeatures(physical, &supported);
        if (!supportedAddress.bufferDeviceAddress)
            continue;

        setPhysicalDeviceIndex(static_cast<int>(index));
        setDeviceExtensions(QByteArrayList{VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME});
        enabledBufferAddressFeatures_ = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
        enabledBufferAddressFeatures_.bufferDeviceAddress = VK_TRUE;
        setEnabledFeaturesModifier(QVulkanWindow::EnabledFeatures2Modifier([this](VkPhysicalDeviceFeatures2& enabled) {
            enabled.pNext = &enabledBufferAddressFeatures_;
        }));
        setFlags(flags() | QVulkanWindow::PersistentResources);
        return true;
    }
    return false;
}

Volume3DCanvas::~Volume3DCanvas() {
    // Force Qt's surface/device teardown before the canvas members go away.
    destroy();
}

bool Volume3DCanvas::setVolume(const vg::mpr::VolumeView& volume) {
    return storeVolume(volume, nullptr);
}

bool Volume3DCanvas::setVolume(const vg::mpr::VolumeView& volume, const QByteArray& ownedBytes) {
    return storeVolume(volume, &ownedBytes);
}

void Volume3DCanvas::setDisplayPose(std::optional<roi::VolumePose> pose, bool showReconstructionRoi) {
    setDisplayGeometry(pose, pose, showReconstructionRoi);
}

void Volume3DCanvas::setDisplayGeometry(std::optional<roi::VolumePose> anatomyPose,
        std::optional<roi::VolumePose> roiPose, bool showReconstructionRoi) {
    if ((anatomyPose && (!roi::validPose(*anatomyPose) || !anatomyPose->halfLengthsMm)) ||
        (roiPose && (!roi::validPose(*roiPose) || !roiPose->halfLengthsMm)))
        return;
    bool displayChanged = false;
    {
        QMutexLocker locker(&volumeMutex_);
        displayChanged = !sameDisplayPose(display_.pose, anatomyPose) ||
            !sameDisplayPose(display_.roiPose, roiPose) ||
            display_.showReconstructionRoi != showReconstructionRoi;
        if (displayChanged) {
            interactionRotation_ = {};
            interactionPan_ = {};
            interactionZoom_ = minVolume3DZoom;
            interactionActive_ = false;
            interactionDragging_ = false;
            interactionViewValid_ = false;
            ++interactionViewGeneration_;
        }
        display_ = {std::move(anatomyPose), std::move(roiPose), showReconstructionRoi};
    }
    if (displayChanged && interactionDragButton_ != Qt::NoButton)
        endInteractionDrag(interactionDragPosition_, true);
    queueCanvasUpdate(this);
}

void Volume3DCanvas::setMprGestureHandler(MprGestureHandler handler) {
    mprGestureHandler_ = std::move(handler);
}

bool Volume3DCanvas::event(QEvent* event) {
    switch (event->type()) {
    case QEvent::Resize:
    case QEvent::DevicePixelRatioChange:
        scheduleInteractionDragCancel();
        {
            QMutexLocker locker(&volumeMutex_);
            if (interactionDragButton_ != Qt::NoButton) {
                interactionRotation_ = interactionDragPressedRotation_;
                interactionPan_ = interactionDragPressedPan_;
                interactionActive_ = false;
            }
            interactionViewValid_ = false;
            ++interactionViewGeneration_;
        }
        break;
    case QEvent::UngrabMouse:
    case QEvent::WindowDeactivate:
    case QEvent::Hide: {
        const QPointer<Volume3DCanvas> guard(this);
        const bool handled = QVulkanWindow::event(event);
        if (guard)
            endInteractionDrag(interactionDragPosition_, true);
        return handled;
    }
    default:
        break;
    }
    return QVulkanWindow::event(event);
}

void Volume3DCanvas::wheelEvent(QWheelEvent* event) {
    const QPointF position = event->position();
    const QSize logicalSize = size();
    const QSize framebufferSize = swapChainImageSize();
    const double notches = wheelNotches(*event);
    if (event->modifiers() != Qt::NoModifier || notches == 0.0 ||
        !(position.x() >= 0.0 && position.x() < logicalSize.width() &&
          position.y() >= 0.0 && position.y() < logicalSize.height()) || framebufferSize.isEmpty()) {
        QVulkanWindow::wheelEvent(event);
        return;
    }

    bool changed = false;
    bool viewReady = true;
    {
        QMutexLocker locker(&volumeMutex_);
        if (volume_.snapshot.hasVolume() || volume_.device.source) {
            const double current = interactionZoom_;
            const double factor = std::pow(volume3DZoomPerNotch,
                                           std::clamp(notches, -64.0, 64.0));
            const double target = std::clamp(current * factor,
                                             minVolume3DZoom, maxVolume3DZoom);
            if (target != current) {
                if (!interactionViewValid_ || !(interactionBaseProjection_.x > 0.0) ||
                    !(interactionBaseProjection_.y > 0.0)) {
                    viewReady = false;
                } else {
                    const auto framebufferCursor = framebufferPoint(position, logicalSize, framebufferSize);
                    const double screenX = 2.0 * framebufferCursor.x() / framebufferSize.width() - 1.0;
                    const double screenY = 1.0 - 2.0 * framebufferCursor.y() / framebufferSize.height();
                    const double previousProjectionX = interactionBaseProjection_.x / current;
                    const double previousProjectionY = interactionBaseProjection_.y / current;
                    const double targetProjectionX = interactionBaseProjection_.x / target;
                    const double targetProjectionY = interactionBaseProjection_.y / target;
                    const interaction::Vec2 nextPan{
                        interactionPan_.x + screenX * (targetProjectionX - previousProjectionX),
                        interactionPan_.y + screenY * (targetProjectionY - previousProjectionY)};
                    interactionPan_ = clampCameraPan(nextPan, interactionBaseCameraCenter_,
                        {targetProjectionX, targetProjectionY}, interactionProjectedHalfSpan_);
                    interactionZoom_ = target;
                    interactionActive_ = true;
                    interactionDragging_ = false;
                    changed = true;
                }
            }
        }
    }
    if (!viewReady) {
        QVulkanWindow::wheelEvent(event);
        return;
    }
    if (!changed) {
        QVulkanWindow::wheelEvent(event);
        return;
    }
    event->accept();
    if (interactionQualityTimer_)
        interactionQualityTimer_->start(120);
    if (isExposed())
        requestUpdate();
}

void Volume3DCanvas::mousePressEvent(QMouseEvent* event) {
    if (interactionDragButton_ != Qt::NoButton) {
        event->accept();
        return;
    }
    const auto sourceButton = event->button();
    const auto button = sourceButton == Qt::LeftButton &&
            event->modifiers().testFlag(Qt::ControlModifier)
        ? Qt::RightButton : sourceButton;
    if ((button != Qt::LeftButton && button != Qt::RightButton) ||
        !hasVolume() || size().isEmpty()) {
        QVulkanWindow::mousePressEvent(event);
        return;
    }

    const QSize logicalSize = size();
    const QSize framebufferSize = swapChainImageSize();
    if (logicalSize.isEmpty() || framebufferSize.isEmpty()) {
        QVulkanWindow::mousePressEvent(event);
        return;
    }
    const auto framebufferPosition = framebufferPoint(event->position(), logicalSize, framebufferSize);
    bool viewReady = false;
    {
        QMutexLocker locker(&volumeMutex_);
        const bool hasVolume = volume_.snapshot.hasVolume() || volume_.device.source;
        viewReady = hasVolume && interactionViewValid_ &&
            std::isfinite(interactionBaseProjection_.x) && interactionBaseProjection_.x > 0.0 &&
            std::isfinite(interactionBaseProjection_.y) && interactionBaseProjection_.y > 0.0 &&
            std::isfinite(interactionZoom_) && interactionZoom_ >= minVolume3DZoom;
        if (viewReady) {
            interactionDragPressedRotation_ = interactionRotation_;
            interactionDragPressedPan_ = interactionPan_;
            interactionDragProjection_ = {interactionBaseProjection_.x / interactionZoom_,
                                          interactionBaseProjection_.y / interactionZoom_};
            interactionDragBaseCameraCenter_ = interactionBaseCameraCenter_;
            interactionDragProjectedHalfSpan_ = interactionProjectedHalfSpan_;
            interactionDragVolumeRevision_ = volume_.revision;
            interactionDragViewGeneration_ = interactionViewGeneration_;
            interactionDragUnitMm_ = interactionUnitMm_;
            interactionDragPosition_ = event->position();
            interactionDragPressedPosition_ = event->position();
            interactionDragSize_ = logicalSize;
            interactionDragFramebufferSize_ = framebufferSize;
            const double radiusUnits = interactionTrackballRadiusUnits_;
            const double projectionScale = interactionDragProjection_.x;
            const double pixelsPerUnit = framebufferSize.width() / (2.0 * projectionScale);
            interactionDragTrackballRadiusPixels_ = radiusUnits * pixelsPerUnit;
            const interaction::Vec2 renderedCenter{
                interactionDragBaseCameraCenter_.x + interactionDragPressedPan_.x,
                interactionDragBaseCameraCenter_.y + interactionDragPressedPan_.y};
            interactionDragProjectedCenter_ = projectedVolumeCenter(renderedCenter,
                interactionDragProjection_, framebufferSize);
            if (button == Qt::LeftButton) {
                const auto pressed = trackballPoint(framebufferPosition, interactionDragProjectedCenter_,
                                                     interactionDragTrackballRadiusPixels_);
                viewReady = pressed && std::hypot(pressed->x, pressed->y) <= 1.0;
                if (viewReady)
                    interactionDragPressedTrackball_ = *pressed;
            }
        }
    }
    if (!viewReady) {
        interactionDragSize_ = {};
        interactionDragFramebufferSize_ = {};
        QVulkanWindow::mousePressEvent(event);
        return;
    }
    interactionDragButton_ = button;
    interactionDragSourceButton_ = sourceButton;
    interactionMouseGrabbed_ = isExposed() && setMouseGrabEnabled(true);
    {
        QMutexLocker locker(&volumeMutex_);
        interactionActive_ = true;
        interactionDragging_ = true;
    }
    if (interactionQualityTimer_)
        interactionQualityTimer_->stop();
    event->accept();
    if (isExposed())
        requestUpdate();
}

void Volume3DCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)
        mousePressEvent(event);
    else
        QVulkanWindow::mouseDoubleClickEvent(event);
}

void Volume3DCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (interactionDragButton_ == Qt::NoButton) {
        QVulkanWindow::mouseMoveEvent(event);
        return;
    }
    event->accept();
    if (!event->buttons().testFlag(interactionDragSourceButton_)) {
        endInteractionDrag(interactionDragPosition_, true);
        return;
    }
    if (!updateInteractionDrag(event->position()))
        endInteractionDrag(interactionDragPosition_, true);
}

void Volume3DCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (interactionDragButton_ == Qt::NoButton || event->button() != interactionDragSourceButton_) {
        QVulkanWindow::mouseReleaseEvent(event);
        return;
    }
    event->accept();
    endInteractionDrag(event->position(), false);
}

bool Volume3DCanvas::updateInteractionDrag(QPointF position) {
    if (interactionDragButton_ == Qt::NoButton)
        return false;

    const auto framebufferPosition = framebufferPoint(position, interactionDragSize_,
                                                       interactionDragFramebufferSize_);
    if (!std::isfinite(framebufferPosition.x()) || !std::isfinite(framebufferPosition.y()))
        return false;
    if (interactionDragButton_ == Qt::RightButton) {
        const QPointF pressedPosition = framebufferPoint(interactionDragPressedPosition_, interactionDragSize_,
                                                          interactionDragFramebufferSize_);
        const double deltaX = framebufferPosition.x() - pressedPosition.x();
        const double deltaY = framebufferPosition.y() - pressedPosition.y();
        if (!std::isfinite(deltaX) || !std::isfinite(deltaY)) return true;
        bool changed = false;
        {
            QMutexLocker locker(&volumeMutex_);
            if ((volume_.snapshot.hasVolume() || volume_.device.source) &&
                volume_.revision == interactionDragVolumeRevision_ && interactionViewValid_ &&
                interactionDragViewGeneration_ == interactionViewGeneration_) {
                const double projectionX = interactionDragProjection_.x;
                const double projectionY = interactionDragProjection_.y;
                interactionPan_ = clampCameraPan({
                    interactionDragPressedPan_.x + 2.0 * deltaX / interactionDragFramebufferSize_.width() * projectionX,
                    interactionDragPressedPan_.y - 2.0 * deltaY / interactionDragFramebufferSize_.height() * projectionY},
                    interactionDragBaseCameraCenter_, {projectionX, projectionY},
                    interactionDragProjectedHalfSpan_);
                interactionDragPosition_ = position;
                changed = true;
            }
        }
        if (changed && isExposed())
            requestUpdate();
        return changed;
    }

    const auto current = trackballPoint(framebufferPosition, interactionDragProjectedCenter_,
                                        interactionDragTrackballRadiusPixels_);
    interactionDragPosition_ = position;
    if (!current) return true;

    bool changed = false;
    {
        QMutexLocker locker(&volumeMutex_);
        if ((volume_.snapshot.hasVolume() || volume_.device.source) &&
            volume_.revision == interactionDragVolumeRevision_ && interactionViewValid_ &&
            interactionDragViewGeneration_ == interactionViewGeneration_) {
            interaction::Geometry geometry;
            geometry.setMode(interaction::Mode::RotateVolume);
            if (const auto rotationDelta = geometry.trackballRotationBetween(
                    interaction::Plane::XY, interactionDragPressedTrackball_, *current)) {
                interactionRotation_ = *rotationDelta * interactionDragPressedRotation_;
                interactionPan_ = interactionDragPressedPan_;
            }
            changed = true;
        }
    }
    if (changed && isExposed())
        requestUpdate();
    return changed;
}

void Volume3DCanvas::endInteractionDrag(QPointF position, bool canceled) {
    if (interactionDragButton_ == Qt::NoButton)
        return;
    if (!canceled) {
        if (!updateInteractionDrag(position))
            canceled = true;
    }
    MprGesture gesture;
    bool hasMprGesture = false;
    if (!canceled && mprGestureHandler_ && interactionDragButton_ != Qt::NoButton) {
        QMutexLocker locker(&volumeMutex_);
        if (interactionDragVolumeRevision_ == volume_.revision && interactionViewValid_ &&
            interactionDragViewGeneration_ == interactionViewGeneration_ && interactionDragUnitMm_ > 0.0) {
            gesture.rotation = interactionDragButton_ == Qt::LeftButton;
            if (gesture.rotation) {
                gesture.rotationDelta = interactionRotation_ * interactionDragPressedRotation_.inverse();
                gesture.rotation = std::isfinite(gesture.rotationDelta.w) &&
                    std::isfinite(gesture.rotationDelta.vector.x) &&
                    std::isfinite(gesture.rotationDelta.vector.y) &&
                    std::isfinite(gesture.rotationDelta.vector.z) &&
                    !isIdentityRotation(gesture.rotationDelta);
            } else {
                gesture.translationMm = {
                    (interactionPan_.x - interactionDragPressedPan_.x) * interactionDragUnitMm_,
                    (interactionPan_.y - interactionDragPressedPan_.y) * interactionDragUnitMm_, 0.0};
                gesture.rotation = false;
                hasMprGesture = std::isfinite(gesture.translationMm.x) &&
                    std::isfinite(gesture.translationMm.y) &&
                    (std::abs(gesture.translationMm.x) > 1e-12 || std::abs(gesture.translationMm.y) > 1e-12);
            }
            if (gesture.rotation)
                hasMprGesture = true;
        }
    }
    const bool canRestoreTransient = canceled && [&] {
        QMutexLocker locker(&volumeMutex_);
        return interactionDragVolumeRevision_ == volume_.revision &&
            interactionDragViewGeneration_ == interactionViewGeneration_;
    }();
    interactionDragButton_ = Qt::NoButton;
    interactionDragSourceButton_ = Qt::NoButton;
    interactionDragSize_ = {};
    interactionDragFramebufferSize_ = {};
    interactionDragPressedPosition_ = {};
    interactionDragTrackballRadiusPixels_ = 0.0;
    interactionDragVolumeRevision_ = 0;
    interactionDragViewGeneration_ = 0;
    interactionDragUnitMm_ = 0.0;
    if (std::exchange(interactionMouseGrabbed_, false))
        setMouseGrabEnabled(false);
    {
        QMutexLocker locker(&volumeMutex_);
        if (canRestoreTransient) {
            interactionRotation_ = interactionDragPressedRotation_;
            interactionPan_ = interactionDragPressedPan_;
        }
        interactionActive_ = !canceled && !canRestoreTransient;
        interactionDragging_ = false;
    }
    if (interactionQualityTimer_) {
        if (canceled)
            interactionQualityTimer_->stop();
        else
            interactionQualityTimer_->start(120);
    }
    if (isExposed())
        requestUpdate();
    const bool committedToMpr = hasMprGesture && mprGestureHandler_ && mprGestureHandler_(gesture);
    if (hasMprGesture && mprGestureHandler_ && !committedToMpr) {
        QMutexLocker locker(&volumeMutex_);
        interactionRotation_ = interactionDragPressedRotation_;
        interactionPan_ = interactionDragPressedPan_;
        interactionActive_ = false;
        locker.unlock();
        if (interactionQualityTimer_)
            interactionQualityTimer_->stop();
        if (isExposed())
            requestUpdate();
    }
}

Volume3DCanvas::InteractionState Volume3DCanvas::interactionState() const {
    QMutexLocker locker(&volumeMutex_);
    const float renderScale = interactionDragging_ ? 0.25f : interactionActive_ ? 0.5f : 1.0f;
    const float sampleQuality = interactionDragging_ ? 0.35f : interactionActive_ ? 0.65f : 1.0f;
    return {interactionRotation_, interactionPan_, interactionZoom_, renderScale,
            sampleQuality, interactionDragging_, interactionActive_};
}

void Volume3DCanvas::resetInteractionStateLocked() noexcept {
    interactionRotation_ = {};
    interactionPan_ = {};
    interactionZoom_ = minVolume3DZoom;
    interactionViewValid_ = false;
    ++interactionViewGeneration_;
    interactionActive_ = false;
    interactionDragging_ = false;
}

void Volume3DCanvas::scheduleInteractionDragCancel() {
    QMetaObject::invokeMethod(this, [this] {
        bool staleDrag = false;
        {
            QMutexLocker locker(&volumeMutex_);
            staleDrag = interactionDragButton_ != Qt::NoButton &&
                (interactionDragVolumeRevision_ != volume_.revision || !interactionViewValid_ ||
                 interactionDragViewGeneration_ != interactionViewGeneration_);
        }
        if (staleDrag)
            endInteractionDrag(interactionDragPosition_, true);
    }, Qt::QueuedConnection);
}

void Volume3DCanvas::resetInteractionLocked() noexcept {
    QMutexLocker locker(&volumeMutex_);
    resetInteractionStateLocked();
}

bool Volume3DCanvas::configureCudaDevice(int ordinal) {
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (QThread::currentThread() != thread() || renderer_ || isExposed() || !vulkanInstance() ||
        !vulkanInstance()->isValid() || vulkanInstance()->apiVersion() < QVersionNumber(1, 1))
        return false;
    cudaInterop::DeviceId id;
    if (!cudaInterop::deviceId(ordinal, id))
        return false;

    auto* instance = vulkanInstance();
    auto* f = instance->functions();
    std::uint32_t count = 0;
    if (f->vkEnumeratePhysicalDevices(instance->vkInstance(), &count, nullptr) != VK_SUCCESS || !count)
        return false;
    QList<VkPhysicalDevice> devices;
    devices.resize(count);
    if (f->vkEnumeratePhysicalDevices(instance->vkInstance(), &count, devices.data()) != VK_SUCCESS ||
        count != static_cast<std::uint32_t>(availablePhysicalDevices().size()))
        return false;

    for (std::uint32_t i = 0; i < count; ++i) {
        const auto device = devices.at(i);
        if (!sameAdapter(instance, device, id))
            continue;
        std::uint32_t n = 0;
        if (f->vkEnumerateDeviceExtensionProperties(device, nullptr, &n, nullptr) != VK_SUCCESS || !n)
            return false;
        QList<VkExtensionProperties> extensions;
        extensions.resize(n);
        if (f->vkEnumerateDeviceExtensionProperties(device, nullptr, &n, extensions.data()) != VK_SUCCESS)
            return false;
        const auto has = [&](const char* name) {
            return std::any_of(extensions.cbegin(), extensions.cend(), [name](const VkExtensionProperties& p) {
                return std::strcmp(name, p.extensionName) == 0;
            });
        };
        if (!has(kExternalMemoryExtension) || !has(kExternalSemaphoreExtension) || !has(kBufferDeviceAddressExtension))
            continue;
        setPhysicalDeviceIndex(static_cast<int>(i));
        QByteArrayList enabledExtensions{kExternalMemoryExtension, kExternalSemaphoreExtension, kBufferDeviceAddressExtension};
        externalHostMemoryEnabled_ = has(kExternalMemoryHostExtension);
        if (externalHostMemoryEnabled_) enabledExtensions.append(kExternalMemoryHostExtension);
        memoryBudgetEnabled_ = has(kMemoryBudgetExtension);
        if (memoryBudgetEnabled_) enabledExtensions.append(kMemoryBudgetExtension);
        setDeviceExtensions(enabledExtensions);
        bufferAddressFeatures_ = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
        const auto queryFeatures = instanceProc<PFN_vkGetPhysicalDeviceFeatures2>(instance,
            "vkGetPhysicalDeviceFeatures2");
        if (!queryFeatures) return false;
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features.pNext = &bufferAddressFeatures_;
        queryFeatures(device, &features);
        if (!bufferAddressFeatures_.bufferDeviceAddress) return false;
        enabledBufferAddressFeatures_ = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
        enabledBufferAddressFeatures_.bufferDeviceAddress = VK_TRUE;
        externalHostProperties_ = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        if (has(kExternalMemoryHostExtension)) {
            VkPhysicalDeviceProperties2 externalProperties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            externalProperties.pNext = &externalHostProperties_;
            instance->functions()->vkGetPhysicalDeviceProperties2(device, &externalProperties);
        }
        setEnabledFeaturesModifier(QVulkanWindow::EnabledFeatures2Modifier([this](VkPhysicalDeviceFeatures2& enabled) {
            enabled.pNext = &enabledBufferAddressFeatures_;
        }));
        setFlags(flags() | QVulkanWindow::PersistentResources);
        cudaDeviceOrdinal_ = ordinal;
        return true;
    }
#else
    Q_UNUSED(ordinal);
#endif
    return false;
}

vg::app::SharedVolumeOutput Volume3DCanvas::createSharedOutput(std::uint64_t byteLength) {
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (QThread::currentThread() != thread() || !renderer_ || cudaDeviceOrdinal_ < 0 || !byteLength)
        return {};
    return renderer_->createSharedOutput(byteLength);
#else
    Q_UNUSED(byteLength);
    return {};
#endif
}

Volume3DCanvas::DeviceVolumeStatus Volume3DCanvas::setDeviceVolume(const vg::app::CudaVolume& source,
        float displayLow, float displayHigh, std::stop_token stop) {
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (QThread::currentThread() != thread() || !renderer_ || !isValid())
        return DeviceVolumeStatus::NotReady;
    if (stop.stop_requested())
        return DeviceVolumeStatus::Cancelled;
    if (!source || !std::isfinite(displayLow) || !std::isfinite(displayHigh) ||
        !std::isfinite(displayHigh - displayLow) || displayHigh <= displayLow)
        return DeviceVolumeStatus::InvalidVolume;

    DeviceState candidate{source, displayLow, displayHigh};
    std::uint64_t revision = 0;
    {
        QMutexLocker locker(&volumeMutex_);
        if (volumeChangeInProgress_ || volume_.snapshot.hasVolume() || volume_.device.source ||
            snapshotLease_.use_count() != 1)
            return DeviceVolumeStatus::Busy;
        volumeChangeInProgress_ = true;
        revision = volume_.revision + 1;
    }
    const auto status = renderer_->installDeviceVolume(candidate, revision, stop);
    {
        QMutexLocker locker(&volumeMutex_);
        if (status == DeviceVolumeStatus::Installed) {
            volume_.device = std::move(candidate);
            volume_.revision = revision;
            resetInteractionStateLocked();
        }
        volumeChangeInProgress_ = false;
    }
    if (status == DeviceVolumeStatus::Installed) {
        scheduleInteractionDragCancel();
        queueCanvasUpdate(this);
    }
    return status;
#else
    Q_UNUSED(source);
    Q_UNUSED(displayLow);
    Q_UNUSED(displayHigh);
    Q_UNUSED(stop);
    return DeviceVolumeStatus::Unsupported;
#endif
}

bool Volume3DCanvas::storeVolume(const vg::mpr::VolumeView& volume, const QByteArray* ownedBytes) {
    if (!vg::mpr::ValidateVolume(volume))
        return false;

    const std::size_t byteCount = volume.sizeX * volume.sizeY * volume.sizeZ *
                                  vg::imaging::ScalarTypeSize(volume.scalarType);
    if (byteCount > static_cast<std::size_t>(QByteArray::maxSize()))
        return false;
    const auto byteSize = static_cast<qsizetype>(byteCount);
    if (ownedBytes && (volume.data != ownedBytes->constData() || ownedBytes->size() != byteSize ||
                       volume.byteLength != byteCount))
        return false;

    Volume3DSnapshot replacement;
    try {
        // nullTerminated() shares normal storage and makes an owning copy only
        // when the input itself is a non-owning QByteArray::fromRawData wrapper.
        replacement.bytes_ = ownedBytes ? ownedBytes->nullTerminated()
                                        : QByteArray(static_cast<const char*>(volume.data), byteSize);
    } catch (const std::bad_alloc&) {
        return false;
    }
    replacement.metadata_ = volume;
    replacement.metadata_.data = nullptr;
    replacement.metadata_.byteLength = byteCount;

    DeviceState retired;
    {
        QMutexLocker locker(&volumeMutex_);
        if (volumeChangeInProgress_)
            return false;
        retired = std::exchange(volume_.device, DeviceState{});
        volume_.snapshot = std::move(replacement);
        display_ = {};
        resetInteractionStateLocked();
        ++volume_.revision;
    }
    scheduleInteractionDragCancel();
    queueCanvasUpdate(this);
    return true;
}

bool Volume3DCanvas::retireVolume() {
    if (QThread::currentThread() != thread())
        return false;

    {
        QMutexLocker locker(&volumeMutex_);
        if (volumeChangeInProgress_ || snapshotLease_.use_count() != 1)
            return false;
        volumeChangeInProgress_ = true;
    }

    // Don't hold the host mutex across Vulkan calls (which may log diagnostics).
    const bool retired = !renderer_ || renderer_->retireVolume();
    DeviceState oldSource;
    {
        QMutexLocker locker(&volumeMutex_);
        if (retired) {
            volume_.snapshot = {};
            oldSource = std::exchange(volume_.device, DeviceState{});
            display_ = {};
            resetInteractionStateLocked();
            ++volume_.revision;
        }
    }
    oldSource.source.reset(); // Never run the owning FDK deleter under volumeMutex_.
    {
        QMutexLocker locker(&volumeMutex_);
        volumeChangeInProgress_ = false;
    }
    if (retired) {
        scheduleInteractionDragCancel();
        queueCanvasUpdate(this); // Background redraw only; no resources left to retire.
    }
    return retired;
}

void Volume3DCanvas::clearVolume() {
    DeviceState retired;
    {
        QMutexLocker locker(&volumeMutex_);
        if (volumeChangeInProgress_)
            return;
        display_ = {};
        if (!volume_.snapshot.hasVolume() && !volume_.device.source)
            return;
        volume_.snapshot = {};
        retired = std::exchange(volume_.device, DeviceState{});
        resetInteractionStateLocked();
        ++volume_.revision;
    }
    scheduleInteractionDragCancel();
    queueCanvasUpdate(this);
}

bool Volume3DCanvas::hasVolume() const {
    QMutexLocker locker(&volumeMutex_);
    return volume_.snapshot.hasVolume() || static_cast<bool>(volume_.device.source);
}

Volume3DSnapshot Volume3DCanvas::volumeSnapshot() const {
    QMutexLocker locker(&volumeMutex_);
    if (volumeChangeInProgress_ || !volume_.snapshot.hasVolume())
        return {};
    auto snapshot = volume_.snapshot;
    snapshot.readLease_ = snapshotLease_;
    return snapshot;
}

Volume3DCanvas::VolumeState Volume3DCanvas::volumeState() const {
    QMutexLocker locker(&volumeMutex_);
    return volume_;
}

Volume3DCanvas::DisplayState Volume3DCanvas::displayState(std::optional<std::uint64_t> revision) const {
    QMutexLocker locker(&volumeMutex_);
    return revision == volume_.revision ? display_ : DisplayState{};
}

QVulkanWindowRenderer* Volume3DCanvas::createRenderer() {
    renderer_ = new Volume3DCanvasRenderer(*this, background_);
    return renderer_;
}
