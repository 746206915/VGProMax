#include "Volume3DCanvas.h"
#include "Volume3DCudaInterop.h"
#include "Volume3DCanvasShaders.h"
#include "../reconstruction/ReconstructionRoiLines.h"

#include "../../imaging/ScalarType.h"

#include <QDebug>
#include <QMetaObject>
#include <QMutexLocker>
#include <QScopedValueRollback>
#include <QSize>
#include <QThread>
#include <QVersionNumber>
#include <QVulkanFunctions>
#include <QWindow>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <utility>

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
#include <windows.h>
#endif

namespace {

namespace roi = vg::reconstruction_roi;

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
};
static_assert(sizeof(Camera) == 96 && offsetof(Camera, projection) == 48 && offsetof(Camera, center) == 80);
constexpr VkShaderStageFlags kCameraStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

struct VolumeFrame {
    Camera camera;
    roi::Vec3 centerMm;
    double unitMm = 0.0;
};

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
        if (useVolume && stagingBuffer_)
            window_.requestUpdate();
    }

private:
    bool createBindings();
    bool allocateVolumeDescriptor();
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
    void drawRoi(VkCommandBuffer commandBuffer, const Camera& camera,
                 const std::optional<roi::VolumePose>& pose, float width, float height);
    bool releaseVolumeAfterIdle();
    void destroyStaging();
    void destroyTexture();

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
    roi::Lines roiLines_;
    VkImage texture_ = VK_NULL_HANDLE;
    VkDeviceMemory textureMemory_ = VK_NULL_HANDLE;
    VkImageView textureView_ = VK_NULL_HANDLE;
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
    VkDescriptorSetLayoutBinding binding{};
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo descriptorInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    descriptorInfo.bindingCount = 1;
    descriptorInfo.pBindings = &binding;
    if (!checkVk(functions_->vkCreateDescriptorSetLayout(device_, &descriptorInfo, nullptr, &descriptorLayout_),
                 "create volume descriptor layout")) {
        descriptorLayout_ = VK_NULL_HANDLE;
        return false;
    }

    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_NEAREST;
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!checkVk(functions_->vkCreateSampler(device_, &samplerInfo, nullptr, &sampler_),
                 "create volume sampler")) {
        sampler_ = VK_NULL_HANDLE;
        return false;
    }

    VkPushConstantRange cameraRange{kCameraStages, 0, sizeof(Camera)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &descriptorLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &cameraRange;
    if (!checkVk(functions_->vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_),
                 "create volume pipeline layout")) {
        pipelineLayout_ = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool Volume3DCanvasRenderer::allocateVolumeDescriptor() {
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (!checkVk(functions_->vkCreateDescriptorPool(device_, &poolInfo, nullptr, &pool),
                 "create volume descriptor pool"))
        return false;
    descriptorPool_ = pool;

    VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    setInfo.descriptorPool = descriptorPool_;
    setInfo.descriptorSetCount = 1;
    setInfo.pSetLayouts = &descriptorLayout_;
    return checkVk(functions_->vkAllocateDescriptorSets(device_, &setInfo, &descriptorSet_),
                   "allocate volume descriptor set");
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
#endif
        destroyTexture();
        functions_->vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        functions_->vkDestroyDescriptorSetLayout(device_, descriptorLayout_, nullptr);
        functions_->vkDestroySampler(device_, sampler_, nullptr);
    }
    pipelineLayout_ = VK_NULL_HANDLE;
    descriptorLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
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
    VkDescriptorImageInfo imageInfo{sampler_, textureView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = descriptorSet_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &imageInfo;
    functions_->vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
DeviceStatus Volume3DCanvasRenderer::installDeviceVolume(const Volume3DCanvas::DeviceState& state,
                                                         std::uint64_t revision, std::stop_token stop) {
    if (volumeBusy_ || texture_ || interopQuarantined_)
        return DeviceStatus::Busy;
    if (!functions_ || !pipeline_ || deviceLost_)
        return DeviceStatus::NotReady;
    const QScopedValueRollback guard(volumeBusy_, true);
    const auto status = loadDeviceTexture(state, stop);
    if (status == DeviceStatus::Installed)
        attemptedRevision_ = revision;
    return status;
}

DeviceStatus Volume3DCanvasRenderer::loadDeviceTexture(const Volume3DCanvas::DeviceState& state,
                                                       std::stop_token stop) {
    if (stop.stop_requested())
        return DeviceStatus::Cancelled;
    const auto* source = state.source.view();
    vg::mpr::VolumeView geometry;
    VolumeFrame frame{};
    if (!source || !cudaGeometry(*source, geometry) || !makeCamera(geometry, frame))
        return DeviceStatus::InvalidVolume;
    const VkFormat format = volumeFormatFor(source->scalarType);
    const auto instance = window_.vulkanInstance();
    const auto physical = window_.physicalDevice();
    cudaInterop::DeviceId id;
    if (!cudaInterop::deviceId(source->deviceOrdinal, id))
        return DeviceStatus::Unsupported;
    if (!sameAdapter(instance, physical, id)) {
        qWarning("Volume3DCanvas: CUDA and Vulkan adapters differ; no cross-adapter 3D volume transfer.");
        return DeviceStatus::WrongAdapter;
    }

    const auto getImageProperties = instanceProc<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        instance, "vkGetPhysicalDeviceImageFormatProperties2");
    const auto getSemaphoreProperties = instanceProc<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
        instance, "vkGetPhysicalDeviceExternalSemaphoreProperties");
    const auto getDeviceProc = [this, instance](const char* name) {
        return instance->functions()->vkGetDeviceProcAddr(device_, name);
    };
    const auto exportMemory = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(getDeviceProc("vkGetMemoryWin32HandleKHR"));
    const auto exportSemaphore = reinterpret_cast<PFN_vkGetSemaphoreWin32HandleKHR>(getDeviceProc("vkGetSemaphoreWin32HandleKHR"));
    if (!exportMemory || !exportSemaphore || !getImageProperties || !getSemaphoreProperties)
        return DeviceStatus::Unsupported;

    VkPhysicalDeviceExternalImageFormatInfo externalQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
    externalQuery.handleType = kExternalMemory;
    VkPhysicalDeviceImageFormatInfo2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
    query.pNext = &externalQuery;
    query.format = format;
    query.type = VK_IMAGE_TYPE_3D;
    query.tiling = VK_IMAGE_TILING_OPTIMAL;
    query.usage = kVolumeUsage;
    VkExternalImageFormatProperties externalProps{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 props{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    props.pNext = &externalProps;
    VkPhysicalDeviceExternalSemaphoreInfo semInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    semInfo.handleType = kExternalSemaphore;
    VkExternalSemaphoreProperties semProps{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    getSemaphoreProperties(physical, &semInfo, &semProps);
    if (!(semProps.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT) ||
        !(semProps.compatibleHandleTypes & kExternalSemaphore) ||
        !checkVk(getImageProperties(physical, &query, &props), "query exportable 3D volume image") ||
        !(externalProps.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ||
        !(externalProps.externalMemoryProperties.compatibleHandleTypes & kExternalMemory))
        return DeviceStatus::Unsupported;

    const auto size = source->geometry.sizeXYZ;
    volumeFormat_ = volumeFormatFor(source->scalarType);
    const VkExtent3D extent{size[0], size[1], size[2]};
    const auto limit = props.imageFormatProperties;
    if (extent.width > limit.maxExtent.width || extent.height > limit.maxExtent.height ||
        extent.depth > limit.maxExtent.depth || source->byteLength > limit.maxResourceSize)
        return DeviceStatus::Unsupported;

    const auto transfer = [&]() -> DeviceStatus {
        VkExternalMemoryImageCreateInfo externalImage{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        externalImage.handleTypes = kExternalMemory;
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.pNext = &externalImage;
        image.imageType = VK_IMAGE_TYPE_3D;
        image.format = volumeFormat_;
        image.extent = extent;
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = kVolumeUsage;
        if (!checkVk(functions_->vkCreateImage(device_, &image, nullptr, &texture_), "create exportable 3D volume image")) {
            texture_ = VK_NULL_HANDLE;
            return DeviceStatus::TransferFailed;
        }

        VkMemoryRequirements requirements{};
        functions_->vkGetImageMemoryRequirements(device_, texture_, &requirements);
        VkExportMemoryAllocateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        exportInfo.handleTypes = kExternalMemory;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.pNext = &exportInfo;
        dedicated.image = texture_;
        if (!allocateMemory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, textureMemory_, nullptr, &dedicated))
            return DeviceStatus::OutOfMemory;
        if (!checkVk(functions_->vkBindImageMemory(device_, texture_, textureMemory_, 0), "bind exportable 3D image") ||
            !createVolumeView() || !allocateVolumeDescriptor())
            return DeviceStatus::TransferFailed;

        interopUpload_ = std::make_unique<VulkanUpload>(window_, functions_);
        if (!interopUpload_->create())
            return DeviceStatus::TransferFailed;
        {
            // Win32 opaque imports do not consume these handles.
            NtHandle memory, released, ready;
            VkMemoryGetWin32HandleInfoKHR memInfo{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
            memInfo.memory = textureMemory_;
            memInfo.handleType = kExternalMemory;
            if (!createInteropObject(memory.value, "export 3D image allocation", [&](HANDLE* out) {
                    return exportMemory(device_, &memInfo, out);
                }) ||
                !interopUpload_->exportSemaphores(exportSemaphore, released, ready))
                return DeviceStatus::TransferFailed;
            cudaTransfer_ = cudaInterop::importImage(state.source, memory.value, released.value, ready.value,
                                                      requirements.size);
            if (!cudaTransfer_)
                return DeviceStatus::TransferFailed;
        }
        if (stop.stop_requested())
            return DeviceStatus::Cancelled;
        if (!interopUpload_->submit(texture_, true))
            return DeviceStatus::TransferFailed;
        const auto copied = cudaTransfer_->copy(stop);
        if (copied == cudaInterop::Transfer::Result::Cancelled)
            return DeviceStatus::Cancelled;
        if (copied != cudaInterop::Transfer::Result::Ready)
            return DeviceStatus::TransferFailed;
        if (stop.stop_requested())
            return DeviceStatus::Cancelled;
        if (!interopUpload_->submit(texture_, false))
            return DeviceStatus::TransferFailed;
        return stop.stop_requested() ? DeviceStatus::Cancelled : DeviceStatus::Installed;
    };
    DeviceStatus status = DeviceStatus::TransferFailed;
    try {
        status = transfer();
    } catch (const std::bad_alloc&) {
        status = DeviceStatus::OutOfMemory;
    }
    if (interopUpload_ && interopUpload_->deviceLost())
        deviceLost_ = true;
    if (!finishInteropTransfer()) {
        // Nothing is sampled and no new source can replace these resources
        // until retirement is able to establish completion in both APIs.
        return DeviceStatus::TransferFailed;
    }
    if (status != DeviceStatus::Installed) {
        destroyTexture();
        return status;
    }
    updateVolumeDescriptor();
    frame.camera.window = source->scalarType == vg::imaging::ScalarType::UInt16
        ? std::array<float, 4>{0.0f, 1.0f, 0.0f, 0.0f}
        : std::array<float, 4>{state.displayLow, state.displayHigh - state.displayLow, 1.0f, 0.0f};
    volumeFrame_ = frame;
    textureReady_ = true;
    return status;
}

bool Volume3DCanvasRenderer::finishInteropTransfer() {
    if (interopUpload_ && interopUpload_->pending())
        return false;
    if (cudaTransfer_ && !cudaTransfer_->drain())
        return false;
    cudaTransfer_.reset();
    interopUpload_.reset();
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
    attemptedRevision_ = state.revision;
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (!deviceLost_ && state.device.source) {
        const auto status = loadDeviceTexture(state.device, {});
        if (status != DeviceStatus::Installed)
            qWarning("Volume3DCanvas: could not restore CUDA 3D image (status %d).", static_cast<int>(status));
        return;
    }
#endif
    if (deviceLost_ || !state.snapshot.hasVolume())
        return;

    const auto volume = state.snapshot.view();
    // Host integer volumes keep the existing min/max normalization into R32.
    // CUDA resident UInt16 volumes use R16_UNORM without an intermediate copy.
    const VkFormat format = volume.scalarType == vg::mpr::ScalarType::UInt16
        ? VK_FORMAT_R32_SFLOAT : volumeFormatFor(volume.scalarType);
    VkImageFormatProperties limits{};
    if (!checkVk(window_.vulkanInstance()->functions()->vkGetPhysicalDeviceImageFormatProperties(
                     window_.physicalDevice(), format, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
                     kVolumeUsage, 0, &limits), "query support for sampled 3D volume images"))
        return;
    const std::size_t sourceBytesPerVoxel = vg::imaging::ScalarTypeSize(volume.scalarType);
    const std::size_t textureBytesPerVoxel = volumeFormatBytes(format);
    const std::size_t count = volume.byteLength / sourceBytesPerVoxel;
    if (volume.sizeX > limits.maxExtent.width || volume.sizeY > limits.maxExtent.height ||
        volume.sizeZ > limits.maxExtent.depth || count > limits.maxResourceSize / textureBytesPerVoxel ||
        count > std::numeric_limits<std::size_t>::max() / textureBytesPerVoxel) {
        qWarning("Volume3DCanvas: %zu x %zu x %zu volume exceeds the GPU 3D image limits (%u x %u x %u, %llu bytes).",
                 volume.sizeX, volume.sizeY, volume.sizeZ, limits.maxExtent.width, limits.maxExtent.height,
                 limits.maxExtent.depth, static_cast<unsigned long long>(limits.maxResourceSize));
        return;
    }
    if (!makeCamera(volume, volumeFrame_)) {
        qWarning("Volume3DCanvas: physical volume extents exceed the precision of the ray caster.");
        return;
    }

    const VkExtent3D extent{static_cast<std::uint32_t>(volume.sizeX),
                            static_cast<std::uint32_t>(volume.sizeY),
                            static_cast<std::uint32_t>(volume.sizeZ)};
    volumeFormat_ = format;
    if (!createImage(extent) || !allocateVolumeDescriptor() || !prepareStaging(volume, count)) {
        destroyStaging();
        destroyTexture();
        return;
    }
    recordUpload(commandBuffer, extent);
    textureReady_ = true;
}

void Volume3DCanvasRenderer::drawVolume(VkCommandBuffer commandBuffer, const VkRect2D& area) {
    const float width = static_cast<float>(area.extent.width);
    const float height = static_cast<float>(area.extent.height);
    const float aspect = width / height;
    const auto display = window_.displayState(attemptedRevision_);
    const auto& original = volumeFrame_.camera;
    Camera fitted = original;
    if (display.pose && !applyDisplayPose(fitted, volumeFrame_, *display.pose))
        return;
    fitted.projection[0] = std::max(original.projection[0], original.projection[1] * aspect) * 1.1f;
    fitted.projection[1] = fitted.projection[0] / aspect;
    if (display.showReconstructionRoi && display.pose && display.pose->halfLengthsMm) {
        const std::array halfLengths{
            (*display.pose->halfLengthsMm)[0] / volumeFrame_.unitMm,
            (*display.pose->halfLengthsMm)[1] / volumeFrame_.unitMm,
            (*display.pose->halfLengthsMm)[2] / volumeFrame_.unitMm};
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

    VkViewport viewport{0.0f, 0.0f, width, height, 0.0f, 1.0f};
    functions_->vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    functions_->vkCmdSetScissor(commandBuffer, 0, 1, &area);
    functions_->vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    functions_->vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                       0, 1, &descriptorSet_, 0, nullptr);
    if (volumeFitsView) {
        functions_->vkCmdPushConstants(commandBuffer, pipelineLayout_, kCameraStages, 0, sizeof(fitted), &fitted);
        functions_->vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    }
    if (display.showReconstructionRoi) drawRoi(commandBuffer, fitted, display.pose, width, height);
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
    if (!stagingBuffer_ && !stagingMemory_ && !descriptorPool_ && !textureView_ && !texture_ && !textureMemory_)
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
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (interopUpload_) interopUpload_->confirmIdle();
    if (!finishInteropTransfer())
        return false;
#endif
    destroyStaging();
    destroyTexture();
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
    if (descriptorPool_)
        functions_->vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
    if (textureView_)
        functions_->vkDestroyImageView(device_, textureView_, nullptr);
    if (texture_)
        functions_->vkDestroyImage(device_, texture_, nullptr);
    if (textureMemory_)
        functions_->vkFreeMemory(device_, textureMemory_, nullptr);
    descriptorPool_ = VK_NULL_HANDLE;
    descriptorSet_ = VK_NULL_HANDLE;
    textureView_ = VK_NULL_HANDLE;
    texture_ = VK_NULL_HANDLE;
    textureMemory_ = VK_NULL_HANDLE;
    volumeFormat_ = VK_FORMAT_UNDEFINED;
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
        display_ = {std::move(pose), showReconstructionRoi};
    }
    queueCanvasUpdate(this);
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
        if (!has(kExternalMemoryExtension) || !has(kExternalSemaphoreExtension))
            continue;
        setPhysicalDeviceIndex(static_cast<int>(i));
        setDeviceExtensions({kExternalMemoryExtension, kExternalSemaphoreExtension});
        setFlags(flags() | QVulkanWindow::PersistentResources);
        return true;
    }
#else
    Q_UNUSED(ordinal);
#endif
    return false;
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
