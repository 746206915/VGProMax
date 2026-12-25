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
#include <vector>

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

// Start slightly oblique so the volume and its wireframe read as 3D instead of
// a flat head-on orthographic rectangle (a face-on box projects to a 2D square).
interaction::detail::Rotation defaultVolumeViewRotation() {
    return interaction::detail::Rotation::fromEulerDegrees({-18.0, 28.0, 0.0});
}

double wheelNotches(const QWheelEvent& event) {
    if (!event.pixelDelta().isNull())
        return event.pixelDelta().y() / touchpadPixelsPerNotch;
    return event.angleDelta().y() / angleUnitsPerNotch;
}

std::optional<interaction::Vec2> trackballPoint(QPointF position, QSize viewport) {
    if (viewport.isEmpty())
        return std::nullopt;
    const double width = viewport.width();
    const double height = viewport.height();
    const double radius = 0.5 * std::hypot(width, height);
    if (!(radius > 0.0) || !std::isfinite(radius))
        return std::nullopt;
    return interaction::VolumeTrackballPoint(
        {position.x() - 0.5 * width, 0.5 * height - position.y()}, {0.0, 0.0}, radius);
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

VkFormat volumeFormatFor(vg::imaging::ScalarType) noexcept {
    return VK_FORMAT_R32_SFLOAT;
}

std::size_t volumeFormatBytes(VkFormat) noexcept {
    return sizeof(float);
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

struct SliceFace {
    std::array<std::array<float, 4>, 4> corners;
    std::array<float, 4> color;
};
static_assert(sizeof(SliceFace) == 80);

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
        auto* floatDestination = static_cast<float*>(destination);
        for (std::size_t index = 0; index < count; ++index) {
            const double value = read(index);
            const float normalized = !std::isfinite(value) ? 0.0f
                : range == 0.0 ? (value == 0.0 ? 0.0f : 1.0f)
                               : static_cast<float>((value - low) / range);
            floatDestination[index] = normalized;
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

struct SharedStorage final : vg::app::VolumeResource {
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
    std::unique_ptr<cudaInterop::BufferMapping> mapping;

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
        functions = nullptr;
        device = VK_NULL_HANDLE;
    }

    void quarantine() noexcept {
        (void)mapping.release();
        host = nullptr;
        functions = nullptr;
        device = VK_NULL_HANDLE;
        buffer = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
        ready = VK_NULL_HANDLE;
        writable = VK_NULL_HANDLE;
        address = 0;
    }

    ~SharedStorage() {
        if (mapping && !mapping->drain()) {
            qCritical("Volume3DCanvas: shared volume CUDA work could not be drained; quarantining its resources.");
            quarantine();
            return;
        }
        mapping.reset();
        destroyVulkanResources();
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
          mapping(std::move(other.mapping)) {}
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

        VkClearValue clearValues[3]{};
        clearValues[0].color = clearColor_;
        clearValues[1].depthStencil = {1.0f, 0};
        clearValues[2].color = clearColor_;

        VkRenderPassBeginInfo pass{};
        pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        pass.renderPass = renderPass;
        pass.framebuffer = framebuffer;
        pass.renderArea.extent = {
            static_cast<std::uint32_t>(size.width()),
            static_cast<std::uint32_t>(size.height())};
        pass.clearValueCount = window_.sampleCountFlagBits() > VK_SAMPLE_COUNT_1_BIT ? 3u : 2u;
        pass.pClearValues = clearValues;

        functions_->vkCmdBeginRenderPass(commandBuffer, &pass, VK_SUBPASS_CONTENTS_INLINE);
        if (useVolume && pipeline_ && textureReady_ && !deviceLost_)
            drawVolume(commandBuffer, pass.renderArea);
        functions_->vkCmdEndRenderPass(commandBuffer);
        window_.frameReady();
    }

private:
    enum class BarrierResult { Failed, Complete, Uncertain };
    bool createBindings();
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
    void recordUpload(VkCommandBuffer commandBuffer, const VkExtent3D& extent);
    void syncVolume(VkCommandBuffer commandBuffer);
    void drawVolume(VkCommandBuffer commandBuffer, const VkRect2D& area);
    void drawRoi(VkCommandBuffer commandBuffer, const Camera& camera, const Camera& boxCamera,
                 const std::optional<roi::VolumePose>& pose, float width, float height);
    void drawSlicePlanes(VkCommandBuffer commandBuffer, const Camera& camera,
                         const std::array<Volume3DCanvas::SlicePlane, 3>& planes, float width, float height);
    void drawVolumeBorder(VkCommandBuffer commandBuffer, const Camera& camera, const Camera& boxCamera,
                          float width, float height);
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
    VkPipelineLayout slicePlaneLayout_ = VK_NULL_HANDLE;
    VkPipeline slicePlanePipeline_ = VK_NULL_HANDLE;
    roi::Lines roiLines_;
    VkImage texture_ = VK_NULL_HANDLE;
    VkDeviceMemory textureMemory_ = VK_NULL_HANDLE;
    VkImageView textureView_ = VK_NULL_HANDLE;
    VkBuffer sharedBuffer_ = VK_NULL_HANDLE;
    VkDeviceAddress sharedAddress_ = 0;
    VkDeviceSize sharedBytes_ = 0;
    vg::app::CudaVolumeRef sharedSource_;
    SharedStorage* sharedStorageBorrowed_ = nullptr;
    bool sharedSystemMemory_ = false;
    bool sharedNeedsReadyWait_ = false;
    VkSemaphore sharedReadySemaphore_ = VK_NULL_HANDLE;
    VkBuffer renderBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory renderMemory_ = VK_NULL_HANDLE;
    VkDeviceAddress renderAddress_ = 0;
    VkDeviceSize renderBytes_ = 0;
    VkBuffer stagingBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE;
    int stagingFrame_ = -1;
    VolumeFrame volumeFrame_{};
    std::optional<std::uint64_t> attemptedRevision_;
    bool textureReady_ = false;
    bool volumeBusy_ = false;
    bool deviceLost_ = false;
    VkFormat volumeFormat_ = VK_FORMAT_UNDEFINED;
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    std::unique_ptr<VulkanUpload> interopUpload_;
    std::unique_ptr<cudaInterop::Transfer> cudaTransfer_;
    bool interopQuarantined_ = false;
#endif
};

void Volume3DCanvasRenderer::initResources() {
    deviceLost_ = false;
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
    return true;
}

bool Volume3DCanvasRenderer::createRenderBuffer(VkDeviceSize byteLength) {
    if (renderBuffer_)
        return renderBytes_ == byteLength;
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = byteLength;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!checkVk(functions_->vkCreateBuffer(device_, &bufferInfo, nullptr, &renderBuffer_),
                 "create Host 3D rendering buffer"))
        return false;
    VkMemoryRequirements requirements{};
    functions_->vkGetBufferMemoryRequirements(device_, renderBuffer_, &requirements);
    VkMemoryAllocateFlagsInfo addressFlags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    addressFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    if (!allocateMemory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        renderMemory_, nullptr, &addressFlags))
        return false;
    if (!checkVk(functions_->vkBindBufferMemory(device_, renderBuffer_, renderMemory_, 0),
                 "bind Host 3D rendering buffer"))
        return false;
    renderAddress_ = getBufferDeviceAddress(renderBuffer_);
    if (!renderAddress_) return false;
    renderBytes_ = byteLength;
    return true;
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
    auto* storage = static_cast<SharedStorage*>(source->sharedStorage);
    if (!storage || storage->device != device_ || storage->buffer == VK_NULL_HANDLE || storage->address != source->vulkanDeviceAddress ||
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
    sharedStorageBorrowed_ = storage;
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

    auto fillOutput = [&](std::unique_ptr<SharedStorage> storage, const HANDLE writableHandle,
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
        output.waitWritable = [mapping = storage->mapping.get()] { return mapping && mapping->waitWritable(); };
        auto* storagePtr = storage.get();
        output.signalReady = [storagePtr] {
            if (!storagePtr->mapping || !storagePtr->mapping->signalReady()) return false;
            storagePtr->readyPending.store(true, std::memory_order_release);
            return true;
        };
        output.owner = std::move(storage);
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
                                auto storage = std::make_unique<SharedStorage>();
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
                                storage->mapping = std::move(mapping);
                                const auto barrier = submitBufferBarrier(buffer, bufferBytes,
                                    window_.graphicsQueueFamilyIndex(), VK_QUEUE_FAMILY_EXTERNAL,
                                    VK_NULL_HANDLE, writable, 0, 0);
                                if (barrier == BarrierResult::Uncertain) {
                                    deviceLost_ = true;
                                    (void)storage.release();
                                    return {};
                                } else if (barrier == BarrierResult::Failed) {
                                    storage.reset();
                                } else {
                                    return fillOutput(std::move(storage), writableHandle.value, readyHandle.value);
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
    auto storage = std::make_unique<SharedStorage>();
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
    storage->mapping = std::move(mapping);
    const auto barrier = submitBufferBarrier(buffer, bufferBytes, VK_QUEUE_FAMILY_IGNORED,
        VK_QUEUE_FAMILY_IGNORED, VK_NULL_HANDLE, writable, 0, 0, true);
    if (barrier != BarrierResult::Complete) {
        if (barrier == BarrierResult::Uncertain) {
            deviceLost_ = true;
            (void)storage.release();
        }
        return {};
    }
    return fillOutput(std::move(storage), writableHandle.value, readyHandle.value);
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

void Volume3DCanvasRenderer::initSwapChainResources() {
    if (!pipelineLayout_)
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
        multisample.rasterizationSamples = window_.sampleCountFlagBits();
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
        info.renderPass = window_.defaultRenderPass();
        if (!checkVk(functions_->vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_),
                     "create volume graphics pipeline")) {
            functions_->vkDestroyPipeline(device_, pipeline_, nullptr);
            pipeline_ = VK_NULL_HANDLE;
        }
        const VkPushConstantRange faceRange{kCameraStages, 0, sizeof(SliceFace)};
        VkPipelineLayoutCreateInfo faceLayout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        faceLayout.pushConstantRangeCount = 1;
        faceLayout.pPushConstantRanges = &faceRange;
        const auto faceVertex = createShader(kSlicePlaneVertex, sizeof(kSlicePlaneVertex));
        const auto faceFragment = createShader(kSlicePlaneFragment, sizeof(kSlicePlaneFragment));
        if (faceVertex && faceFragment &&
            checkVk(functions_->vkCreatePipelineLayout(device_, &faceLayout, nullptr, &slicePlaneLayout_),
                    "create slice plane pipeline layout")) {
            stages[0].module = faceVertex;
            stages[1].module = faceFragment;
            info.layout = slicePlaneLayout_;
            checkVk(functions_->vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr,
                    &slicePlanePipeline_), "create slice plane graphics pipeline");
        }
        functions_->vkDestroyShaderModule(device_, faceFragment, nullptr);
        functions_->vkDestroyShaderModule(device_, faceVertex, nullptr);
    }
    functions_->vkDestroyShaderModule(device_, fragment, nullptr);
    functions_->vkDestroyShaderModule(device_, vertex, nullptr);
    if (pipeline_ && !roiLines_.create(*functions_, device_, window_.defaultRenderPass(), window_.sampleCountFlagBits()))
        qWarning("Volume3DCanvas: could not create the reconstruction ROI overlay pipeline.");
}

void Volume3DCanvasRenderer::releaseSwapChainResources() {
    // QVulkanWindow has drained its device before invoking the release hooks.
    if (!functions_)
        return;
    destroyStaging();
    roiLines_.release(*functions_, device_);
    functions_->vkDestroyPipeline(device_, slicePlanePipeline_, nullptr);
    functions_->vkDestroyPipelineLayout(device_, slicePlaneLayout_, nullptr);
    slicePlanePipeline_ = VK_NULL_HANDLE;
    slicePlaneLayout_ = VK_NULL_HANDLE;
    if (pipeline_)
        functions_->vkDestroyPipeline(device_, pipeline_, nullptr);
    pipeline_ = VK_NULL_HANDLE;
}

void Volume3DCanvasRenderer::releaseResources() {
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
        if (sharedStorageBorrowed_ && sharedStorageBorrowed_->mapping && !sharedStorageBorrowed_->mapping->drain()) {
            qCritical("Volume3DCanvas: CUDA did not drain before Vulkan teardown; quarantining shared storage.");
            sharedStorageBorrowed_->quarantine();
            interopQuarantined_ = true;
        } else if (sharedStorageBorrowed_) {
            // Other application-side volume tokens may outlive this Vulkan
            // device. Destroy its objects here while the device is still valid;
            // keep only their CUDA mapping and host allocation alive.
            sharedStorageBorrowed_->destroyVulkanResources();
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
        functions_->vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
    }
    pipelineLayout_ = VK_NULL_HANDLE;
    descriptorLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    descriptorPool_ = VK_NULL_HANDLE;
    descriptorSet_ = VK_NULL_HANDLE;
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
    const std::size_t sourceBytesPerVoxel = vg::imaging::ScalarTypeSize(volume.scalarType);
    const std::size_t count = volume.byteLength / sourceBytesPerVoxel;
    if (count > std::numeric_limits<std::size_t>::max() / sizeof(float)) {
        qWarning("Volume3DCanvas: host volume byte count exceeds addressable memory.");
        return;
    }
    if (!makeCamera(volume, volumeFrame_)) {
        qWarning("Volume3DCanvas: physical volume extents exceed the precision of the ray caster.");
        return;
    }

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * sizeof(float);
    if (bytes > std::numeric_limits<VkDeviceSize>::max() - 3) {
        qWarning("Volume3DCanvas: host volume render buffer size overflows Vulkan limits.");
        return;
    }
    const VkDeviceSize bufferBytes = (bytes + 3) & ~VkDeviceSize{3};
    if (!createRenderBuffer(bufferBytes)) {
        return;
    }
    void* mapped = nullptr;
    if (!checkVk(functions_->vkMapMemory(device_, renderMemory_, 0, VK_WHOLE_SIZE, 0, &mapped),
                 "map host volume render buffer"))
        return;
    writeTexture(volume, count, mapped);
    if (bufferBytes > bytes)
        std::memset(static_cast<std::uint8_t*>(mapped) + bytes, 0,
                    static_cast<std::size_t>(bufferBytes - bytes));
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = renderMemory_;
    range.size = VK_WHOLE_SIZE;
    const auto status = functions_->vkFlushMappedMemoryRanges(device_, 1, &range);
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
    volumeFrame_.camera.volumeInfo = {static_cast<std::uint32_t>(volume.sizeX),
        static_cast<std::uint32_t>(volume.sizeY), static_cast<std::uint32_t>(volume.sizeZ), 0u};
    volumeFrame_.camera.volumeAddress = {static_cast<std::uint32_t>(renderAddress_),
        static_cast<std::uint32_t>(renderAddress_ >> 32)};
    volumeFrame_.camera.window = {0.0f, 1.0f, 0.0f, 0.0f};
    textureReady_ = true;
}

void Volume3DCanvasRenderer::drawVolume(VkCommandBuffer commandBuffer, const VkRect2D& area) {
    const float width = static_cast<float>(area.extent.width);
    const float height = static_cast<float>(area.extent.height);
    const float aspect = width / height;
    const auto display = window_.displayState(attemptedRevision_);
    const auto interactionState = window_.interactionState();
    const auto& original = volumeFrame_.camera;
    Camera fitted = original;
    if (display.pose && !applyDisplayPose(fitted, volumeFrame_, *display.pose))
        return;
    // The wireframe/ROI box is fixed in world space; keep its unrotated basis
    // so interaction rotation changes only the projection, not the box itself.
    const Camera boxCamera = fitted;
    applyInteractionRotation(fitted, interactionState.rotation);
    fitted.projection[0] = std::max(projectedHalfSpan(fitted, 0),
                                    projectedHalfSpan(fitted, 1) * aspect) * 1.1f;
    fitted.projection[1] = fitted.projection[0] / aspect;
    fitted.projection[2] = projectedHalfSpan(fitted, 2) + 1e-4f;
    fitted.projection[3] = 2.0f * fitted.projection[2];
    const auto& roiPose = display.roiPose ? display.roiPose : display.pose;
    if (display.showReconstructionRoi && roiPose && roiPose->halfLengthsMm) {
        const std::array halfLengths{
            (*roiPose->halfLengthsMm)[0] / volumeFrame_.unitMm,
            (*roiPose->halfLengthsMm)[1] / volumeFrame_.unitMm,
            (*roiPose->halfLengthsMm)[2] / volumeFrame_.unitMm};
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
    const bool volumeFitsView = std::abs(fitted.center[0]) <= fitted.projection[0] + projectedHalfSpan(fitted, 0) &&
                                std::abs(fitted.center[1]) <= fitted.projection[1] + projectedHalfSpan(fitted, 1);
    fitted.projection[0] = static_cast<float>(fitted.projection[0] / interactionState.zoom);
    fitted.projection[1] = static_cast<float>(fitted.projection[1] / interactionState.zoom);

    // Manual low/high window on top of the volume's native display domain. For
    // CUDA Float32 volumes the base domain is the raw intensity range; otherwise
    // values are already normalized to [0, 1], so the base is the unit range.
    if (display.transferWindow) {
        const auto& base = volumeFrame_.camera.window;
        const float baseLow = base[2] != 0.0f ? base[0] : 0.0f;
        const float baseSpan = base[2] != 0.0f ? base[1] : 1.0f;
        const float low = std::clamp((*display.transferWindow)[0], 0.0f, 1.0f);
        const float high = std::clamp((*display.transferWindow)[1], low, 1.0f);
        const float span = std::max(high - low, 1e-4f);
        fitted.window = {baseLow + low * baseSpan, span * baseSpan, 1.0f, 0.0f};
    }

    VkViewport viewport{0.0f, 0.0f, width, height, 0.0f, 1.0f};
    functions_->vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    functions_->vkCmdSetScissor(commandBuffer, 0, 1, &area);
    functions_->vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    if (volumeFitsView) {
        functions_->vkCmdPushConstants(commandBuffer, pipelineLayout_, kCameraStages, 0, sizeof(fitted), &fitted);
        functions_->vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    }
    if (display.showVolumeBorder) drawVolumeBorder(commandBuffer, fitted, boxCamera, width, height);
    if (display.showSlicePlanes) drawSlicePlanes(commandBuffer, fitted, display.slicePlanes, width, height);
    if (display.showReconstructionRoi) drawRoi(commandBuffer, fitted, boxCamera, roiPose, width, height);
}

void Volume3DCanvasRenderer::drawVolumeBorder(VkCommandBuffer commandBuffer, const Camera& camera,
                                              const Camera& boxCamera, float width, float height) {
    // Wireframe of the whole volume: the camera axes already carry the half
    // extent in w, so this box follows the data bounds under any rotation.
    const auto halfAxis = [](const std::array<float, 4>& axis) {
        return roi::Vec3{axis[0], axis[1], axis[2]} * axis[3];
    };
    const auto corners = roi::boxCorners({halfAxis(boxCamera.axisX), halfAxis(boxCamera.axisY),
                                          halfAxis(boxCamera.axisZ)});
    const auto pixel = [&](roi::Vec3 offset) -> roi::Vec2 {
        const double x = roi::Dot(offset, {camera.axisX[0], camera.axisX[1], camera.axisX[2]});
        const double y = roi::Dot(offset, {camera.axisY[0], camera.axisY[1], camera.axisY[2]});
        return {0.5 * width * (1.0 + (x + camera.center[0]) / camera.projection[0]),
                0.5 * height * (1.0 - (y + camera.center[1]) / camera.projection[1])};
    };
    const roi::ClipRect clip{0.0f, 0.0f, width, height};
    std::array<roi::Segment, roi::BoxEdges.size()> segments;
    std::size_t count = 0;
    for (const auto& [first, second] : roi::BoxEdges)
        if (const auto segment = roi::screenSegment(pixel(corners[first]), pixel(corners[second]), clip))
            segments[count++] = *segment;
    roiLines_.draw(*functions_, commandBuffer, width, height, clip, std::span(segments).first(count));
}

void Volume3DCanvasRenderer::drawSlicePlanes(VkCommandBuffer commandBuffer, const Camera& camera,
    const std::array<Volume3DCanvas::SlicePlane, 3>& planes, float width, float height) {
    if (!slicePlanePipeline_) return;
    struct ProjectedFace {
        SliceFace push;
        double depth;
    };
    std::vector<ProjectedFace> faces;
    faces.reserve(18);
    const auto& original = volumeFrame_.camera;
    const auto transform = [&](roi::Vec3 point) {
        const auto relative = (point - volumeFrame_.centerMm) * (1.0 / volumeFrame_.unitMm);
        const auto component = [&](const std::array<float, 4>& axis) {
            return roi::Dot(relative, {axis[0], axis[1], axis[2]});
        };
        Q_UNUSED(original);
        return roi::Vec3{component(camera.axisX), component(camera.axisY), component(camera.axisZ)};
    };
    const auto addFace = [&](roi::Vec3 center, roi::Vec3 halfU, roi::Vec3 halfV, const QColor& color) {
        ProjectedFace face{};
        face.push.color = {color.redF(), color.greenF(), color.blueF(), 1.0f};
        for (std::size_t corner = 0; corner < 4; ++corner) {
            const auto point = transform(center + halfU * (corner & 1 ? 1.0 : -1.0)
                + halfV * (corner & 2 ? 1.0 : -1.0));
            face.depth += point.z * 0.25;
            face.push.corners[corner] = {
                static_cast<float>((point.x + camera.center[0]) / camera.projection[0]),
                static_cast<float>(-(point.y + camera.center[1]) / camera.projection[1]), 0.0f, 0.0f};
        }
        // Keep a plane visible when the camera looks exactly along its edge.
        auto& corners = face.push.corners;
        const double ux = (corners[1][0] - corners[0][0]) * width;
        const double uy = (corners[1][1] - corners[0][1]) * height;
        const double vx = (corners[2][0] - corners[0][0]) * width;
        const double vy = (corners[2][1] - corners[0][1]) * height;
        if (std::abs(ux * vy - uy * vx) < 1.0) {
            std::size_t first = 0, second = 0;
            double longest = 0.0;
            for (std::size_t a = 0; a < 4; ++a) {
                for (std::size_t b = a + 1; b < 4; ++b) {
                    const double length = std::hypot((corners[b][0] - corners[a][0]) * width,
                        (corners[b][1] - corners[a][1]) * height);
                    if (length > longest) { first = a; second = b; longest = length; }
                }
            }
            if (longest < 1e-4) return;
            const auto start = corners[first], end = corners[second];
            const float dx = static_cast<float>(-(end[1] - start[1]) * height / longest * 1.5 / width);
            const float dy = static_cast<float>((end[0] - start[0]) * width / longest * 1.5 / height);
            corners = {{{start[0] - dx, start[1] - dy, 0, 0}, {end[0] - dx, end[1] - dy, 0, 0},
                        {start[0] + dx, start[1] + dy, 0, 0}, {end[0] + dx, end[1] + dy, 0, 0}}};
        }
        faces.push_back(face);
    };
    for (const auto& plane : planes) {
        if (!(plane.halfWidthMm > 0.0 && plane.halfHeightMm > 0.0)) continue;
        const auto u = plane.columnAxis * plane.halfWidthMm;
        const auto v = plane.rowAxis * plane.halfHeightMm;
        const auto n = roi::Cross(plane.columnAxis, plane.rowAxis) * plane.halfThicknessMm;
        if (plane.halfThicknessMm == 0.0) {
            addFace(plane.centerMm, u, v, plane.color);
            continue;
        }
        for (const double sign : {-1.0, 1.0}) {
            addFace(plane.centerMm + n * sign, u, v, plane.color);
            addFace(plane.centerMm + u * sign, v, n, plane.color);
            addFace(plane.centerMm + v * sign, u, n, plane.color);
        }
    }
    std::stable_sort(faces.begin(), faces.end(), [](const auto& first, const auto& second) {
        return first.depth < second.depth;
    });
    functions_->vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, slicePlanePipeline_);
    for (const auto& face : faces) {
        functions_->vkCmdPushConstants(commandBuffer, slicePlaneLayout_, kCameraStages, 0, sizeof(face.push), &face.push);
        functions_->vkCmdDraw(commandBuffer, 6, 1, 0, 0);
    }
}

void Volume3DCanvasRenderer::drawRoi(VkCommandBuffer commandBuffer, const Camera& camera,
                                     const Camera& boxCamera, const std::optional<roi::VolumePose>& pose,
                                     float width, float height) {
    const auto halfAxis = [&](std::size_t index, const std::array<float, 4>& axis) {
        const double halfLength = pose && pose->halfLengthsMm
            ? (*pose->halfLengthsMm)[index] / volumeFrame_.unitMm : axis[3];
        return roi::Vec3{axis[0], axis[1], axis[2]} * halfLength;
    };
    const auto corners = roi::boxCorners({halfAxis(0, boxCamera.axisX), halfAxis(1, boxCamera.axisY),
                                          halfAxis(2, boxCamera.axisZ)});
    const auto pixel = [&](roi::Vec3 offset) -> roi::Vec2 {
        const double x = roi::Dot(offset, {camera.axisX[0], camera.axisX[1], camera.axisX[2]});
        const double y = roi::Dot(offset, {camera.axisY[0], camera.axisY[1], camera.axisY[2]});
        return {0.5 * width * (1.0 + (x + camera.center[0]) / camera.projection[0]),
                0.5 * height * (1.0 - (y + camera.center[1]) / camera.projection[1])};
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
    if (sharedStorageBorrowed_ && sharedBuffer_ && result == VK_SUCCESS) {
        const bool systemMemory = sharedStorageBorrowed_->systemMemory;
        const auto barrier = submitBufferBarrier(sharedBuffer_, sharedBytes_, window_.graphicsQueueFamilyIndex(),
            systemMemory ? VK_QUEUE_FAMILY_IGNORED : VK_QUEUE_FAMILY_EXTERNAL,
            VK_NULL_HANDLE, sharedStorageBorrowed_->writable, VK_ACCESS_SHADER_READ_BIT,
            0, systemMemory);
        if (barrier != BarrierResult::Complete) {
            if (barrier == BarrierResult::Uncertain) {
                deviceLost_ = true;
                interopQuarantined_ = true;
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
    sharedStorageBorrowed_ = nullptr;
    sharedReadySemaphore_ = VK_NULL_HANDLE;
    sharedBuffer_ = VK_NULL_HANDLE;
    sharedAddress_ = 0;
    sharedBytes_ = 0;
    sharedSource_.reset();
    sharedStorageBorrowed_ = nullptr;
    sharedSystemMemory_ = false;
    sharedNeedsReadyWait_ = false;
    textureReady_ = false;
    volumeFrame_ = {};
}

Volume3DSnapshot& Volume3DSnapshot::operator=(Volume3DSnapshot other) noexcept {
    bytes_.swap(other.bytes_);
    std::swap(metadata_, other.metadata_);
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
    : background_(background.isValid() ? std::move(background) : QColor(18, 18, 18)) {
    interactionRotation_ = defaultVolumeViewRotation();
    setVulkanInstance(instance);
    setMinimumSize(QSize(180, 140));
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
    if (pose && (!roi::validPose(*pose) || !pose->halfLengthsMm)) return;
    {
        QMutexLocker locker(&volumeMutex_);
        display_.pose = pose;
        display_.roiPose = std::move(pose);
        display_.showReconstructionRoi = showReconstructionRoi;
    }
    queueCanvasUpdate(this);
}

void Volume3DCanvas::setSlicePlanes(const std::array<SlicePlane, 3>& planes) {
    for (const auto& plane : planes) {
        if (plane.halfWidthMm == 0.0 && plane.halfHeightMm == 0.0) continue;
        if (!roi::validPose({plane.centerMm, {plane.columnAxis, plane.rowAxis,
                roi::Cross(plane.columnAxis, plane.rowAxis)}}) ||
            !(plane.halfWidthMm > 0.0 && std::isfinite(plane.halfWidthMm)) ||
            !(plane.halfHeightMm > 0.0 && std::isfinite(plane.halfHeightMm)) ||
            !(plane.halfThicknessMm >= 0.0 && std::isfinite(plane.halfThicknessMm)) ||
            !plane.color.isValid()) return;
    }
    {
        QMutexLocker locker(&volumeMutex_);
        display_.slicePlanes = planes;
    }
    queueCanvasUpdate(this);
}

void Volume3DCanvas::setShowSlicePlanes(bool show) {
    {
        QMutexLocker locker(&volumeMutex_);
        display_.showSlicePlanes = show;
    }
    queueCanvasUpdate(this);
}

void Volume3DCanvas::setShowVolumeBorder(bool show) {
    {
        QMutexLocker locker(&volumeMutex_);
        display_.showVolumeBorder = show;
    }
    queueCanvasUpdate(this);
}

void Volume3DCanvas::setTransferWindow(float lowNormalized, float highNormalized) {
    if (!(std::isfinite(lowNormalized) && std::isfinite(highNormalized)))
        return;
    if (lowNormalized > highNormalized)
        std::swap(lowNormalized, highNormalized);
    lowNormalized = std::clamp(lowNormalized, 0.0f, 1.0f);
    highNormalized = std::clamp(highNormalized, lowNormalized, 1.0f);
    if (highNormalized - lowNormalized < 1e-4f)
        highNormalized = std::min(1.0f, lowNormalized + 1e-4f);
    {
        QMutexLocker locker(&volumeMutex_);
        display_.transferWindow = std::array<float, 2>{lowNormalized, highNormalized};
    }
    queueCanvasUpdate(this);
}

void Volume3DCanvas::setReconstructionRoi(std::optional<roi::VolumePose> pose, bool showReconstructionRoi) {
    if (pose && (!roi::validPose(*pose) || !pose->halfLengthsMm)) return;
    {
        QMutexLocker locker(&volumeMutex_);
        display_.roiPose = std::move(pose);
        display_.showReconstructionRoi = showReconstructionRoi;
    }
    queueCanvasUpdate(this);
}

bool Volume3DCanvas::event(QEvent* event) {
    switch (event->type()) {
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
    const double notches = wheelNotches(*event);
    if (event->modifiers() != Qt::NoModifier || notches == 0.0 ||
        !(position.x() >= 0.0 && position.x() < logicalSize.width() &&
          position.y() >= 0.0 && position.y() < logicalSize.height())) {
        QVulkanWindow::wheelEvent(event);
        return;
    }

    bool changed = false;
    {
        QMutexLocker locker(&volumeMutex_);
        if (volume_.snapshot.hasVolume() || volume_.device.source) {
            const double current = interactionZoom_;
            const double factor = std::pow(volume3DZoomPerNotch,
                                           std::clamp(notches, -64.0, 64.0));
            const double target = std::clamp(current * factor,
                                             minVolume3DZoom, maxVolume3DZoom);
            if (target != current) {
                interactionZoom_ = target;
                changed = true;
            }
        }
    }
    if (!changed) {
        QVulkanWindow::wheelEvent(event);
        return;
    }
    event->accept();
    if (isExposed())
        requestUpdate();
}

void Volume3DCanvas::mousePressEvent(QMouseEvent* event) {
    if (interactionDragButton_ != Qt::NoButton) {
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton || !hasVolume() || size().isEmpty()) {
        QVulkanWindow::mousePressEvent(event);
        return;
    }

    interactionDragButton_ = event->button();
    interactionDragPosition_ = event->position();
    interactionDragSize_ = size();
    interactionMouseGrabbed_ = isExposed() && setMouseGrabEnabled(true);
    event->accept();
}

void Volume3DCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton)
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
    if (!event->buttons().testFlag(interactionDragButton_)) {
        endInteractionDrag(interactionDragPosition_, true);
        return;
    }
    if (!updateInteractionDrag(event->position()))
        endInteractionDrag(interactionDragPosition_, true);
}

void Volume3DCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (interactionDragButton_ == Qt::NoButton || event->button() != interactionDragButton_) {
        QVulkanWindow::mouseReleaseEvent(event);
        return;
    }
    event->accept();
    endInteractionDrag(event->position(), false);
}

bool Volume3DCanvas::updateInteractionDrag(QPointF position) {
    if (interactionDragButton_ == Qt::NoButton)
        return false;
    const auto previous = trackballPoint(interactionDragPosition_, interactionDragSize_);
    const auto current = trackballPoint(position, interactionDragSize_);
    interactionDragPosition_ = position;
    if (!previous || !current)
        return true;

    bool changed = false;
    {
        QMutexLocker locker(&volumeMutex_);
        if (volume_.snapshot.hasVolume() || volume_.device.source) {
            interaction::Geometry geometry;
            geometry.setMode(interaction::Mode::RotateVolume);
            if (const auto delta = geometry.trackballRotationBetween(interaction::Plane::XY, *previous, *current)) {
                interactionRotation_ = *delta * interactionRotation_;
                changed = true;
            }
        }
    }
    if (changed && isExposed())
        requestUpdate();
    return true;
}

void Volume3DCanvas::endInteractionDrag(QPointF position, bool canceled) {
    if (interactionDragButton_ == Qt::NoButton)
        return;
    if (!canceled)
        updateInteractionDrag(position);
    interactionDragButton_ = Qt::NoButton;
    interactionDragSize_ = {};
    if (std::exchange(interactionMouseGrabbed_, false))
        setMouseGrabEnabled(false);
}

Volume3DCanvas::InteractionState Volume3DCanvas::interactionState() const {
    QMutexLocker locker(&volumeMutex_);
    return {interactionRotation_, interactionZoom_};
}

void Volume3DCanvas::resetInteractionLocked() noexcept {
    QMutexLocker locker(&volumeMutex_);
    interactionRotation_ = defaultVolumeViewRotation();
    interactionZoom_ = minVolume3DZoom;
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

Volume3DCanvas::DeviceVolumeStatus Volume3DCanvas::setDeviceVolume(vg::app::CudaVolumeRef source,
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
        if (volumeChangeInProgress_ || volume_.snapshot.hasVolume() || volume_.device.source)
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
            interactionRotation_ = defaultVolumeViewRotation();
            interactionZoom_ = minVolume3DZoom;
        }
        volumeChangeInProgress_ = false;
    }
    if (status == DeviceVolumeStatus::Installed)
        queueCanvasUpdate(this);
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
        interactionRotation_ = defaultVolumeViewRotation();
        interactionZoom_ = minVolume3DZoom;
        ++volume_.revision;
    }
    queueCanvasUpdate(this);
    return true;
}

bool Volume3DCanvas::retireVolume() {
    if (QThread::currentThread() != thread())
        return false;

    {
        QMutexLocker locker(&volumeMutex_);
        if (volumeChangeInProgress_)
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
            interactionRotation_ = defaultVolumeViewRotation();
            interactionZoom_ = minVolume3DZoom;
            ++volume_.revision;
        }
    }
    oldSource.source.reset(); // Never run the owning FDK deleter under volumeMutex_.
    {
        QMutexLocker locker(&volumeMutex_);
        volumeChangeInProgress_ = false;
    }
    if (retired)
        queueCanvasUpdate(this); // Background redraw only; no resources left to retire.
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
        interactionRotation_ = defaultVolumeViewRotation();
        interactionZoom_ = minVolume3DZoom;
        ++volume_.revision;
    }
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
