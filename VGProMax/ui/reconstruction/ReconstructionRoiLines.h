#pragma once

#include "ReconstructionRoiGeometry.h"
#include "ReconstructionRoiShaders.h"

#include <QVulkanFunctions>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace vg::reconstruction_roi {

using Segment = std::array<float, 4>;
using ClipRect = std::array<float, 4>;

[[nodiscard]] inline std::optional<Segment> screenSegment(Vec2 first, Vec2 second, const ClipRect& clip) {
    double entry = 0.0, exit = 1.0;
    const auto trim = [&](double start, double end, double low, double high) {
        const double delta = end - start;
        if (!std::isfinite(delta)) return false;
        if (delta == 0.0) return start >= low && start <= high;
        const double lowCrossing = (low - start) / delta;
        const double highCrossing = (high - start) / delta;
        entry = std::max(entry, std::min(lowCrossing, highCrossing));
        exit = std::min(exit, std::max(lowCrossing, highCrossing));
        return exit > entry;
    };
    if (!trim(first.x, second.x, clip[0] - 2.0, clip[2] + 2.0) ||
        !trim(first.y, second.y, clip[1] - 2.0, clip[3] + 2.0))
        return std::nullopt;
    const Segment segment{static_cast<float>(std::lerp(first.x, second.x, entry)),
                          static_cast<float>(std::lerp(first.y, second.y, entry)),
                          static_cast<float>(std::lerp(first.x, second.x, exit)),
                          static_cast<float>(std::lerp(first.y, second.y, exit))};
    const float length = std::hypot(segment[2] - segment[0], segment[3] - segment[1]);
    if (!(length >= 1e-4f) || !std::isfinite(length))
        return std::nullopt;
    return segment;
}

class Lines final {
public:
    bool create(QVulkanDeviceFunctions& functions, VkDevice device, VkRenderPass pass,
                VkSampleCountFlagBits samples) {
        const auto module = [&](const auto& words) {
            VkShaderModule shader = VK_NULL_HANDLE;
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            info.codeSize = sizeof(words);
            info.pCode = words;
            return functions.vkCreateShaderModule(device, &info, nullptr, &shader) == VK_SUCCESS
                ? shader : VK_NULL_HANDLE;
        };
        const VkPushConstantRange range{ShaderStages, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &range;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        if (functions.vkCreatePipelineLayout(device, &layout, nullptr, &pipelineLayout) != VK_SUCCESS)
            return false;
        layout_ = pipelineLayout;

        const auto vertex = module(shader::kVertex);
        const auto fragment = module(shader::kFragment);
        VkResult result = VK_ERROR_INITIALIZATION_FAILED;
        if (vertex && fragment) {
            const VkPipelineShaderStageCreateInfo stages[] = {
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr}
            };
            VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            viewport.viewportCount = viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            raster.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            multisample.rasterizationSamples = samples;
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
            info.layout = layout_;
            info.renderPass = pass;
            result = functions.vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_);
        }
        functions.vkDestroyShaderModule(device, fragment, nullptr);
        functions.vkDestroyShaderModule(device, vertex, nullptr);
        if (result != VK_SUCCESS) release(functions, device);
        return result == VK_SUCCESS;
    }

    void release(QVulkanDeviceFunctions& functions, VkDevice device) {
        functions.vkDestroyPipeline(device, pipeline_, nullptr);
        functions.vkDestroyPipelineLayout(device, layout_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
        layout_ = VK_NULL_HANDLE;
    }

    void draw(QVulkanDeviceFunctions& functions, VkCommandBuffer commands, float width, float height,
              const ClipRect& clip, std::span<const Segment> segments) const {
        if (!pipeline_ || segments.empty()) return;
        Push push{};
        push.framebuffer = {2.0f / width, 2.0f / height, 0.0f, 0.0f};
        push.clip = clip;
        functions.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        while (!segments.empty()) {
            const auto count = std::min(segments.size(), push.segments.size());
            std::copy_n(segments.begin(), count, push.segments.begin());
            functions.vkCmdPushConstants(commands, layout_, ShaderStages, 0, sizeof(push), &push);
            functions.vkCmdDraw(commands, 6, static_cast<std::uint32_t>(count), 0, 0);
            segments = segments.subspan(count);
        }
    }

private:
    static constexpr VkShaderStageFlags ShaderStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    struct Push {
        std::array<Segment, 6> segments;
        std::array<float, 4> framebuffer;
        ClipRect clip;
    };
    static_assert(sizeof(Push) == 128);
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace vg::reconstruction_roi
