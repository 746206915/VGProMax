#include "SliceVulkan.h"
#include "../../VGProMax/mpr/MprCore.h"

#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace vg::slice_vulkan {
namespace {

constexpr uint32_t kWorkgroupSize = 64;
constexpr std::size_t kScratchPixels = 1u << 20;
constexpr VkDeviceSize kUploadChunkBytes = 16u << 20;
constexpr uint32_t kSliceSpirv[] =
#include "SliceVulkanSpirv.inc"
;

struct alignas(32) Geometry {
    std::array<double, 4> voxelSpacing, axisX, axisY, axisZ, offset, axisU, axisV, normal;
    std::array<uint32_t, 4> volumeDimensionsAndSamples, sliceDimensionsAndTypes;
    double spacing;
    std::array<unsigned char, 24> padding{};
};
static_assert(offsetof(Geometry, volumeDimensionsAndSamples) == 256);
static_assert(offsetof(Geometry, sliceDimensionsAndTypes) == 272);
static_assert(offsetof(Geometry, spacing) == 288);
static_assert(sizeof(Geometry) == 320);

struct Band {
    uint32_t firstColumn, firstRow, pixelCount, projection;
};
static_assert(sizeof(Band) == 16);

SliceStatus MapResult(VkResult result) noexcept {
    switch (result) {
    case VK_SUCCESS:
        return SLICE_STATUS_OK;
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_TOO_MANY_OBJECTS:
        return SLICE_STATUS_OUT_OF_MEMORY;
    case VK_ERROR_INCOMPATIBLE_DRIVER:
    case VK_ERROR_FEATURE_NOT_PRESENT:
    case VK_ERROR_EXTENSION_NOT_PRESENT:
        return SLICE_STATUS_BACKEND_UNAVAILABLE;
    default:
        return SLICE_STATUS_EXTRACT_FAILED;
    }
}

#define SLICE_VK_INSTANCE_FUNCTIONS(X) \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceFeatures) \
    X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define SLICE_VK_DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) \
    X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) \
    X(FlushMappedMemoryRanges) X(InvalidateMappedMemoryRanges) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreateDescriptorPool) \
    X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateShaderModule) \
    X(DestroyShaderModule) X(CreateComputePipelines) X(DestroyPipeline) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) \
    X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(CreateFence) X(DestroyFence) X(ResetFences) X(WaitForFences) X(QueueSubmit) \
    X(CmdCopyBuffer) X(CmdPipelineBarrier) X(CmdBindPipeline) X(CmdBindDescriptorSets) \
    X(CmdPushConstants) X(CmdDispatch)

struct Vulkan {
    HMODULE library = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceLimits limits{};

#define SLICE_DECLARE_VK(name) PFN_vk##name name = nullptr;
    SLICE_VK_INSTANCE_FUNCTIONS(SLICE_DECLARE_VK)
    SLICE_VK_DEVICE_FUNCTIONS(SLICE_DECLARE_VK)
#undef SLICE_DECLARE_VK

    ~Vulkan() {
        if (device && DestroyDevice) DestroyDevice(device, nullptr);
        if (instance && DestroyInstance) DestroyInstance(instance, nullptr);
        if (library) FreeLibrary(library);
    }

