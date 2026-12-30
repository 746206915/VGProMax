#include "ReconVulkanBackprojector.h"
#include "ReconGeometry.h"

#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace recon {
namespace {

constexpr uint32_t kWorkgroupSize = 128;
constexpr uint32_t kVoxelsPerDispatch = 1u << 20;
constexpr VkDeviceSize kReadbackChunkBytes = 16u << 20;
constexpr uint32_t kBackprojectionSpirv[] =
#include "ReconBackprojectSpirv.inc"
;

struct PushConstants {
    std::array<float, 12> coefficients;
    std::array<uint32_t, 4> dimensions;
    std::array<float, 4> detector;
    float rowSpacing;
    float axisDistance;
    uint32_t first;
    uint32_t count;
    uint32_t subvoxelSupersampling;
};
static_assert(sizeof(PushConstants) == 100);
static_assert(offsetof(PushConstants, dimensions) == 48);
static_assert(offsetof(PushConstants, detector) == 64);
static_assert(offsetof(PushConstants, first) == 88);
static_assert(offsetof(PushConstants, subvoxelSupersampling) == 96);

void check(VkResult result, const char* operation,
           ReconResult failure = RECON_INTERNAL_ERROR) {
    if (result == VK_SUCCESS) return;
    if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        failure = RECON_OUT_OF_MEMORY;
    const char* name = nullptr;
    switch (result) {
    case VK_ERROR_OUT_OF_HOST_MEMORY: name = "VK_ERROR_OUT_OF_HOST_MEMORY"; break;
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: name = "VK_ERROR_OUT_OF_DEVICE_MEMORY"; break;
    case VK_ERROR_DEVICE_LOST: name = "VK_ERROR_DEVICE_LOST"; break;
    default: break;
    }
    const std::string detail = name ? name : "VkResult " + std::to_string(result);
    throw VulkanFailure(failure, std::string(operation) + " failed: " + detail);
}

template<class F> F required(PFN_vkVoidFunction pointer, const char* name) {
    if (!pointer)
        throw VulkanFailure(RECON_BACKEND_UNAVAILABLE, std::string("Vulkan entry point unavailable: ") + name);
    return std::bit_cast<F>(pointer);
}

#define FDK_DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateComputePipelines) X(DestroyPipeline) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) \
    X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(CreateFence) X(DestroyFence) X(ResetFences) X(WaitForFences) X(QueueSubmit) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) \
    X(FlushMappedMemoryRanges) X(InvalidateMappedMemoryRanges) \
    X(CmdPipelineBarrier) X(CmdFillBuffer) X(CmdCopyBuffer) X(CmdBindPipeline) \
    X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch)

struct DeviceFunctions {
#define FDK_DECLARE_VULKAN(Name) PFN_vk##Name Name = nullptr;
    FDK_DEVICE_FUNCTIONS(FDK_DECLARE_VULKAN)
#undef FDK_DECLARE_VULKAN

    void load(VkDevice device, PFN_vkGetDeviceProcAddr getProcAddress) {
#define FDK_LOAD_VULKAN(Name) Name = required<PFN_vk##Name>(getProcAddress(device, "vk" #Name), "vk" #Name);
        FDK_DEVICE_FUNCTIONS(FDK_LOAD_VULKAN)
#undef FDK_LOAD_VULKAN
    }
};
#undef FDK_DEVICE_FUNCTIONS

struct Buffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapping = nullptr;
    bool coherent = false;
};

} // namespace

struct VulkanBackprojector::Impl {
    HMODULE loader = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr getInstanceProcAddress = nullptr;
    PFN_vkDestroyInstance destroyInstance = nullptr;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    VkDevice device = VK_NULL_HANDLE;
    DeviceFunctions vk;
    VkQueue queue = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptors = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    Buffer upload;
    Buffer filtered;
    Buffer volume;
    Buffer readback;
    VkDeviceSize projectionBytes = 0;
    VkDeviceSize volumeBytes = 0;
    PushConstants constants{};
    bool deviceLost = false;