    SliceStatus open(VkDeviceSize volumeBytes) {
        library = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) return SLICE_STATUS_BACKEND_UNAVAILABLE;
        const auto getInstanceProcAddr = std::bit_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(library, "vkGetInstanceProcAddr"));
        if (!getInstanceProcAddr) return SLICE_STATUS_BACKEND_UNAVAILABLE;
        const auto createInstance = std::bit_cast<PFN_vkCreateInstance>(
            getInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
        if (!createInstance) return SLICE_STATUS_BACKEND_UNAVAILABLE;
        VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        application.pApplicationName = "VolumeSlice";
        application.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        instanceInfo.pApplicationInfo = &application;
        auto result = createInstance(&instanceInfo, nullptr, &instance);
        if (result != VK_SUCCESS) return MapResult(result);

#define SLICE_LOAD_INSTANCE(name) \
        name = std::bit_cast<PFN_vk##name>(getInstanceProcAddr(instance, "vk" #name)); \
        if (!name) return SLICE_STATUS_BACKEND_UNAVAILABLE;
        SLICE_VK_INSTANCE_FUNCTIONS(SLICE_LOAD_INSTANCE)
#undef SLICE_LOAD_INSTANCE

        std::vector<VkPhysicalDevice> devices;
        do {
            uint32_t count = 0;
            result = EnumeratePhysicalDevices(instance, &count, nullptr);
            if (result != VK_SUCCESS) return MapResult(result);
            if (!count) return SLICE_STATUS_BACKEND_UNAVAILABLE;
            devices.resize(count);
            result = EnumeratePhysicalDevices(instance, &count, devices.data());
            devices.resize(count);
        } while (result == VK_INCOMPLETE);
        if (result != VK_SUCCESS) return MapResult(result);

        VkPhysicalDevice selected = VK_NULL_HANDLE;
        // Prefer hardware Vulkan devices in the loader's device order. The
        // display device can be different because slices leave through Host.
        for (const auto physical : devices) {
            VkPhysicalDeviceProperties properties{};
            VkPhysicalDeviceFeatures features{};
            GetPhysicalDeviceProperties(physical, &properties);
            GetPhysicalDeviceFeatures(physical, &features);
            if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || !features.shaderFloat64 ||
                volumeBytes > properties.limits.maxStorageBufferRange) continue;
            uint32_t count = 0;
            GetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
            if (!count) continue;
            std::vector<VkQueueFamilyProperties> families(count);
            GetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
            const auto end = families.begin() + count;
            const auto family = std::find_if(families.begin(), end, [](const auto& candidate) {
                return candidate.queueCount && (candidate.queueFlags & VK_QUEUE_COMPUTE_BIT);
            });
            if (family == end) continue;
            selected = physical;
            queueFamily = static_cast<uint32_t>(family - families.begin());
            limits = properties.limits;
            break;
        }
        if (!selected) return SLICE_STATUS_BACKEND_UNAVAILABLE;

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queueInfo.queueFamilyIndex = queueFamily;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;
        VkPhysicalDeviceFeatures enabled{};
        enabled.shaderFloat64 = VK_TRUE;
        VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        deviceInfo.pEnabledFeatures = &enabled;
        result = CreateDevice(selected, &deviceInfo, nullptr, &device);
        if (result != VK_SUCCESS) return MapResult(result);

#define SLICE_LOAD_DEVICE(name) \
        name = std::bit_cast<PFN_vk##name>(GetDeviceProcAddr(device, "vk" #name)); \
        if (!name) return SLICE_STATUS_BACKEND_UNAVAILABLE;
        SLICE_VK_DEVICE_FUNCTIONS(SLICE_LOAD_DEVICE)
#undef SLICE_LOAD_DEVICE
        GetDeviceQueue(device, queueFamily, 0, &queue);
        GetPhysicalDeviceMemoryProperties(selected, &memory);
        return SLICE_STATUS_OK;
    }
};
#undef SLICE_VK_INSTANCE_FUNCTIONS
#undef SLICE_VK_DEVICE_FUNCTIONS

struct Buffer {
    explicit Buffer(const Vulkan& vk) noexcept : vk(vk) {}
    ~Buffer() { clear(); }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    void clear() noexcept {
        if (mapped) vk.UnmapMemory(vk.device, allocation);
        if (handle) vk.DestroyBuffer(vk.device, handle, nullptr);
        if (allocation) vk.FreeMemory(vk.device, allocation, nullptr);
        mapped = nullptr;
        handle = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
    }

    SliceStatus create(VkDeviceSize bytes, VkBufferUsageFlags usage, VkMemoryPropertyFlags required,
                       VkMemoryPropertyFlags preferred = 0) noexcept {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = bytes;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        auto result = vk.CreateBuffer(vk.device, &info, nullptr, &handle);
        if (result != VK_SUCCESS) return MapResult(result);
        VkMemoryRequirements requirements{};
        vk.GetBufferMemoryRequirements(vk.device, handle, &requirements);

        uint32_t chosen = vk.memory.memoryTypeCount;
        for (uint32_t index = 0; index < vk.memory.memoryTypeCount; ++index) {
            const auto flags = vk.memory.memoryTypes[index].propertyFlags;
            if (!(requirements.memoryTypeBits & (1u << index)) || (flags & required) != required) continue;
            if (chosen == vk.memory.memoryTypeCount || (flags & preferred) == preferred) chosen = index;
            if ((flags & preferred) == preferred) break;
        }
        if (chosen == vk.memory.memoryTypeCount) return SLICE_STATUS_BACKEND_UNAVAILABLE;
        VkMemoryAllocateInfo allocationInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocationInfo.allocationSize = requirements.size;
        allocationInfo.memoryTypeIndex = chosen;
        result = vk.AllocateMemory(vk.device, &allocationInfo, nullptr, &allocation);
        if (result != VK_SUCCESS) return MapResult(result);
        result = vk.BindBufferMemory(vk.device, handle, allocation, 0);
        if (result != VK_SUCCESS) return MapResult(result);
        coherent = (vk.memory.memoryTypes[chosen].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        return SLICE_STATUS_OK;
    }

    SliceStatus map() noexcept { return MapResult(vk.MapMemory(vk.device, allocation, 0, VK_WHOLE_SIZE, 0, &mapped)); }

    SliceStatus flush() const noexcept {
        if (coherent) return SLICE_STATUS_OK;
        const auto range = mappedRange();
        return MapResult(vk.FlushMappedMemoryRanges(vk.device, 1, &range));
    }

    SliceStatus invalidate() const noexcept {
        if (coherent) return SLICE_STATUS_OK;
        const auto range = mappedRange();
        return MapResult(vk.InvalidateMappedMemoryRanges(vk.device, 1, &range));
    }

    const Vulkan& vk;
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory allocation = VK_NULL_HANDLE;
    void* mapped = nullptr;
    bool coherent = false;

private:
    VkMappedMemoryRange mappedRange() const noexcept {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = allocation;
        range.size = VK_WHOLE_SIZE;
        return range;
    }
};

std::array<double, 4> Components(const mpr::Vec3d& vector) noexcept {
    return {vector.x, vector.y, vector.z, 0.0};
}

} // namespace

struct Context {
    Vulkan vk;
    Buffer volume{vk};
    Buffer geometry{vk};
    VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool deviceLost = false;

    ~Context() {
        if (fence) vk.DestroyFence(vk.device, fence, nullptr);
        if (commandPool) vk.DestroyCommandPool(vk.device, commandPool, nullptr);
        if (descriptorPool) vk.DestroyDescriptorPool(vk.device, descriptorPool, nullptr);
        if (pipeline) vk.DestroyPipeline(vk.device, pipeline, nullptr);
        if (pipelineLayout) vk.DestroyPipelineLayout(vk.device, pipelineLayout, nullptr);
        if (descriptorLayout) vk.DestroyDescriptorSetLayout(vk.device, descriptorLayout, nullptr);
    }

    SliceStatus begin() noexcept {
        if (deviceLost) return SLICE_STATUS_EXTRACT_FAILED;
        auto result = vk.ResetCommandBuffer(command, 0);
        if (result != VK_SUCCESS) return MapResult(result);
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        return MapResult(vk.BeginCommandBuffer(command, &info));
    }