    ~Impl() {
        if (device) {
            clearBuffers();
            if (fence) vk.DestroyFence(device, fence, nullptr);
            if (commandPool) vk.DestroyCommandPool(device, commandPool, nullptr);
            if (pipeline) vk.DestroyPipeline(device, pipeline, nullptr);
            if (pipelineLayout) vk.DestroyPipelineLayout(device, pipelineLayout, nullptr);
            if (descriptorPool) vk.DestroyDescriptorPool(device, descriptorPool, nullptr);
            if (descriptorLayout) vk.DestroyDescriptorSetLayout(device, descriptorLayout, nullptr);
            if (vk.DestroyDevice) vk.DestroyDevice(device, nullptr);
        }
        if (instance && destroyInstance) destroyInstance(instance, nullptr);
        if (loader) FreeLibrary(loader);
    }

    template<class F> F instanceFunction(const char* name) const {
        return required<F>(getInstanceProcAddress(instance, name), name);
    }

    void initialize(int physicalDeviceIndex) {
        if (physicalDeviceIndex < 0) throw std::invalid_argument("negative Vulkan physical device index");
        loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loader) throw VulkanFailure(RECON_BACKEND_UNAVAILABLE, "Windows Vulkan loader is unavailable");
        getInstanceProcAddress = required<PFN_vkGetInstanceProcAddr>(
            std::bit_cast<PFN_vkVoidFunction>(GetProcAddress(loader, "vkGetInstanceProcAddr")),
            "vkGetInstanceProcAddr");
        const auto createInstance = instanceFunction<PFN_vkCreateInstance>("vkCreateInstance");
        VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        application.pApplicationName = "FDKRecon";
        application.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        create.pApplicationInfo = &application;
        check(createInstance(&create, nullptr, &instance), "vkCreateInstance", RECON_BACKEND_UNAVAILABLE);
        destroyInstance = instanceFunction<PFN_vkDestroyInstance>("vkDestroyInstance");

        const auto enumerate = instanceFunction<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
        std::vector<VkPhysicalDevice> physicalDevices;
        VkResult status;
        do {
            uint32_t count = 0;
            check(enumerate(instance, &count, nullptr), "vkEnumeratePhysicalDevices", RECON_BACKEND_UNAVAILABLE);
            if (!count) throw VulkanFailure(RECON_BACKEND_UNAVAILABLE, "Vulkan reports no physical devices");
            physicalDevices.resize(count);
            status = enumerate(instance, &count, physicalDevices.data());
            physicalDevices.resize(count);
        } while (status == VK_INCOMPLETE);
        check(status, "vkEnumeratePhysicalDevices", RECON_BACKEND_UNAVAILABLE);
        const auto index = static_cast<size_t>(physicalDeviceIndex);
        if (index >= physicalDevices.size()) throw std::invalid_argument("Vulkan physical device index is out of range");
        const auto physical = physicalDevices[index];
        const auto getProperties = instanceFunction<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
        getProperties(physical, &properties);
        if (properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
            properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU &&
            properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU)
            throw VulkanFailure(RECON_BACKEND_UNAVAILABLE, "Vulkan FDK requires a physical GPU adapter");
        const auto getMemory = instanceFunction<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties");
        getMemory(physical, &memoryProperties);

        const auto getFamilies = instanceFunction<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
        uint32_t count = 0;
        getFamilies(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        getFamilies(physical, &count, families.data());
        uint32_t family = 0;
        while (family < count && (!families[family].queueCount || !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)))
            ++family;
        if (family == count) throw VulkanFailure(RECON_BACKEND_UNAVAILABLE, "selected Vulkan device has no compute queue");
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo createQueue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        createQueue.queueFamilyIndex = family;
        createQueue.queueCount = 1;
        createQueue.pQueuePriorities = &priority;
        VkDeviceCreateInfo createDevice{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        createDevice.queueCreateInfoCount = 1;
        createDevice.pQueueCreateInfos = &createQueue;
        const auto createLogical = instanceFunction<PFN_vkCreateDevice>("vkCreateDevice");
        const auto getDeviceProcAddress = instanceFunction<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
        check(createLogical(physical, &createDevice, nullptr, &device), "vkCreateDevice", RECON_BACKEND_UNAVAILABLE);
        vk.load(device, getDeviceProcAddress);
        vk.GetDeviceQueue(device, family, 0, &queue);
        createPipeline();

        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = family;
        check(vk.CreateCommandPool(device, &pool, nullptr, &commandPool), "vkCreateCommandPool", RECON_BACKEND_UNAVAILABLE);
        VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandInfo.commandPool = commandPool;
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandInfo.commandBufferCount = 1;
        check(vk.AllocateCommandBuffers(device, &commandInfo, &command), "vkAllocateCommandBuffers", RECON_BACKEND_UNAVAILABLE);
        const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vk.CreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence", RECON_BACKEND_UNAVAILABLE);
    }