    SliceStatus submit() noexcept {
        auto result = vk.EndCommandBuffer(command);
        if (result != VK_SUCCESS) return MapResult(result);
        result = vk.ResetFences(vk.device, 1, &fence);
        if (result != VK_SUCCESS) return MapResult(result);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &command;
        result = vk.QueueSubmit(vk.queue, 1, &info, fence);
        if (result == VK_SUCCESS) {
            constexpr auto waitForever = (std::numeric_limits<uint64_t>::max)();
            result = vk.WaitForFences(vk.device, 1, &fence, VK_TRUE, waitForever);
            if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
                // Drain the private queue after a failed wait before retiring
                // any buffer still referenced by the submitted command.
                auto drained = vk.DeviceWaitIdle(vk.device);
                while (drained != VK_SUCCESS && drained != VK_ERROR_DEVICE_LOST) {
                    Sleep(1);
                    drained = vk.WaitForFences(vk.device, 1, &fence, VK_TRUE, waitForever);
                }
                if (drained == VK_ERROR_DEVICE_LOST) result = drained;
            }
        }
        deviceLost = result == VK_ERROR_DEVICE_LOST;
        return MapResult(result);
    }

    void barrier(VkBuffer buffer, VkPipelineStageFlags from, VkAccessFlags source,
                 VkPipelineStageFlags to, VkAccessFlags destination) const noexcept {
        VkBufferMemoryBarrier dependency{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        dependency.srcAccessMask = source;
        dependency.dstAccessMask = destination;
        dependency.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        dependency.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        dependency.buffer = buffer;
        dependency.size = VK_WHOLE_SIZE;
        vk.CmdPipelineBarrier(command, from, to, 0, 0, nullptr, 1, &dependency, 0, nullptr);
    }
};

namespace {

SliceStatus PrepareCommands(Context& state) noexcept {
    const auto& vk = state.vk;
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = vk.queueFamily;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    auto result = vk.CreateCommandPool(vk.device, &pool, nullptr, &state.commandPool);
    if (result != VK_SUCCESS) return MapResult(result);
    VkCommandBufferAllocateInfo buffer{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    buffer.commandPool = state.commandPool;
    buffer.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    buffer.commandBufferCount = 1;
    result = vk.AllocateCommandBuffers(vk.device, &buffer, &state.command);
    if (result != VK_SUCCESS) return MapResult(result);
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return MapResult(vk.CreateFence(vk.device, &fence, nullptr, &state.fence));
}

SliceStatus PreparePipeline(Context& state) noexcept {
    const auto& vk = state.vk;
    std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
    for (uint32_t index = 0; index < bindings.size(); ++index)
        bindings[index] = {index, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    descriptors.bindingCount = static_cast<uint32_t>(bindings.size());
    descriptors.pBindings = bindings.data();
    auto result = vk.CreateDescriptorSetLayout(vk.device, &descriptors, nullptr, &state.descriptorLayout);
    if (result != VK_SUCCESS) return MapResult(result);

    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Band)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &state.descriptorLayout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    result = vk.CreatePipelineLayout(vk.device, &layout, nullptr, &state.pipelineLayout);
    if (result != VK_SUCCESS) return MapResult(result);

    VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    shaderInfo.codeSize = sizeof(kSliceSpirv);
    shaderInfo.pCode = kSliceSpirv;
    VkShaderModule shader = VK_NULL_HANDLE;
    result = vk.CreateShaderModule(vk.device, &shaderInfo, nullptr, &shader);
    if (result != VK_SUCCESS) return MapResult(result);
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = shader;
    pipeline.stage.pName = "main";
    pipeline.layout = state.pipelineLayout;
    result = vk.CreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &state.pipeline);
    vk.DestroyShaderModule(vk.device, shader, nullptr);
    if (result != VK_SUCCESS) return MapResult(result);

    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, static_cast<uint32_t>(bindings.size())};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 1;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &poolSize;
    result = vk.CreateDescriptorPool(vk.device, &pool, nullptr, &state.descriptorPool);
    if (result != VK_SUCCESS) return MapResult(result);
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = state.descriptorPool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &state.descriptorLayout;
    return MapResult(vk.AllocateDescriptorSets(vk.device, &allocate, &state.descriptorSet));
}