    void createPipeline() {
        const VkDescriptorSetLayoutBinding bindings[]{
            {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}
        };
        VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layout.bindingCount = 2;
        layout.pBindings = bindings;
        check(vk.CreateDescriptorSetLayout(device, &layout, nullptr, &descriptorLayout),
              "vkCreateDescriptorSetLayout", RECON_BACKEND_UNAVAILABLE);

        const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool.maxSets = 1;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &poolSize;
        check(vk.CreateDescriptorPool(device, &pool, nullptr, &descriptorPool), "vkCreateDescriptorPool", RECON_BACKEND_UNAVAILABLE);
        VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        set.descriptorPool = descriptorPool;
        set.descriptorSetCount = 1;
        set.pSetLayouts = &descriptorLayout;
        check(vk.AllocateDescriptorSets(device, &set, &descriptors), "vkAllocateDescriptorSets", RECON_BACKEND_UNAVAILABLE);

        const VkPushConstantRange pushConstants{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
        VkPipelineLayoutCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineInfo.setLayoutCount = 1;
        pipelineInfo.pSetLayouts = &descriptorLayout;
        pipelineInfo.pushConstantRangeCount = 1;
        pipelineInfo.pPushConstantRanges = &pushConstants;
        check(vk.CreatePipelineLayout(device, &pipelineInfo, nullptr, &pipelineLayout),
              "vkCreatePipelineLayout", RECON_BACKEND_UNAVAILABLE);

        VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        shaderInfo.codeSize = sizeof(kBackprojectionSpirv);
        shaderInfo.pCode = kBackprojectionSpirv;
        VkShaderModule shader = VK_NULL_HANDLE;
        check(vk.CreateShaderModule(device, &shaderInfo, nullptr, &shader), "vkCreateShaderModule", RECON_BACKEND_UNAVAILABLE);
        VkComputePipelineCreateInfo compute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        compute.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        compute.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        compute.stage.module = shader;
        compute.stage.pName = "main";
        compute.layout = pipelineLayout;
        const auto result = vk.CreateComputePipelines(device, VK_NULL_HANDLE, 1, &compute, nullptr, &pipeline);
        vk.DestroyShaderModule(device, shader, nullptr);
        check(result, "vkCreateComputePipelines", RECON_BACKEND_UNAVAILABLE);
    }

    uint32_t memoryType(uint32_t mask, VkMemoryPropertyFlags requiredFlags,
                        VkMemoryPropertyFlags preferredFlags) const {
        const uint32_t count = memoryProperties.memoryTypeCount;
        uint32_t fallback = count;
        for (uint32_t i = 0; i < count; ++i) {
            const auto flags = memoryProperties.memoryTypes[i].propertyFlags;
            if (!(mask & (1u << i)) || (flags & requiredFlags) != requiredFlags) continue;
            if ((flags & preferredFlags) == preferredFlags) return i;
            fallback = i;
        }
        if (fallback != count) return fallback;
        throw VulkanFailure(RECON_BACKEND_UNAVAILABLE, "Vulkan device has no compatible buffer memory type");
    }

    void createBuffer(Buffer& buffer, VkDeviceSize bytes, VkBufferUsageFlags usage, bool mapped) {
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = bytes;
        bufferInfo.usage = usage;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vk.CreateBuffer(device, &bufferInfo, nullptr, &buffer.handle), "vkCreateBuffer");
        VkMemoryRequirements requirements{};
        vk.GetBufferMemoryRequirements(device, buffer.handle, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
            mapped ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            mapped ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0);
        check(vk.AllocateMemory(device, &allocation, nullptr, &buffer.memory), "vkAllocateMemory");
        check(vk.BindBufferMemory(device, buffer.handle, buffer.memory, 0), "vkBindBufferMemory");
        buffer.coherent = (memoryProperties.memoryTypes[allocation.memoryTypeIndex].propertyFlags &
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        if (mapped)
            check(vk.MapMemory(device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapping), "vkMapMemory");
    }

    void clearBuffer(Buffer& buffer) noexcept {
        if (buffer.mapping) vk.UnmapMemory(device, buffer.memory);
        if (buffer.handle) vk.DestroyBuffer(device, buffer.handle, nullptr);
        if (buffer.memory) vk.FreeMemory(device, buffer.memory, nullptr);
        buffer = {};
    }

    void clearBuffers() noexcept {
        clearBuffer(readback);
        clearBuffer(volume);
        clearBuffer(filtered);
        clearBuffer(upload);
    }

    void syncHostMapping(const Buffer& buffer, bool reading) const {
        if (buffer.coherent) return;
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = buffer.memory;
        range.size = VK_WHOLE_SIZE;
        if (reading) check(vk.InvalidateMappedMemoryRanges(device, 1, &range), "vkInvalidateMappedMemoryRanges");
        else check(vk.FlushMappedMemoryRanges(device, 1, &range), "vkFlushMappedMemoryRanges");
    }

    void checkExecution(VkResult result, const char* operation) {
        if (result == VK_ERROR_DEVICE_LOST) deviceLost = true;
        check(result, operation);
    }

    template<class Record> void submit(Record record) {
        checkExecution(vk.ResetCommandBuffer(command, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        checkExecution(vk.BeginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
        record();
        checkExecution(vk.EndCommandBuffer(command), "vkEndCommandBuffer");
        checkExecution(vk.ResetFences(device, 1, &fence), "vkResetFences");
        VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &command;
        checkExecution(vk.QueueSubmit(queue, 1, &submitInfo, fence), "vkQueueSubmit");
        constexpr auto forever = std::numeric_limits<uint64_t>::max();
        auto result = vk.WaitForFences(device, 1, &fence, VK_TRUE, forever);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
            // Even after a wait error, submitted buffers must survive until completion or device loss.
            auto drained = vk.DeviceWaitIdle(device);
            while (drained != VK_SUCCESS && drained != VK_ERROR_DEVICE_LOST) {
                Sleep(1);
                drained = vk.WaitForFences(device, 1, &fence, VK_TRUE, forever);
            }
            if (drained == VK_ERROR_DEVICE_LOST) result = drained;
        }
        checkExecution(result, "vkWaitForFences");
    }

    void barrier(VkPipelineStageFlags sourceStage, VkAccessFlags sourceAccess,
                 VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) const {
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = sourceAccess;
        memory.dstAccessMask = destinationAccess;
        vk.CmdPipelineBarrier(command, sourceStage, destinationStage, 0, 1, &memory, 0, nullptr, 0, nullptr);
    }

    void begin() {
        if (deviceLost) throw VulkanFailure(RECON_INTERNAL_ERROR, "Vulkan device lost; recreate the reconstruction handle");
        createBuffer(upload, projectionBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        createBuffer(filtered, projectionBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        createBuffer(volume, volumeBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        const VkDescriptorBufferInfo buffers[]{{filtered.handle, 0, projectionBytes}, {volume.handle, 0, volumeBytes}};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t binding = 0; binding < 2; ++binding) {
            auto& write = writes[binding];
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = descriptors;
            write.dstBinding = binding;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &buffers[binding];
        }
        vk.UpdateDescriptorSets(device, 2, writes, 0, nullptr);
        submit([&] { vk.CmdFillBuffer(command, volume.handle, 0, volumeBytes, 0); });
    }
};

VulkanBackprojector::VulkanBackprojector(int physicalDeviceIndex) : impl_(std::make_unique<Impl>()) {
    impl_->initialize(physicalDeviceIndex);
}

VulkanBackprojector::~VulkanBackprojector() = default;

std::string_view VulkanBackprojector::deviceName() const noexcept {
    return impl_->properties.deviceName;
}

void VulkanBackprojector::configure(const ReconParam& parameters, const Geometry& geometry,
                                    bool subvoxelSupersampling) {
    if (parameters.DataType != RECON_DATA_FLOAT32 && parameters.DataType != RECON_DATA_UINT16)
        throw std::invalid_argument("Vulkan FDK supports Float32 and UInt16 host output");
    auto& state = *impl_;
    state.projectionBytes = checked(checked(geometry.width, geometry.height), sizeof(float));
    state.volumeBytes = checked(geometry.voxels, sizeof(float));
    const auto limit = state.properties.limits.maxStorageBufferRange;
    if (state.projectionBytes > limit || state.volumeBytes > limit)
        throw VulkanFailure(RECON_BACKEND_UNAVAILABLE,
            "Vulkan FDK filtered projection or Float32 volume exceeds maxStorageBufferRange (" +
            std::to_string(limit) + " bytes)");
    state.constants.dimensions = {parameters.Rxn, parameters.Ryn, geometry.width, geometry.height};
    state.constants.detector = {geometry.idealDistance, geometry.u0, geometry.v0, geometry.px};
    state.constants.rowSpacing = geometry.py;
    state.constants.axisDistance = geometry.axisDistance;
    state.constants.subvoxelSupersampling = subvoxelSupersampling ? 1u : 0u;
}

void VulkanBackprojector::begin() {
    impl_->begin();
}

bool VulkanBackprojector::accumulate(std::span<const float> filtered,
                                     const std::array<float, 12>& coefficients,
                                     const std::atomic<bool>& cancelled) {
    if (cancelled.load()) return false;
    auto& state = *impl_;
    std::memcpy(state.upload.mapping, filtered.data(), filtered.size_bytes());
    state.syncHostMapping(state.upload, false);
    state.constants.coefficients = coefficients;
    const uint32_t voxels = static_cast<uint32_t>(state.volumeBytes / sizeof(float));
    for (uint32_t first = 0; first < voxels;) {
        if (cancelled.load()) return false;
        state.constants.first = first;
        state.constants.count = std::min(kVoxelsPerDispatch, voxels - first);
        state.submit([&] {
            if (first == 0) {
                state.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, 0);
                const VkBufferCopy copy{0, 0, state.projectionBytes};
                state.vk.CmdCopyBuffer(state.command, state.upload.handle, state.filtered.handle, 1, &copy);
            }
            state.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            state.vk.CmdBindPipeline(state.command, VK_PIPELINE_BIND_POINT_COMPUTE, state.pipeline);
            state.vk.CmdBindDescriptorSets(state.command, VK_PIPELINE_BIND_POINT_COMPUTE, state.pipelineLayout,
                0, 1, &state.descriptors, 0, nullptr);
            state.vk.CmdPushConstants(state.command, state.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                0, sizeof(state.constants), &state.constants);
            state.vk.CmdDispatch(state.command, 1 + (state.constants.count - 1) / kWorkgroupSize, 1, 1);
        });
        first += state.constants.count;
    }
    return !cancelled.load();
}

bool VulkanBackprojector::read(float* output, float scale, const std::atomic<bool>& cancelled) {
    if (cancelled.load()) return false;
    auto& state = *impl_;
    const VkDeviceSize chunkBytes = std::min(state.volumeBytes, kReadbackChunkBytes);
    if (!state.readback.handle)
        state.createBuffer(state.readback, chunkBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
    for (VkDeviceSize offset = 0; offset < state.volumeBytes;) {
        if (cancelled.load()) return false;
        const VkDeviceSize bytes = std::min(chunkBytes, state.volumeBytes - offset);
        state.submit([&] {
            state.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
            const VkBufferCopy copy{offset, 0, bytes};
            state.vk.CmdCopyBuffer(state.command, state.volume.handle, state.readback.handle, 1, &copy);
            state.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        });
        if (cancelled.load()) return false;
        state.syncHostMapping(state.readback, true);
        const auto* source = static_cast<const float*>(state.readback.mapping);
        std::transform(source, source + bytes / sizeof(float), output + offset / sizeof(float),
            [scale](float value) { return value * scale; });
        offset += bytes;
    }
    return !cancelled.load();
}

void VulkanBackprojector::reset() noexcept {
    impl_->clearBuffers();
}

} // namespace recon