SliceStatus UploadVolume(Context& state, const mpr::VolumeView& volume, VkDeviceSize paddedBytes) noexcept {
    auto status = state.volume.create(paddedBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (status != SLICE_STATUS_OK) return status;
    Buffer upload(state.vk);
    auto capacity = std::min(paddedBytes, kUploadChunkBytes);
    for (;;) {
        status = upload.create(capacity, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (status == SLICE_STATUS_OK) status = upload.map();
        if (status == SLICE_STATUS_OK) break;
        if (status != SLICE_STATUS_OUT_OF_MEMORY || capacity == 4) return status;
        upload.clear();
        capacity = std::max<VkDeviceSize>(4, (capacity / 2) & ~VkDeviceSize{3});
    }

    const auto* source = static_cast<const unsigned char*>(volume.data);
    for (VkDeviceSize offset = 0; offset < paddedBytes; offset += capacity) {
        const auto copyBytes = std::min(capacity, paddedBytes - offset);
        const auto dataBytes = std::min<VkDeviceSize>(copyBytes, volume.byteLength - offset);
        std::memcpy(upload.mapped, source + offset, static_cast<std::size_t>(dataBytes));
        if (dataBytes < copyBytes)
            std::memset(static_cast<unsigned char*>(upload.mapped) + dataBytes, 0,
                        static_cast<std::size_t>(copyBytes - dataBytes));
        status = upload.flush();
        if (status != SLICE_STATUS_OK) return status;
        status = state.begin();
        if (status != SLICE_STATUS_OK) return status;
        const VkBufferCopy copy{0, offset, copyBytes};
        state.vk.CmdCopyBuffer(state.command, upload.handle, state.volume.handle, 1, &copy);
        if (offset + copyBytes == paddedBytes)
            state.barrier(state.volume.handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        status = state.submit();
        if (status != SLICE_STATUS_OK) return status;
    }
    return SLICE_STATUS_OK;
}

std::size_t PaddedOutputBytes(std::size_t pixels, std::size_t pixelBytes) noexcept {
    return (pixels * pixelBytes + 3u) & ~std::size_t{3};
}

void BindBuffers(const Context& state, const Buffer& output, VkDeviceSize capacity) noexcept {
    const std::array buffers{
        VkDescriptorBufferInfo{state.volume.handle, 0, VK_WHOLE_SIZE},
        VkDescriptorBufferInfo{output.handle, 0, capacity},
        VkDescriptorBufferInfo{state.geometry.handle, 0, sizeof(Geometry)}};
    std::array<VkWriteDescriptorSet, buffers.size()> writes{};
    for (uint32_t index = 0; index < writes.size(); ++index) {
        auto& write = writes[index];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = state.descriptorSet;
        write.dstBinding = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &buffers[index];
    }
    state.vk.UpdateDescriptorSets(state.vk.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

} // namespace

SliceStatus Create(const mpr::VolumeView& source, Context*& context) {
    static_assert(std::endian::native == std::endian::little);
    context = nullptr;
    if (source.byteLength > (std::numeric_limits<VkDeviceSize>::max)() - 3u) return SLICE_STATUS_SIZE_OVERFLOW;
    const VkDeviceSize paddedBytes = (source.byteLength + 3u) & ~VkDeviceSize{3};
    auto candidate = std::make_unique<Context>();
    auto status = candidate->vk.open(paddedBytes);
    if (status == SLICE_STATUS_OK) status = PrepareCommands(*candidate);
    if (status == SLICE_STATUS_OK) status = PreparePipeline(*candidate);
    if (status == SLICE_STATUS_OK) status = candidate->geometry.create(sizeof(Geometry), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (status == SLICE_STATUS_OK) status = candidate->geometry.map();
    if (status == SLICE_STATUS_OK) status = UploadVolume(*candidate, source, paddedBytes);
    if (status == SLICE_STATUS_OK) context = candidate.release();
    return status;
}

SliceStatus Extract(Context& state, const mpr::VolumeView& volume, const mpr::SliceRequest& request,
                    SliceSlabProjection projection, uint32_t samples, SliceScalarType outputType,
                    unsigned char* staging, std::size_t pixels) noexcept {
    if (state.deviceLost) return SLICE_STATUS_EXTRACT_FAILED;
    const std::size_t pixelBytes = outputType == SLICE_SCALAR_UINT16 ? 2 : 4;
    const bool packedUInt16 = pixelBytes == 2;
    const auto& vk = state.vk;
    const Geometry parameters{
        {volume.spacingX, volume.spacingY, volume.spacingZ, 0.0},
        Components(volume.axisX), Components(volume.axisY), Components(volume.axisZ),
        Components(request.plane.center), Components(request.plane.u), Components(request.plane.v),
        Components(request.plane.normal),
        {static_cast<uint32_t>(volume.sizeX), static_cast<uint32_t>(volume.sizeY),
         static_cast<uint32_t>(volume.sizeZ), samples},
        {static_cast<uint32_t>(request.width), static_cast<uint32_t>(request.height),
         static_cast<uint32_t>(volume.scalarType), outputType}, request.spacingU};
    std::memcpy(state.geometry.mapped, &parameters, sizeof(parameters));
    auto status = state.geometry.flush();
    if (status != SLICE_STATUS_OK) return status;

    Buffer output(vk), readback(vk);
    std::size_t bandLimit = std::min(pixels, kScratchPixels);
    for (;;) {
        const auto bytes = PaddedOutputBytes(bandLimit, pixelBytes);
        status = output.create(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (status == SLICE_STATUS_OK) status = readback.create(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (status == SLICE_STATUS_OK) status = readback.map();
        if (status == SLICE_STATUS_OK) break;
        if (status != SLICE_STATUS_OUT_OF_MEMORY || bandLimit == 1) return status;
        output.clear();
        readback.clear();
        bandLimit /= 2;
    }
    BindBuffers(state, output, PaddedOutputBytes(bandLimit, pixelBytes));
    // Use complete rows when they fit. Very wide slices can process a partial
    // row without changing the world coordinates of the output samples.
    const auto bandPixels = bandLimit >= request.width ? bandLimit / request.width * request.width : bandLimit;
    for (std::size_t offset = 0; offset < pixels; offset += bandPixels) {
        const auto count = std::min(bandPixels, pixels - offset);
        const auto words = packedUInt16 ? (count + 1) / 2 : count;
        const Band band{static_cast<uint32_t>(offset % request.width), static_cast<uint32_t>(offset / request.width),
                        static_cast<uint32_t>(count), projection};
        status = state.begin();
        if (status != SLICE_STATUS_OK) return status;
        state.barrier(output.handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        vk.CmdBindPipeline(state.command, VK_PIPELINE_BIND_POINT_COMPUTE, state.pipeline);
        vk.CmdBindDescriptorSets(state.command, VK_PIPELINE_BIND_POINT_COMPUTE, state.pipelineLayout,
                                 0, 1, &state.descriptorSet, 0, nullptr);
        vk.CmdPushConstants(state.command, state.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(band), &band);
        vk.CmdDispatch(state.command, static_cast<uint32_t>((words + kWorkgroupSize - 1) / kWorkgroupSize), 1, 1);
        state.barrier(output.handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy copy{0, 0, PaddedOutputBytes(count, pixelBytes)};
        vk.CmdCopyBuffer(state.command, output.handle, readback.handle, 1, &copy);
        state.barrier(readback.handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        status = state.submit();
        if (status != SLICE_STATUS_OK) return status;
        status = readback.invalidate();
        if (status != SLICE_STATUS_OK) return status;
        std::memcpy(staging + offset * pixelBytes, readback.mapped, count * pixelBytes);
    }
    return SLICE_STATUS_OK;
}

void Destroy(Context* context) noexcept { delete context; }

} // namespace vg::slice_vulkan
