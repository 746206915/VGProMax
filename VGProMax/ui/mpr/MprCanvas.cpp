#include "../../app/StartupLog.h"
#include "MprCanvas.h"

#include "MprCanvasShaders.h"
#include "../reconstruction/ReconstructionRoiLines.h"

#include <QEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QMutexLocker>
#include <QPointer>
#include <QVulkanFunctions>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using vg::mpr_display::ImageRect;
namespace roi = vg::reconstruction_roi;

constexpr double inspectionPixelsPerTexel = 24.0;
constexpr double zoomPerNotch = 1.25;
constexpr double angleUnitsPerNotch = 120.0;
constexpr double touchpadPixelsPerNotch = 80.0;
constexpr double centerHitRadiusDip = 8.0;

double inspectionZoom(const ImageRect& fit, QSize texels) {
    if (fit.width <= 0.0 || fit.height <= 0.0 || texels.isEmpty())
        return 1.0;
    // Use the smaller displayed texel axis for calibrated non-square pixels.
    // The numerical guard is only for unrepresentable calibration ratios.
    constexpr double numericalGuard = 1e100;
    return std::min(numericalGuard, std::max({1.0, inspectionPixelsPerTexel * texels.width() / fit.width,
                                              inspectionPixelsPerTexel * texels.height() / fit.height}));
}

double boundedOrigin(double origin, double extent, int frameExtent) {
    // At any pan offset keep a reachable strip, even after a resize.
    const double visible = std::min({24.0, extent, static_cast<double>(frameExtent)});
    return std::clamp(origin, visible - extent, frameExtent - visible);
}

ImageRect zoomedImageRect(const ImageRect& fit, QSize framebuffer, double zoom, QPointF centerUv) {
    const double width = fit.width * zoom;
    const double height = fit.height * zoom;
    return {boundedOrigin(framebuffer.width() * 0.5 - centerUv.x() * width, width, framebuffer.width()),
            boundedOrigin(framebuffer.height() * 0.5 - centerUv.y() * height, height, framebuffer.height()),
            width, height};
}

ImageRect zoomedImageRectWithoutClamping(const ImageRect& fit, QSize framebuffer,
                                         double zoom, QPointF centerUv) {
    const double width = fit.width * zoom;
    const double height = fit.height * zoom;
    return {framebuffer.width() * 0.5 - centerUv.x() * width,
            framebuffer.height() * 0.5 - centerUv.y() * height, width, height};
}

QPointF zoomCenterAt(const ImageRect& fit, QSize framebuffer, const ImageRect& current,
                     QPointF cursor, double targetZoom) {
    // In a letterbox or pillarbox, use the closest edge of the image. Clamp
    // the resulting origin only when anchoring would move it out of bounds.
    const auto axis = [=](double fitExtent, double oldOrigin, double oldExtent, double point, int frameExtent) {
        const double anchor = std::clamp(point, oldOrigin, oldOrigin + oldExtent);
        const double uv = (anchor - oldOrigin) / oldExtent;
        const double extent = fitExtent * targetZoom;
        const double origin = boundedOrigin(anchor - uv * extent, extent, frameExtent);
        return (0.5 * frameExtent - origin) / extent;
    };
    return {axis(fit.width, current.x, current.width, cursor.x(), framebuffer.width()),
            axis(fit.height, current.y, current.height, cursor.y(), framebuffer.height())};
}

QPointF framebufferPoint(QPointF logicalPoint, QSize logicalSize, QSize framebuffer) {
    return {logicalPoint.x() * framebuffer.width() / logicalSize.width(),
            logicalPoint.y() * framebuffer.height() / logicalSize.height()};
}

QPointF imageUv(const ImageRect& image, QPointF framebufferPoint) {
    return {(framebufferPoint.x() - image.x) / image.width, (framebufferPoint.y() - image.y) / image.height};
}

struct alignas(16) SlicePush {
    std::array<float, 4> windowLevel{}; // center, width, source scale, nearest
    std::array<float, 4> uv{};          // source UV at framebuffer origin, source UV per X pixel
    std::array<float, 4> uvStepY{};     // source UV per Y pixel in xy
    std::array<float, 4> firstLine{};   // unit normal, intercept, enable
    std::array<float, 4> secondLine{};
    std::array<float, 4> firstColor{};
    std::array<float, 4> secondColor{};
    std::array<float, 4> endpointWindow{};
};
static_assert(sizeof(SlicePush) == 128); // Vulkan guarantees at least 128 bytes.

std::array<float, 4> screenLine(const ImageRect& image, QPointF centerUv, QPointF directionUv) {
    const double scale = std::max(std::abs(directionUv.x()), std::abs(directionUv.y()));
    if (!(scale > 0.0 && std::isfinite(scale)) || !std::isfinite(directionUv.x()) ||
        !std::isfinite(directionUv.y()) || !std::isfinite(centerUv.x()) || !std::isfinite(centerUv.y()))
        return {};
    const double dx = directionUv.x() / scale * image.width;
    const double dy = directionUv.y() / scale * image.height;
    const double length = std::hypot(dx, dy);
    if (length <= 0.0 || !std::isfinite(length))
        return {};
    const double nx = -dy / length;
    const double ny = dx / length;
    const double c = -(nx * (image.x + centerUv.x() * image.width) + ny * (image.y + centerUv.y() * image.height));
    if (!std::isfinite(c) || std::abs(c) > std::numeric_limits<float>::max())
        return {};
    return {static_cast<float>(nx), static_cast<float>(ny), static_cast<float>(c), 1.0f};
}

void bindScreenLine(std::array<float, 4>& line, std::array<float, 4>& rgb, const ImageRect& image,
                    QPointF center, QPointF direction, const QColor& color) {
    if (!color.isValid())
        return;
    line = screenLine(image, center, direction);
    rgb = {color.red() / 255.0f, color.green() / 255.0f, color.blue() / 255.0f, 0.0f};
}

bool hitsCenter(QPointF position, QSize logical, QSize framebuffer, const ImageRect& image,
                const MprCanvas::CrosshairOverlay& overlay) {
    const auto uv = overlay.centerUv;
    if (!(position.x() >= 0.0 && position.x() < logical.width() &&
          position.y() >= 0.0 && position.y() < logical.height()) ||
        !(uv.x() >= 0.0 && uv.x() < 1.0 && uv.y() >= 0.0 && uv.y() < 1.0) ||
        !overlay.firstColor.isValid() || !overlay.secondColor.isValid())
        return false;
    const auto first = screenLine(image, uv, overlay.firstDirectionUv);
    const auto second = screenLine(image, uv, overlay.secondDirectionUv);
    if (first[3] == 0.0f || second[3] == 0.0f || first[0] * second[1] == first[1] * second[0])
        return false;
    const QPointF crossing(image.x + uv.x() * image.width, image.y + uv.y() * image.height);
    if (crossing.x() < 0.0 || crossing.x() >= framebuffer.width() ||
        crossing.y() < 0.0 || crossing.y() >= framebuffer.height())
        return false;
    const QPointF dip(crossing.x() * logical.width() / framebuffer.width(),
                      crossing.y() * logical.height() / framebuffer.height());
    return std::hypot(position.x() - dip.x(), position.y() - dip.y()) <= centerHitRadiusDip;
}

QPointF screenUvFromReference(MprCanvas::DisplayPlane plane, QPointF uv) {
    const auto transformed = vg::mpr_display::screenCenterFromReference(plane, {uv.x(), uv.y()});
    return {transformed.x, transformed.y};
}

QPointF screenDirectionFromReference(MprCanvas::DisplayPlane plane, QPointF direction) {
    const auto transformed = vg::mpr_display::screenDirectionFromReferenceDirection(plane,
        {direction.x(), direction.y()});
    return {transformed.x, transformed.y};
}

QPointF referenceUvFromScreen(MprCanvas::DisplayPlane plane, QPointF screenUv) {
    const auto transformed = vg::mpr_display::referenceUvFromScreenUv(plane, {screenUv.x(), screenUv.y()});
    return {transformed.x, transformed.y};
}

VkRect2D imageScissor(const ImageRect& image, QSize framebuffer) {
    const auto x = [&](double pos) { return std::clamp(pos, 0.0, static_cast<double>(framebuffer.width())); };
    const auto y = [&](double pos) { return std::clamp(pos, 0.0, static_cast<double>(framebuffer.height())); };
    const auto left = static_cast<int>(std::floor(x(image.x)));
    const auto top = static_cast<int>(std::floor(y(image.y)));
    const auto right = static_cast<int>(std::ceil(x(image.x + image.width)));
    const auto bottom = static_cast<int>(std::ceil(y(image.y + image.height)));
    return {{left, top}, {static_cast<std::uint32_t>(right - left), static_cast<std::uint32_t>(bottom - top)}};
}

bool legalViewport(const VkViewport& view, const VkPhysicalDeviceLimits& limits) {
    const auto validAxis = [&limits](float origin, float size, int axis) {
        return size > 0.0f && static_cast<double>(size) <= limits.maxViewportDimensions[axis] &&
               origin >= limits.viewportBoundsRange[0] && origin <= limits.viewportBoundsRange[1] &&
               static_cast<double>(origin) + size <= limits.viewportBoundsRange[1];
    };
    return validAxis(view.x, view.width, 0) && validAxis(view.y, view.height, 1);
}

double wheelNotches(const QWheelEvent& event) {
    if (!event.pixelDelta().isNull())
        return event.pixelDelta().y() / touchpadPixelsPerNotch;
    return event.angleDelta().y() / angleUnitsPerNotch;
}

} // namespace

class MprCanvasRenderer final : public QVulkanWindowRenderer {
public:
    MprCanvasRenderer(MprCanvas* window, QColor accent)
        : window_(window), accent_(accent) {}

    void initResources() override {
        failureReported_ = false;
        functions_ = window_->vulkanInstance()->deviceFunctions(window_->device());
        if (!functions_) {
            reportFailure(QStringLiteral("Vulkan device functions are unavailable; no VkResult was returned."));
            return;
        }
        window_->vulkanInstance()->functions()->vkGetPhysicalDeviceMemoryProperties(
            window_->physicalDevice(), &memoryProperties_);
        if (!createDeviceResources()) {
            destroyDeviceResources();
            reportFailure(QStringLiteral("Failed to create Vulkan descriptor resources for the MPR canvas."));
        }
    }

    void initSwapChainResources() override {
        if (descriptorSet_ == VK_NULL_HANDLE)
            return;
        // QVulkanWindow normally releases the old swapchain first. Keeping
        // this idempotent also makes recovery from a failed recreation safe.
        destroyPipeline();
        if (!createSwapChainResources()) {
            reportFailure(QStringLiteral("Failed to create the MPR graphics pipeline for the Vulkan swapchain."));
        } else if (!roiLines_.create(*functions_, window_->device(), window_->defaultRenderPass(),
                                     window_->sampleCountFlagBits())) {
            qWarning("MprCanvas: could not create the reconstruction ROI overlay pipeline.");
        }
    }

    void releaseSwapChainResources() override {
        clearInputViewport();
        destroyPipeline();
    }

    void releaseResources() override {
        if (!functions_)
            return;

        destroyTexture();
        destroyPipeline();
        destroyDeviceResources();
        clearInputViewport();
        handledGeneration_.reset();
        functions_ = nullptr;
    }

    void startNextFrame() override {
        if (!functions_) {
            reportFailure(QStringLiteral("Vulkan device functions were lost while rendering; no VkResult was returned."));
            window_->frameReady();
            return;
        }

        const VkCommandBuffer commandBuffer = window_->currentCommandBuffer();
        if (!commandBuffer || !window_->defaultRenderPass() || !window_->currentFramebuffer()) {
            reportFailure(QStringLiteral("MPR 无法绘制：Vulkan 命令缓冲、渲染通道或帧缓冲未就绪。"));
            window_->frameReady();
            return;
        }
        if (pipeline_ != VK_NULL_HANDLE)
            updateTexture();

        VkClearValue clears[3]{};
        clears[0].color = {{18.0f / 255.0f, 18.0f / 255.0f, 18.0f / 255.0f, 1.0f}};
        clears[1].depthStencil = {1.0f, 0};
        clears[2].color = clears[0].color;
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = window_->defaultRenderPass();
        pass.framebuffer = window_->currentFramebuffer();
        const QSize size = window_->swapChainImageSize();
        pass.renderArea.extent = {static_cast<uint32_t>(std::max(0, size.width())),
                                  static_cast<uint32_t>(std::max(0, size.height()))};
        pass.clearValueCount = window_->sampleCountFlagBits() == VK_SAMPLE_COUNT_1_BIT ? 2 : 3;
        pass.pClearValues = clears;

        functions_->vkCmdBeginRenderPass(commandBuffer, &pass, VK_SUBPASS_CONTENTS_INLINE);
        if (textureReady_ && pipeline_ != VK_NULL_HANDLE)
            drawSlice(commandBuffer, pass.renderArea);
        else
            clearInputViewport();
        functions_->vkCmdEndRenderPass(commandBuffer);
        static const bool logged = [] { vg::startup::mark("stage mpr.first-frame.recorded"); return true; }();
        Q_UNUSED(logged);
        window_->frameReady();
    }

private:
    void clearInputViewport() {
        QMutexLocker locker(&window_->sliceMutex_);
        window_->inputViewport_ = {};
    }

    void drawSlice(VkCommandBuffer commandBuffer, const VkRect2D& framebuffer) {
        QSizeF referenceFrameSizeMm;
        MprCanvas::DisplayPlane displayPlane;
        {
            QMutexLocker locker(&window_->sliceMutex_);
            referenceFrameSizeMm = window_->referenceFrameSizeMm_;
            displayPlane = window_->displayPlane_;
        }
        const auto displaySpacing = vg::mpr_display::screenPixelSpacing(displayPlane, texturePixelSpacing_);
        const auto displayRaster = vg::mpr_display::textureSizeInScreenUv(displayPlane,
            {static_cast<double>(textureSize_.width()), static_cast<double>(textureSize_.height())});
        const auto displayFrameSize = vg::mpr_display::screenPhysicalSize(displayPlane,
            {referenceFrameSizeMm.width(), referenceFrameSizeMm.height()});
        const auto fitted = referenceFrameSizeMm.isEmpty()
            ? vg::mpr_display::fitImage(framebuffer.extent.width, framebuffer.extent.height,
                static_cast<std::uint32_t>(displayRaster.x), static_cast<std::uint32_t>(displayRaster.y),
                {displaySpacing.x, displaySpacing.y})
            : vg::mpr_display::fitRasterToReference(framebuffer.extent.width, framebuffer.extent.height,
                static_cast<std::uint32_t>(displayRaster.x), static_cast<std::uint32_t>(displayRaster.y),
                displaySpacing, displayFrameSize.x, displayFrameSize.y);
        const QSize size(static_cast<int>(framebuffer.extent.width), static_cast<int>(framebuffer.extent.height));
        const auto& limits = window_->physicalDeviceProperties()->limits;
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(size.width()), static_cast<float>(size.height()), 0.0f, 1.0f};
        if (!legalViewport(viewport, limits) || fitted.width <= 0.0 || fitted.height <= 0.0) {
            clearInputViewport();
            return;
        }
        const QSize displayTextureSize(static_cast<int>(displayRaster.x), static_cast<int>(displayRaster.y));
        const double maxZoom = inspectionZoom(fitted, displayTextureSize);
        const auto referenceImageBase = referenceFrameSizeMm.isEmpty()
            ? fitted : vg::mpr_display::fitPhysicalFrame(size.width(), size.height(),
                displayFrameSize.x, displayFrameSize.y);
        const bool fixedReferenceFrame = !referenceFrameSizeMm.isEmpty();
        SlicePush push{};
        ImageRect image;
        ImageRect referenceImage;
        std::optional<MprCanvas::CrosshairOverlay> overlay;
        std::optional<roi::SliceOutline> outline;
        {
            QMutexLocker locker(&window_->sliceMutex_);
            const auto& view = window_->view_;
            const double zoom = std::min(view.zoom, maxZoom);
            image = zoomedImageRect(fitted, size, zoom, view.centerUv);
            referenceImage = referenceImageBase;
            if (fixedReferenceFrame) {
                const auto centeredRaster = zoomedImageRect(fitted, size, zoom, {0.5, 0.5});
                referenceImage = vg::mpr_display::followImageZoomAndPan(
                    referenceImage, centeredRaster, image, zoom);
            }
            // Enter nearest-neighbor pixel inspection only once the displayed slice
            // reaches at least 1:1 (one screen pixel per slice pixel on both axes).
            // Keeping mipmapped linear sampling while minifying (< 1:1) avoids
            // point-sampling Moire and noise amplification on fine periodic features.
            const bool atOrAboveNative =
                image.width + 1e-6 >= displayTextureSize.width() &&
                image.height + 1e-6 >= displayTextureSize.height();
            const bool inspection = window_->wheelZoomEnabled_ && atOrAboveNative;
            window_->inputViewport_ = {size, fitted, maxZoom, referenceImage, std::nullopt, fixedReferenceFrame};
            push.endpointWindow = window_->endpointWindow_;
            const bool tinyFloatWindow = push.endpointWindow[3] != 0 && textureFormat_ == VK_FORMAT_R32_SFLOAT;
            const bool nearest = inspection || (tinyFloatWindow && !textureLinear_);
            push.endpointWindow[3] = tinyFloatWindow && !nearest ? 1.0f : 0.0f;
            push.windowLevel = {window_->windowCenter_, window_->windowWidth_,
                                textureFormat_ == VK_FORMAT_R16_UNORM ? 65535.0f : 1.0f, nearest ? 1.0f : 0.0f};
            if (window_->crosshairVisible_) overlay = window_->crosshair_;
            if (handledGeneration_ == window_->sliceGeneration_)
                outline = window_->reconstructionRoi_;
        }
        const auto scaleToReferenceFrame = [&](QPointF uvPoint) {
            return QPointF(0.5 + (uvPoint.x() - 0.5) * displayRaster.x * displaySpacing.x / displayFrameSize.x,
                           0.5 + (uvPoint.y() - 0.5) * displayRaster.y * displaySpacing.y / displayFrameSize.y);
        };
        const auto scaleDirectionToReferenceFrame = [&](QPointF direction) {
            return QPointF(direction.x() * displayRaster.x * displaySpacing.x / displayFrameSize.x,
                           direction.y() * displayRaster.y * displaySpacing.y / displayFrameSize.y);
        };
        if (overlay) {
            overlay->centerUv = screenUvFromReference(displayPlane, overlay->centerUv);
            overlay->firstDirectionUv = screenDirectionFromReference(displayPlane, overlay->firstDirectionUv);
            overlay->secondDirectionUv = screenDirectionFromReference(displayPlane, overlay->secondDirectionUv);
            if (fixedReferenceFrame) {
                overlay->centerUv = scaleToReferenceFrame(overlay->centerUv);
                overlay->firstDirectionUv = scaleDirectionToReferenceFrame(overlay->firstDirectionUv);
                overlay->secondDirectionUv = scaleDirectionToReferenceFrame(overlay->secondDirectionUv);
            }
        }
        if (outline) {
            for (std::size_t index = 0; index < outline->count; ++index) {
                const auto displayUv = screenUvFromReference(displayPlane,
                    {outline->displayUv[index].x, outline->displayUv[index].y});
                const auto scaled = !fixedReferenceFrame
                    ? QPointF(displayUv.x(), displayUv.y())
                    : scaleToReferenceFrame({displayUv.x(), displayUv.y()});
                outline->displayUv[index] = {scaled.x(), scaled.y()};
            }
        }
        {
            QMutexLocker locker(&window_->sliceMutex_);
            window_->inputViewport_.centerHitOverlay = overlay;
        }
        const auto scissor = imageScissor(image, size);
        if (scissor.extent.width == 0 || scissor.extent.height == 0)
            return;
        const vg::mpr_display::Uv screenOrigin{-image.x / image.width, -image.y / image.height};
        const vg::mpr_display::Uv screenStepX{1.0 / image.width, 0.0};
        const vg::mpr_display::Uv screenStepY{0.0, 1.0 / image.height};
        const auto sourceOrigin = vg::mpr_display::sampleUvFromScreenUv(displayPlane, screenOrigin);
        const auto sourceStepX = vg::mpr_display::sampleDirectionFromScreenDirection(displayPlane, screenStepX);
        const auto sourceStepY = vg::mpr_display::sampleDirectionFromScreenDirection(displayPlane, screenStepY);
        const std::array sourceUv{sourceOrigin.x, sourceOrigin.y, sourceStepX.x, sourceStepX.y};
        // An extreme but finite spacing ratio can make a fitted image less
        // than one representable pixel. Keep input live but don't send infs
        // to the shader; further zoom may bring the slice into range.
        const std::array uvValues{sourceUv[0], sourceUv[1], sourceUv[2], sourceUv[3], sourceStepY.x, sourceStepY.y};
        if (std::any_of(uvValues.begin(), uvValues.end(),
                        [](double v) { return !(std::abs(v) <= std::numeric_limits<float>::max()); }))
            return;
        std::transform(sourceUv.begin(), sourceUv.end(), push.uv.begin(), [](double v) { return static_cast<float>(v); });
        push.uvStepY = {static_cast<float>(sourceStepY.x), static_cast<float>(sourceStepY.y), 0.0f, 0.0f};
        if (overlay) {
            const auto overlayImage = fixedReferenceFrame ? referenceImage : image;
            bindScreenLine(push.firstLine, push.firstColor, overlayImage, overlay->centerUv,
                           overlay->firstDirectionUv, overlay->firstColor);
            bindScreenLine(push.secondLine, push.secondColor, overlayImage, overlay->centerUv,
                           overlay->secondDirectionUv, overlay->secondColor);
        }

        // Keep the Vulkan viewport framebuffer-sized even when the virtual
        // slice spans hundreds of thousands of pixels. Only clipped fragments
        // sample it, with display-to-texture UV supplied by push constants.
        functions_->vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        functions_->vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        functions_->vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        functions_->vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                             pipelineLayout_, 0, 1, &descriptorSet_, 0, nullptr);
        functions_->vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT,
                                       0, sizeof(push), &push);
        functions_->vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        if (outline) drawRoi(commandBuffer, framebuffer, fixedReferenceFrame ? referenceImage : image, *outline);
    }

    void drawRoi(VkCommandBuffer commandBuffer, const VkRect2D& framebuffer, const ImageRect& image,
                 const roi::SliceOutline& outline) {
        const float width = static_cast<float>(framebuffer.extent.width);
        const float height = static_cast<float>(framebuffer.extent.height);
        const roi::ClipRect clip{0.0f, 0.0f, width, height};
        const auto pixel = [&image](roi::Vec2 uv) -> roi::Vec2 {
            return {image.x + uv.x * image.width, image.y + uv.y * image.height};
        };
        std::array<roi::Segment, 6> segments;
        std::size_t count = 0;
        const auto edges = outline.count == 2 ? 1 : outline.count;
        for (std::size_t index = 0; index < edges; ++index) {
            const auto first = pixel(outline.displayUv[index]);
            const auto second = pixel(outline.displayUv[(index + 1) % outline.count]);
            if (const auto segment = roi::screenSegment(first, second, clip)) segments[count++] = *segment;
        }
        if (count) {
            functions_->vkCmdSetScissor(commandBuffer, 0, 1, &framebuffer);
            roiLines_.draw(*functions_, commandBuffer, width, height, clip, std::span(segments).first(count));
        }
    }


    void reportFailure(const QString& reason) {
        if (failureReported_) return;
        failureReported_ = true;
        QMetaObject::invokeMethod(window_, [window = window_, reason] {
            window->dispatchVulkanFailure(reason);
        }, Qt::QueuedConnection);
    }

    bool createDeviceResources() {
        VkDescriptorSetLayoutBinding samplerBinding{};
        samplerBinding.binding = 0;
        samplerBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        samplerBinding.descriptorCount = 1;
        samplerBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layoutInfo.bindingCount = 1;
        layoutInfo.pBindings = &samplerBinding;
        if (functions_->vkCreateDescriptorSetLayout(window_->device(), &layoutInfo, nullptr,
                                                    &descriptorSetLayout_) != VK_SUCCESS)
            return false;

        VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &descriptorSetLayout_;
        VkPushConstantRange sliceRange{};
        sliceRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        sliceRange.size = sizeof(SlicePush);
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &sliceRange;
        if (functions_->vkCreatePipelineLayout(window_->device(), &pipelineLayoutInfo, nullptr,
                                               &pipelineLayout_) != VK_SUCCESS)
            return false;

        VkDescriptorPoolSize poolSize{};
        poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSize.descriptorCount = 1;
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (functions_->vkCreateDescriptorPool(window_->device(), &poolInfo, nullptr,
                                               &descriptorPool_) != VK_SUCCESS)
            return false;

        VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocateInfo.descriptorPool = descriptorPool_;
        allocateInfo.descriptorSetCount = 1;
        allocateInfo.pSetLayouts = &descriptorSetLayout_;
        if (functions_->vkAllocateDescriptorSets(window_->device(), &allocateInfo, &descriptorSet_) != VK_SUCCESS)
            return false;

        return true;
    }

    void destroyDeviceResources() {
        if (!functions_)
            return;
        if (descriptorPool_ != VK_NULL_HANDLE)
            functions_->vkDestroyDescriptorPool(window_->device(), descriptorPool_, nullptr);
        if (pipelineLayout_ != VK_NULL_HANDLE)
            functions_->vkDestroyPipelineLayout(window_->device(), pipelineLayout_, nullptr);
        if (descriptorSetLayout_ != VK_NULL_HANDLE)
            functions_->vkDestroyDescriptorSetLayout(window_->device(), descriptorSetLayout_, nullptr);
        descriptorPool_ = VK_NULL_HANDLE;
        pipelineLayout_ = VK_NULL_HANDLE;
        descriptorSetLayout_ = VK_NULL_HANDLE;
        descriptorSet_ = VK_NULL_HANDLE;
    }

    bool createSwapChainResources() {
        const VkShaderModule vertexShader = createShaderModule(mpr_canvas_shader::kVertex,
                                                                mpr_canvas_shader::kVertexWordCount);
        const VkShaderModule fragmentShader = createShaderModule(mpr_canvas_shader::kFragment,
                                                                  mpr_canvas_shader::kFragmentWordCount);
        if (vertexShader == VK_NULL_HANDLE || fragmentShader == VK_NULL_HANDLE) {
            if (vertexShader != VK_NULL_HANDLE)
                functions_->vkDestroyShaderModule(window_->device(), vertexShader, nullptr);
            if (fragmentShader != VK_NULL_HANDLE)
                functions_->vkDestroyShaderModule(window_->device(), fragmentShader, nullptr);
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexShader;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragmentShader;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rasterization{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rasterization.polygonMode = VK_POLYGON_MODE_FILL;
        rasterization.cullMode = VK_CULL_MODE_NONE;
        rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterization.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = window_->sampleCountFlagBits();
        VkPipelineDepthStencilStateCreateInfo depthStencil{
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blendState{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blendState.attachmentCount = 1;
        blendState.pAttachments = &blendAttachment;
        const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamicState.dynamicStateCount = 2;
        dynamicState.pDynamicStates = dynamicStates;

        VkGraphicsPipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pipelineInfo.stageCount = 2;
        pipelineInfo.pStages = stages;
        pipelineInfo.pVertexInputState = &vertexInput;
        pipelineInfo.pInputAssemblyState = &inputAssembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &rasterization;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pDepthStencilState = &depthStencil;
        pipelineInfo.pColorBlendState = &blendState;
        pipelineInfo.pDynamicState = &dynamicState;
        pipelineInfo.layout = pipelineLayout_;
        pipelineInfo.renderPass = window_->defaultRenderPass();
        pipelineInfo.subpass = 0;

        const VkResult result = functions_->vkCreateGraphicsPipelines(window_->device(), VK_NULL_HANDLE, 1,
                                                                       &pipelineInfo, nullptr, &pipeline_);
        functions_->vkDestroyShaderModule(window_->device(), vertexShader, nullptr);
        functions_->vkDestroyShaderModule(window_->device(), fragmentShader, nullptr);
        if (result != VK_SUCCESS) {
            destroyPipeline();
            return false;
        }
        return true;
    }

    void destroyPipeline() {
        if (functions_)
            roiLines_.release(*functions_, window_->device());
        if (functions_ && pipeline_ != VK_NULL_HANDLE)
            functions_->vkDestroyPipeline(window_->device(), pipeline_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
    }

    VkShaderModule createShaderModule(const std::uint32_t* code, std::size_t wordCount) const {
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = wordCount * sizeof(std::uint32_t);
        info.pCode = code;
        VkShaderModule module = VK_NULL_HANDLE;
        if (functions_->vkCreateShaderModule(window_->device(), &info, nullptr, &module) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        return module;
    }

    std::optional<uint32_t> findMemoryType(uint32_t allowedTypes, VkMemoryPropertyFlags required,
                                          VkMemoryPropertyFlags preferred) const {
        std::optional<uint32_t> fallback;
        for (uint32_t index = 0; index < memoryProperties_.memoryTypeCount; ++index) {
            const auto flags = memoryProperties_.memoryTypes[index].propertyFlags;
            if (!(allowedTypes & (1u << index)) || (flags & required) != required)
                continue;
            if ((flags & preferred) == preferred)
                return index;
            if (!fallback)
                fallback = index;
        }
        return fallback;
    }

    bool createStagingBuffer(VkDeviceSize size) {
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = size;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (functions_->vkCreateBuffer(window_->device(), &bufferInfo, nullptr, &stagingBuffer_) != VK_SUCCESS)
            return false;
        VkMemoryRequirements requirements{};
        functions_->vkGetBufferMemoryRequirements(window_->device(), stagingBuffer_, &requirements);
        const auto memoryType = findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (!memoryType)
            return false;
        VkMemoryAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocateInfo.allocationSize = requirements.size;
        allocateInfo.memoryTypeIndex = *memoryType;
        if (functions_->vkAllocateMemory(window_->device(), &allocateInfo, nullptr, &stagingMemory_) != VK_SUCCESS)
            return false;
        if (functions_->vkBindBufferMemory(window_->device(), stagingBuffer_, stagingMemory_, 0) != VK_SUCCESS)
            return false;
        stagingSize_ = size;
        stagingCoherent_ = (memoryProperties_.memoryTypes[*memoryType].propertyFlags &
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        return true;
    }

    bool createTexture(QSize size, VkFormat format) {
        auto* instanceFunctions = window_->vulkanInstance()->functions();
        VkFormatProperties formatProperties{};
        instanceFunctions->vkGetPhysicalDeviceFormatProperties(window_->physicalDevice(), format, &formatProperties);
        const VkFormatFeatureFlags optimalFeatures = formatProperties.optimalTilingFeatures;
        const bool supportsLinear = (optimalFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        const bool supportsMipBlit = supportsLinear &&
            (optimalFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0 &&
            (optimalFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;

        uint32_t mipLevels = 1;
        VkImageUsageFlags imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (supportsMipBlit) {
            uint32_t desiredMips = 1;
            for (uint32_t dim = static_cast<uint32_t>(std::max(size.width(), size.height())); dim > 1; dim >>= 1)
                ++desiredMips;
            if (desiredMips > 1) {
                VkImageFormatProperties mipImageProperties{};
                const VkImageUsageFlags mipUsage = imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                if (instanceFunctions->vkGetPhysicalDeviceImageFormatProperties(
                        window_->physicalDevice(), format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                        mipUsage, 0, &mipImageProperties) == VK_SUCCESS &&
                    static_cast<uint32_t>(size.width()) <= mipImageProperties.maxExtent.width &&
                    static_cast<uint32_t>(size.height()) <= mipImageProperties.maxExtent.height) {
                    mipLevels = std::min(desiredMips, mipImageProperties.maxMipLevels);
                    if (mipLevels > 1)
                        imageUsage = mipUsage;
                }
            }
        }

        VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = format;
        imageInfo.extent = {static_cast<uint32_t>(size.width()), static_cast<uint32_t>(size.height()), 1};
        imageInfo.mipLevels = mipLevels;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = imageUsage;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageFormatProperties imageProperties{};
        const VkResult formatResult = instanceFunctions->vkGetPhysicalDeviceImageFormatProperties(
            window_->physicalDevice(), format, imageInfo.imageType, imageInfo.tiling,
            imageInfo.usage, imageInfo.flags, &imageProperties);
        if (formatResult != VK_SUCCESS || imageInfo.extent.width > imageProperties.maxExtent.width ||
            imageInfo.extent.height > imageProperties.maxExtent.height) {
            reportFailure(QStringLiteral("The Vulkan device does not support a %1 x %2 sampled upload image in %3.")
                              .arg(size.width()).arg(size.height())
                              .arg(format == VK_FORMAT_R16_UNORM ? QStringLiteral("R16_UNORM")
                                                               : QStringLiteral("R32_SFLOAT")));
            return false;
        }
        if (functions_->vkCreateImage(window_->device(), &imageInfo, nullptr, &textureImage_) != VK_SUCCESS)
            return false;

        VkMemoryRequirements requirements{};
        functions_->vkGetImageMemoryRequirements(window_->device(), textureImage_, &requirements);
        const auto memoryType = findMemoryType(requirements.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!memoryType)
            return false;
        VkMemoryAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocateInfo.allocationSize = requirements.size;
        allocateInfo.memoryTypeIndex = *memoryType;
        if (functions_->vkAllocateMemory(window_->device(), &allocateInfo, nullptr, &textureMemory_) != VK_SUCCESS)
            return false;
        if (functions_->vkBindImageMemory(window_->device(), textureImage_, textureMemory_, 0) != VK_SUCCESS)
            return false;

        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = textureImage_;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.levelCount = mipLevels;
        viewInfo.subresourceRange.layerCount = 1;
        if (functions_->vkCreateImageView(window_->device(), &viewInfo, nullptr, &textureView_) != VK_SUCCESS)
            return false;

        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        const VkFilter filter = supportsLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        samplerInfo.magFilter = filter;
        textureLinear_ = supportsLinear;
        samplerInfo.minFilter = filter;
        samplerInfo.mipmapMode = mipLevels > 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = mipLevels > 1 ? static_cast<float>(mipLevels - 1) : 0.0f;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (functions_->vkCreateSampler(window_->device(), &samplerInfo, nullptr, &textureSampler_) != VK_SUCCESS)
            return false;

        VkDescriptorImageInfo descriptorImage{};
        descriptorImage.sampler = textureSampler_;
        descriptorImage.imageView = textureView_;
        descriptorImage.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptorSet_;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &descriptorImage;
        functions_->vkUpdateDescriptorSets(window_->device(), 1, &write, 0, nullptr);
        textureSize_ = size;
        textureFormat_ = format;
        textureMipLevels_ = mipLevels;
        textureLayout_ = VK_IMAGE_LAYOUT_UNDEFINED;
        return true;
    }

    void destroyStagingBuffer() {
        if (stagingBuffer_ != VK_NULL_HANDLE)
            functions_->vkDestroyBuffer(window_->device(), stagingBuffer_, nullptr);
        if (stagingMemory_ != VK_NULL_HANDLE)
            functions_->vkFreeMemory(window_->device(), stagingMemory_, nullptr);
        stagingBuffer_ = VK_NULL_HANDLE;
        stagingMemory_ = VK_NULL_HANDLE;
        stagingSize_ = 0;
        stagingCoherent_ = false;
    }

    void destroyTexture() {
        if (!functions_)
            return;
        destroyStagingBuffer();
        if (textureSampler_ != VK_NULL_HANDLE)
            functions_->vkDestroySampler(window_->device(), textureSampler_, nullptr);
        if (textureView_ != VK_NULL_HANDLE)
            functions_->vkDestroyImageView(window_->device(), textureView_, nullptr);
        if (textureImage_ != VK_NULL_HANDLE)
            functions_->vkDestroyImage(window_->device(), textureImage_, nullptr);
        if (textureMemory_ != VK_NULL_HANDLE)
            functions_->vkFreeMemory(window_->device(), textureMemory_, nullptr);
        textureSampler_ = VK_NULL_HANDLE;
        textureView_ = VK_NULL_HANDLE;
        textureImage_ = VK_NULL_HANDLE;
        textureMemory_ = VK_NULL_HANDLE;
        textureSize_ = {};
        textureFormat_ = VK_FORMAT_UNDEFINED;
        textureMipLevels_ = 1;
        textureLayout_ = VK_IMAGE_LAYOUT_UNDEFINED;
        textureReady_ = false;
    }

    bool uploadTexture(const std::uint8_t* source, std::size_t sourceSize,
                       uint32_t width, uint32_t height) {
        const VkDeviceSize uploadSize = static_cast<VkDeviceSize>(sourceSize);
        if (stagingBuffer_ == VK_NULL_HANDLE || stagingSize_ != uploadSize) {
            destroyStagingBuffer();
            if (!createStagingBuffer(uploadSize))
                return false;
        }

        void* mapped = nullptr;
        if (functions_->vkMapMemory(window_->device(), stagingMemory_, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
            return false;
        std::memcpy(mapped, source, sourceSize);

        if (!stagingCoherent_) {
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = stagingMemory_;
            range.size = VK_WHOLE_SIZE;
            if (functions_->vkFlushMappedMemoryRanges(window_->device(), 1, &range) != VK_SUCCESS) {
                functions_->vkUnmapMemory(window_->device(), stagingMemory_);
                return false;
            }
        }
        functions_->vkUnmapMemory(window_->device(), stagingMemory_);

        const VkCommandBuffer commandBuffer = window_->currentCommandBuffer();
        VkImageMemoryBarrier toTransfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toTransfer.srcAccessMask = textureLayout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                       ? VK_ACCESS_SHADER_READ_BIT : 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = textureLayout_;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = textureImage_;
        toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.baseMipLevel = 0;
        toTransfer.subresourceRange.levelCount = textureMipLevels_;
        toTransfer.subresourceRange.layerCount = 1;
        functions_->vkCmdPipelineBarrier(commandBuffer,
                                         textureLayout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                             ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                             : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                         &toTransfer);

        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {width, height, 1};
        functions_->vkCmdCopyBufferToImage(commandBuffer, stagingBuffer_, textureImage_,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        if (textureMipLevels_ <= 1) {
            VkImageMemoryBarrier toShader{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toShader.image = textureImage_;
            toShader.subresourceRange = toTransfer.subresourceRange;
            functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                             &toShader);
        } else {
            VkImageMemoryBarrier mipBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            mipBarrier.image = textureImage_;
            mipBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            mipBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            mipBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            mipBarrier.subresourceRange.levelCount = 1;
            mipBarrier.subresourceRange.layerCount = 1;

            int32_t mipWidth = static_cast<int32_t>(width);
            int32_t mipHeight = static_cast<int32_t>(height);
            for (uint32_t level = 1; level < textureMipLevels_; ++level) {
                mipBarrier.subresourceRange.baseMipLevel = level - 1;
                mipBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                mipBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                mipBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                mipBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                                 &mipBarrier);

                const int32_t nextWidth = mipWidth > 1 ? mipWidth / 2 : 1;
                const int32_t nextHeight = mipHeight > 1 ? mipHeight / 2 : 1;
                VkImageBlit blit{};
                blit.srcOffsets[0] = {0, 0, 0};
                blit.srcOffsets[1] = {mipWidth, mipHeight, 1};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1};
                blit.dstOffsets[0] = {0, 0, 0};
                blit.dstOffsets[1] = {nextWidth, nextHeight, 1};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
                functions_->vkCmdBlitImage(commandBuffer,
                                           textureImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                           textureImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           1, &blit, VK_FILTER_LINEAR);

                mipBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                mipBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                mipBarrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                mipBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                                 &mipBarrier);
                mipWidth = nextWidth;
                mipHeight = nextHeight;
            }

            mipBarrier.subresourceRange.baseMipLevel = textureMipLevels_ - 1;
            mipBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            mipBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            mipBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mipBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            functions_->vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                             &mipBarrier);
        }
        textureLayout_ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return true;
    }

    void updateTexture() {
        std::uint64_t generation = 0;
        QSize size;
        vg::mpr_display::PixelSpacing spacing;
        VkFormat format = VK_FORMAT_UNDEFINED;
        std::vector<std::uint8_t> pixels;
        QString error;
        {
            QMutexLocker locker(&window_->sliceMutex_);
            generation = window_->sliceGeneration_;
            if (handledGeneration_ == generation)
                return;
            const auto& slice = window_->slice_;
            spacing = window_->slicePixelSpacing_;
            if (!slice.empty()) {
                const auto maxSize = std::numeric_limits<std::size_t>::max();
                const auto maxDimension = std::min<std::size_t>(std::numeric_limits<int>::max(),
                    window_->physicalDeviceProperties()->limits.maxImageDimension2D);
                const auto width = slice.width();
                const auto height = slice.height();
                const auto rowBytes = slice.rowBytes();
                const auto scalarType = slice.scalarType();
                const auto bytesPerSample = vg::imaging::ScalarTypeSize(scalarType);
                if (!vg::imaging::IsSliceBufferScalarType(scalarType) || width == 0 || height == 0 ||
                    width > maxSize / bytesPerSample || rowBytes != width * bytesPerSample ||
                    height > maxSize / rowBytes || slice.byteSize() != rowBytes * height) {
                    error = QStringLiteral("MPR requires a tightly packed UInt16 or Float32 slice.");
                } else if (width > maxDimension || height > maxDimension) {
                    error = QStringLiteral("MPR slice dimensions exceed the Vulkan device's 2D image limit.");
                } else {
                    size = QSize(static_cast<int>(width), static_cast<int>(height));
                    format = scalarType == vg::imaging::ScalarType::UInt16 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R32_SFLOAT;
                    try {
                        pixels.assign(slice.data(), slice.data() + slice.byteSize());
                    } catch (const std::bad_alloc&) {
                        error = QStringLiteral("Host memory allocation failed while copying the MPR slice for Vulkan upload.");
                    }
                }
            }
        }

        // Resource replacement waits for previous frames before destroying/reusing staging memory.
        if (textureImage_ != VK_NULL_HANDLE) {
            const VkResult result = functions_->vkDeviceWaitIdle(window_->device());
            if (result != VK_SUCCESS) {
                textureReady_ = false;
                reportFailure(QStringLiteral("Waiting for the Vulkan device before replacing MPR resources failed (VkResult %1).")
                                  .arg(static_cast<int>(result)));
                return;
            }
        }
        handledGeneration_ = generation;
        if (pixels.empty()) {
            destroyTexture();
            if (!error.isEmpty())
                reportFailure(error);
            return;
        }

        if (textureImage_ == VK_NULL_HANDLE || textureSize_ != size || textureFormat_ != format) {
            destroyTexture();
            if (!createTexture(size, format)) {
                reportFailure(QStringLiteral("Failed to create Vulkan texture resources for the MPR slice."));
                destroyTexture();
                return;
            }
        }
        textureReady_ = uploadTexture(pixels.data(), pixels.size(), static_cast<uint32_t>(size.width()),
                                      static_cast<uint32_t>(size.height()));
        if (!textureReady_) {
            reportFailure(QStringLiteral("Failed to stage the MPR slice for Vulkan texture upload."));
            destroyTexture();
        } else {
            texturePixelSpacing_ = spacing;
        }
    }

    MprCanvas* window_ = nullptr;
    QColor accent_;
    QVulkanDeviceFunctions* functions_ = nullptr;
    VkPhysicalDeviceMemoryProperties memoryProperties_{};
    roi::Lines roiLines_;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet_ = VK_NULL_HANDLE;
    VkImage textureImage_ = VK_NULL_HANDLE;
    VkDeviceMemory textureMemory_ = VK_NULL_HANDLE;
    VkImageView textureView_ = VK_NULL_HANDLE;
    VkSampler textureSampler_ = VK_NULL_HANDLE;
    VkImageLayout textureLayout_ = VK_IMAGE_LAYOUT_UNDEFINED;
    QSize textureSize_;
    vg::mpr_display::PixelSpacing texturePixelSpacing_;
    VkFormat textureFormat_ = VK_FORMAT_UNDEFINED;
    uint32_t textureMipLevels_ = 1;
    bool textureLinear_ = false;
    bool textureReady_ = false;
    bool failureReported_ = false;
    VkBuffer stagingBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE;
    VkDeviceSize stagingSize_ = 0;
    bool stagingCoherent_ = false;
    std::optional<std::uint64_t> handledGeneration_;
};

MprCanvas::MprCanvas(QColor accent, QVulkanInstance* instance)
    : accent_(accent) {
    setVulkanInstance(instance);
    setMinimumSize(QSize(180, 140));
}

MprCanvas::~MprCanvas() {
    // Don't call into a potentially already-destroying owner during native
    // window teardown. Live Hide/clear/capture-loss still reports End.
    rightDragHandler_ = {};
    centerDragHandler_ = {};
    endDrag(dragPosition_, true);
    destroy();
}

void MprCanvas::setImage(QImage image) {
    Q_UNUSED(image);
    setSlice({});
    QMetaObject::invokeMethod(this, [this] {
        dispatchVulkanFailure(QStringLiteral("MprCanvas::setImage(QImage) is compatibility-only and does not feed the MPR display path; submit a vg::imaging::SliceBuffer with setSlice()."));
    }, Qt::QueuedConnection);
}

void MprCanvas::setSlice(vg::imaging::SliceBuffer slice) {
    setSlice(std::move(slice), 1.0, 1.0);
}

void MprCanvas::setSlice(vg::imaging::SliceBuffer slice, double pixelSpacingX, double pixelSpacingY) {
    const bool clearing = slice.empty();
    {
        QMutexLocker locker(&sliceMutex_);
        if (!clearing && !slice_.empty() && slice.width() > 0 && slice.height() > 0) {
            const auto oldDisplaySize = vg::mpr_display::textureSizeInScreenUv(displayPlane_,
                {static_cast<double>(slice_.width()), static_cast<double>(slice_.height())});
            const auto oldDisplaySpacing = vg::mpr_display::screenPixelSpacing(displayPlane_, slicePixelSpacing_);
            const double centerOffsetX = (view_.centerUv.x() - 0.5) * oldDisplaySize.x * oldDisplaySpacing.x;
            const double centerOffsetY = (view_.centerUv.y() - 0.5) * oldDisplaySize.y * oldDisplaySpacing.y;
            const auto nextSpacing = vg::mpr_display::pixelSpacingOrSquare({pixelSpacingX, pixelSpacingY});
            const auto nextDisplaySize = vg::mpr_display::textureSizeInScreenUv(displayPlane_,
                {static_cast<double>(slice.width()), static_cast<double>(slice.height())});
            const auto nextDisplaySpacing = vg::mpr_display::screenPixelSpacing(displayPlane_, nextSpacing);
            view_.centerUv = {0.5 + centerOffsetX / (nextDisplaySize.x * nextDisplaySpacing.x),
                              0.5 + centerOffsetY / (nextDisplaySize.y * nextDisplaySpacing.y)};
        }
        slice_ = std::move(slice);
        slicePixelSpacing_ = vg::mpr_display::pixelSpacingOrSquare({pixelSpacingX, pixelSpacingY});
        reconstructionRoi_.reset();
        if (clearing) {
            view_ = {};
            inputViewport_ = {};
            crosshair_.reset();
        }
        ++sliceGeneration_;
    }
    if (clearing) {
        QMetaObject::invokeMethod(this, [this] { endDrag(dragPosition_, true); }, Qt::QueuedConnection);
    }
    requestSliceRedraw();
}

bool MprCanvas::copyExportSnapshot(ExportSnapshot* snapshot, QString* error) const {
    if (!snapshot) {
        if (error) *error = QStringLiteral("缺少切片导出目标。");
        return false;
    }

    ExportSnapshot pending;
    {
        QMutexLocker locker(&sliceMutex_);
        if (slice_.empty()) {
            if (error) *error = QStringLiteral("当前视图没有可保存的切片。");
            return false;
        }

        const auto pixelBytes = vg::imaging::ScalarTypeSize(slice_.scalarType());
        if (!vg::imaging::IsSliceBufferScalarType(slice_.scalarType()) || !pixelBytes ||
            slice_.width() == 0 || slice_.height() == 0 ||
            slice_.width() > std::numeric_limits<std::size_t>::max() / pixelBytes ||
            slice_.rowBytes() != slice_.width() * pixelBytes ||
            slice_.height() > std::numeric_limits<std::size_t>::max() / slice_.rowBytes() ||
            slice_.byteSize() != slice_.rowBytes() * slice_.height()) {
            if (error) *error = QStringLiteral("当前切片像素布局无效，无法导出。");
            return false;
        }

        pending.width = slice_.width();
        pending.height = slice_.height();
        pending.rowBytes = slice_.rowBytes();
        pending.scalarType = slice_.scalarType();
        pending.pixelSpacingX = slicePixelSpacing_.x;
        pending.pixelSpacingY = slicePixelSpacing_.y;
        pending.displayPlane = displayPlane_;
        try {
            pending.pixels.assign(slice_.data(), slice_.data() + slice_.byteSize());
        } catch (const std::bad_alloc&) {
            if (error) *error = QStringLiteral("无法分配切片导出缓冲区。");
            return false;
        } catch (const std::length_error&) {
            if (error) *error = QStringLiteral("切片导出缓冲区超出可表示范围。");
            return false;
        }
    }

    *snapshot = std::move(pending);
    if (error) error->clear();
    return true;
}

void MprCanvas::setWindowLevel(float level, float width) {
    if (!std::isfinite(level))
        level = 0.0f;
    if (!std::isfinite(width) || width <= 0.0f)
        width = 1.0f;
    else
        width = std::max(width, std::numeric_limits<float>::min());
    {
        QMutexLocker locker(&sliceMutex_);
        if (endpointWindow_[2] == 0 && windowCenter_ == level && windowWidth_ == width)
            return;
        endpointWindow_ = {};
        windowCenter_ = level;
        windowWidth_ = width;
    }
    // Do not touch sliceGeneration_: the current texture stays on the GPU.
    requestSliceRedraw();
}

void MprCanvas::setWindowEndpoints(float low, float high) {
    if (!std::isfinite(low) || !std::isfinite(high) || !(low < high))
        return;
    const double span = double(high) - low;
    const float scale = span < 0x1p-100 ? 0x1p64f : span > 0x1p100 ? 0x1p-64f : 1.0f;
    const bool resolvesSubnormals = std::max(std::abs(low), std::abs(high)) <= 256 * std::numeric_limits<float>::min();
    const std::array<float, 4> window{float(double(low) * scale), float(double(high) * scale),
                                      scale, resolvesSubnormals ? 1.0f : 0.0f};
    {
        QMutexLocker locker(&sliceMutex_);
        if (endpointWindow_ == window) return;
        endpointWindow_ = window;
    }
    requestSliceRedraw();
}

void MprCanvas::setWheelZoomEnabled(bool enabled) {
    {
        QMutexLocker locker(&sliceMutex_);
        if (wheelZoomEnabled_ == enabled)
            return;
        wheelZoomEnabled_ = enabled;
    }
    requestSliceRedraw();
    if (!enabled)
        endDrag(dragPosition_, true);
}

void MprCanvas::setDisplayPlane(DisplayPlane plane) {
    QMutexLocker locker(&sliceMutex_);
    if (displayPlane_ == plane) return;
    displayPlane_ = plane;
    view_ = {};
    locker.unlock();
    requestSliceRedraw();
}

void MprCanvas::resetZoomToFit() {
    {
        QMutexLocker locker(&sliceMutex_);
        if (view_.zoom == 1.0 && view_.centerUv == QPointF(0.5, 0.5))
            return;
        view_ = {};
    }
    requestSliceRedraw();
    if (onZoomChanged) onZoomChanged(1.0);
}

double MprCanvas::zoomFactor() const {
    QMutexLocker locker(&sliceMutex_);
    return view_.zoom;
}

void MprCanvas::zoomBy(double factor) {
    if (!std::isfinite(factor) || factor <= 0.0) return;
    bool changed = false;
    double zoom = 1.0;
    {
        QMutexLocker locker(&sliceMutex_);
        if (slice_.empty() || inputViewport_.framebuffer.isEmpty()) return;
        const auto current = std::min(view_.zoom, inputViewport_.maxZoom);
        zoom = std::clamp(current * factor, 1.0, inputViewport_.maxZoom);
        if (zoom != current) {
            const auto image = zoomedImageRect(inputViewport_.fit, inputViewport_.framebuffer, current, view_.centerUv);
            const QPointF center(inputViewport_.framebuffer.width() * 0.5, inputViewport_.framebuffer.height() * 0.5);
            view_ = {zoom, zoomCenterAt(inputViewport_.fit, inputViewport_.framebuffer, image, center, zoom)};
            changed = true;
        }
    }
    if (changed && isExposed()) requestUpdate();
    if (onZoomChanged) onZoomChanged(zoom);
}

void MprCanvas::setReferenceFrameSizeMm(double width, double height) {
    QMutexLocker locker(&sliceMutex_);
    QSizeF next;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0)
        next = {};
    else
        next = QSizeF(width, height);
    if (referenceFrameSizeMm_ == next) return;
    referenceFrameSizeMm_ = next;
    view_ = {};
    locker.unlock();
    requestSliceRedraw();
}

void MprCanvas::setRightDragHandler(RightDragHandler handler) {
    const QPointer<MprCanvas> guard(this);
    if (dragButton_ == Qt::RightButton)
        endDrag(dragPosition_, true);
    if (guard)
        rightDragHandler_ = std::move(handler);
}

void MprCanvas::setCenterDragHandler(CenterDragHandler handler) {
    const QPointer<MprCanvas> guard(this);
    if (dragCenter_)
        endDrag(dragPosition_, true);
    if (guard)
        centerDragHandler_ = std::move(handler);
}

void MprCanvas::setCenterDragButton(Qt::MouseButton button) {
    if (centerDragButton_ == button) return;
    const QPointer<MprCanvas> guard(this);
    endDrag(dragPosition_, true);
    if (guard) centerDragButton_ = button;
}

void MprCanvas::setCrosshairOverlay(std::optional<CrosshairOverlay> overlay) {
    {
        QMutexLocker locker(&sliceMutex_);
        crosshair_ = std::move(overlay);
    }
    requestSliceRedraw();
}

void MprCanvas::setCrosshairVisible(bool visible) {
    {
        QMutexLocker locker(&sliceMutex_);
        if (crosshairVisible_ == visible) return;
        crosshairVisible_ = visible;
    }
    requestSliceRedraw();
}

bool MprCanvas::crosshairVisible() const {
    QMutexLocker locker(&sliceMutex_);
    return crosshairVisible_ && crosshair_.has_value() &&
        crosshair_->firstColor.isValid() && crosshair_->secondColor.isValid();
}

void MprCanvas::setReconstructionRoiOverlay(std::optional<roi::SliceOutline> outline) {
    if (outline && (outline->count < 2 || outline->count > outline->displayUv.size())) outline.reset();
    {
        QMutexLocker locker(&sliceMutex_);
        reconstructionRoi_ = slice_.empty() ? std::nullopt : std::move(outline);
    }
    requestSliceRedraw();
}

bool MprCanvas::event(QEvent* event) {
    switch (event->type()) {
    case QEvent::ContextMenu: {
        QMutexLocker locker(&sliceMutex_);
        if (wheelZoomEnabled_ && rightDragHandler_) {
            event->accept();
            return true;
        }
        break;
    }
    case QEvent::UngrabMouse:
    case QEvent::WindowDeactivate:
    case QEvent::Hide: {
        const QPointer<MprCanvas> guard(this);
        const bool handled = QVulkanWindow::event(event);
        if (guard)
            endDrag(dragPosition_, true);
        return handled;
    }
    default:
        break;
    }
    return QVulkanWindow::event(event);
}

void MprCanvas::wheelEvent(QWheelEvent* event) {
    const auto position = event->position();
    const auto logicalSize = size();
    const double notches = wheelNotches(*event);
    if (event->modifiers() != Qt::NoModifier || notches == 0.0 ||
        !(position.x() >= 0.0 && position.x() < logicalSize.width() &&
          position.y() >= 0.0 && position.y() < logicalSize.height())) {
        QVulkanWindow::wheelEvent(event);
        return;
    }

    bool handled = false;
    bool changed = false;
    {
        QMutexLocker locker(&sliceMutex_);
        const auto& input = inputViewport_;
        if (wheelZoomEnabled_ && !slice_.empty() && !input.framebuffer.isEmpty()) {
            handled = true;
            const double currentZoom = std::min(view_.zoom, input.maxZoom);
            const double factor = std::pow(zoomPerNotch, std::clamp(notches, -64.0, 64.0));
            double targetZoom = std::clamp(currentZoom * factor, 1.0, input.maxZoom);
            if (targetZoom <= 1.0 + 1e-9)
                targetZoom = 1.0; // A reversed high-resolution gesture should recover exact fit.
            if (targetZoom != currentZoom) {
                // The event is in window-local DIPs. Use the swapchain's
                // actual pixel extent instead of assuming a rounded DPR.
                const auto cursor = framebufferPoint(position, logicalSize, input.framebuffer);
                const auto fitted = input.fit;
                const auto current = zoomedImageRect(fitted, input.framebuffer, currentZoom, view_.centerUv);
                view_ = {targetZoom, zoomCenterAt(fitted, input.framebuffer, current, cursor, targetZoom)};
                changed = true;
            }
        }
    }
    if (!handled) {
        QVulkanWindow::wheelEvent(event);
        return;
    }
    event->accept();
    if (changed && isExposed())
        requestUpdate(); // Already on the window thread, no new slice generation.
    if (changed && onZoomChanged) onZoomChanged(zoomFactor());
}

void MprCanvas::mousePressEvent(QMouseEvent* event) {
    if (dragButton_ != Qt::NoButton) {
        event->accept(); // Keep the active gesture until its own button is released.
        return;
    }
    bool ready = false;
    {
        QMutexLocker locker(&sliceMutex_);
        ready = wheelZoomEnabled_ && !slice_.empty() && !inputViewport_.framebuffer.isEmpty();
    }
    const auto sourceButton = event->button();
    const auto button = sourceButton == Qt::LeftButton &&
            event->modifiers().testFlag(Qt::ControlModifier)
        ? Qt::RightButton : sourceButton;
    const bool canDragCenter = centerDragHandler_ && button == centerDragButton_;
    if (!ready || !(button == Qt::LeftButton || (button == Qt::RightButton && (canDragCenter || rightDragHandler_)))) {
        QVulkanWindow::mousePressEvent(event);
        return;
    }
    const auto position = event->position();
    if (canDragCenter || (button == Qt::RightButton && rightDragHandler_)) {
        QMutexLocker locker(&sliceMutex_);
        dragDisplayPlane_ = displayPlane_;
        const auto& input = inputViewport_;
        const auto image = zoomedImageRect(input.fit, input.framebuffer,
            std::min(view_.zoom, input.maxZoom), view_.centerUv);
        if (!input.framebuffer.isEmpty() && image.width > 0.0 && image.height > 0.0) {
            dragImage_ = image;
            dragCenterHitImage_ = input.centerHitImage.width > 0.0 && input.centerHitImage.height > 0.0
                ? (input.fixedReferenceFrame ? input.centerHitImage
                    : zoomedImageRect(input.centerHitImage, input.framebuffer,
                        std::min(view_.zoom, input.maxZoom), view_.centerUv))
                : image;
            dragCenterHitOverlay_ = input.centerHitOverlay;
            dragLogicalSize_ = size();
            dragFramebufferSize_ = input.framebuffer;
            dragMappingFrozen_ = true;
        }
    }
    std::optional<RightDragEvent> begin;
    const auto centerBegin = canDragCenter ? centerDragStep(CenterDragEvent::Phase::Begin, position, position, button)
                                           : std::nullopt;
    if (centerBegin) {
        dragUv_ = centerBegin->uv;
    } else if (button == Qt::RightButton) {
        if (!rightDragHandler_ || !(begin = rightDragStep(RightDragEvent::Phase::Begin, position, position))) {
            dragMappingFrozen_ = false;
            QVulkanWindow::mousePressEvent(event);
            return;
        }
        dragUv_ = begin->uv;
    }
    dragPressUv_ = dragUv_;
    // Native grab delivers releases outside the child QWindow. On platforms
    // without explicit native grabs, the normal Qt press grab may still work.
    mouseGrabbed_ = isExposed() && setMouseGrabEnabled(true);
    dragButton_ = button;
    dragSourceButton_ = sourceButton;
    dragCenter_ = centerBegin.has_value();
    dragPosition_ = position;
    event->accept();
    if (begin) {
        const auto handler = rightDragHandler_;
        handler(*begin);
    } else if (centerBegin) {
        const auto handler = centerDragHandler_;
        handler(*centerBegin);
    }
}

void MprCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    // Qt delivers a double-click instead of a second press; it can also
    // start a drag. Never route other buttons through the MPR handler.
    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)
        mousePressEvent(event);
    else
        QVulkanWindow::mouseDoubleClickEvent(event);
}

void MprCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (dragButton_ == Qt::NoButton) {
        QVulkanWindow::mouseMoveEvent(event);
        return;
    }
    event->accept();
    if (!event->buttons().testFlag(dragSourceButton_)) {
        endDrag(dragPosition_, true);
        return;
    }
    const QPointer<MprCanvas> guard(this);
    if (!updateDrag(event->position()) && guard)
        endDrag(dragPosition_, true);
}

void MprCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (dragButton_ == Qt::NoButton || event->button() != dragSourceButton_) {
        QVulkanWindow::mouseReleaseEvent(event);
        return;
    }
    event->accept();
    endDrag(event->position(), false);
}

std::optional<MprCanvas::DragCoordinates> MprCanvas::dragCoordinates(QPointF from, QPointF to,
                                                                   bool requireCenterHit) {
    const auto logical = dragMappingFrozen_ ? dragLogicalSize_ : size();
    QMutexLocker locker(&sliceMutex_);
    const auto& input = inputViewport_;
    const QSize framebuffer = dragMappingFrozen_ ? dragFramebufferSize_ : input.framebuffer;
    if (logical.isEmpty() || framebuffer.isEmpty() || slice_.empty())
        return std::nullopt;
    const auto image = dragMappingFrozen_ ? dragImage_ :
        zoomedImageRect(input.fit, input.framebuffer,
            std::min(view_.zoom, input.maxZoom), view_.centerUv);
    const auto centerHitImage = dragMappingFrozen_ ? dragCenterHitImage_ :
        (input.centerHitImage.width > 0.0 && input.centerHitImage.height > 0.0
            ? (input.fixedReferenceFrame ? input.centerHitImage
                : zoomedImageRect(input.centerHitImage, input.framebuffer,
                    std::min(view_.zoom, input.maxZoom), view_.centerUv))
            : image);
    const auto& centerHitOverlay = dragMappingFrozen_ ? dragCenterHitOverlay_ : input.centerHitOverlay;
    if (requireCenterHit && (!centerHitOverlay ||
        !hitsCenter(to, logical, framebuffer, centerHitImage, *centerHitOverlay)))
        return std::nullopt;
    const QPointF delta((to.x() - from.x()) / logical.width(), (to.y() - from.y()) / logical.height());
    return DragCoordinates{imageUv(image, framebufferPoint(from, logical, framebuffer)),
                           imageUv(image, framebufferPoint(to, logical, framebuffer)), delta};
}

std::optional<MprCanvas::RightDragEvent> MprCanvas::rightDragStep(RightDragEvent::Phase phase,
                                                                QPointF from, QPointF to) {
    const auto step = dragCoordinates(from, to, false);
    if (!step)
        return std::nullopt;
    const auto pressUv = phase == RightDragEvent::Phase::Begin ? step->previousUv : dragPressUv_;
    return RightDragEvent{phase, from, to,
        referenceUvFromScreen(dragDisplayPlane_, pressUv),
        referenceUvFromScreen(dragDisplayPlane_, step->previousUv),
        referenceUvFromScreen(dragDisplayPlane_, step->uv), step->viewportDelta,
        framebufferPoint(to, dragLogicalSize_, dragFramebufferSize_),
        framebufferPoint(from, dragLogicalSize_, dragFramebufferSize_), dragFramebufferSize_,
        dragImage_, dragDisplayPlane_, false};
}

std::optional<MprCanvas::CenterDragEvent> MprCanvas::centerDragStep(CenterDragEvent::Phase phase,
                                                                  QPointF from, QPointF to, Qt::MouseButton button) {
    const auto step = dragCoordinates(from, to, phase == CenterDragEvent::Phase::Begin);
    if (!step)
        return std::nullopt;
    const auto previousUv = referenceUvFromScreen(dragDisplayPlane_, step->previousUv);
    const auto uv = referenceUvFromScreen(dragDisplayPlane_, step->uv);
    return CenterDragEvent{phase, from, to, previousUv, uv, uv - previousUv, button};
}

bool MprCanvas::updateDrag(QPointF position) {
    if (dragCenter_) {
        const auto step = centerDragStep(CenterDragEvent::Phase::Update, dragPosition_, position, dragButton_);
        if (!step)
            return false;
        dragPosition_ = position;
        dragUv_ = step->uv;
        const auto handler = centerDragHandler_;
        if (handler)
            handler(*step);
        return true;
    }
    if (dragButton_ == Qt::RightButton) {
        const auto step = rightDragStep(RightDragEvent::Phase::Update, dragPosition_, position);
        if (!step)
            return false;
        dragPosition_ = position;
        dragUv_ = step->uv;
        const auto handler = rightDragHandler_;
        if (handler)
            handler(*step);
        return true;
    }
    const auto logical = size();
    bool moved = false;
    {
        QMutexLocker locker(&sliceMutex_);
        const auto& input = inputViewport_;
        if (logical.isEmpty() || input.framebuffer.isEmpty() || slice_.empty())
            return false;
        const auto image = zoomedImageRect(input.fit, input.framebuffer,
            std::min(view_.zoom, input.maxZoom), view_.centerUv);
        const auto delta = framebufferPoint(position - dragPosition_, logical, input.framebuffer);
        const double x = boundedOrigin(image.x + delta.x(), image.width, input.framebuffer.width());
        const double y = boundedOrigin(image.y + delta.y(), image.height, input.framebuffer.height());
        moved = x != image.x || y != image.y;
        if (moved)
            view_.centerUv = imageUv({x, y, image.width, image.height},
                {input.framebuffer.width() * 0.5, input.framebuffer.height() * 0.5});
    }
    dragPosition_ = position;
    if (moved && isExposed())
        requestUpdate();
    return true;
}

void MprCanvas::endDrag(QPointF position, bool canceled) {
    if (dragButton_ == Qt::NoButton)
        return;
    std::optional<RightDragEvent> end;
    RightDragHandler handler;
    std::optional<CenterDragEvent> centerEnd;
    CenterDragHandler centerHandler;
    if (dragCenter_) {
        if (!canceled)
            centerEnd = centerDragStep(CenterDragEvent::Phase::End, dragPosition_, position, dragButton_);
        if (!centerEnd)
            centerEnd = CenterDragEvent{CenterDragEvent::Phase::Cancel, dragPosition_, dragPosition_, dragUv_, dragUv_, {}, dragButton_};
        centerHandler = centerDragHandler_;
    } else if (dragButton_ == Qt::RightButton) {
        if (!canceled)
            end = rightDragStep(RightDragEvent::Phase::End, dragPosition_, position);
        if (!end)
            end = RightDragEvent{RightDragEvent::Phase::End, dragPosition_, dragPosition_,
                                 dragPressUv_, dragUv_, dragUv_, {}, {}, {}, dragFramebufferSize_,
                                 dragImage_, dragDisplayPlane_, true};
        handler = rightDragHandler_;
    } else if (!canceled) {
        updateDrag(position);
    }
    dragButton_ = Qt::NoButton;
    dragSourceButton_ = Qt::NoButton;
    dragCenter_ = false;
    dragMappingFrozen_ = false;
    if (std::exchange(mouseGrabbed_, false))
        setMouseGrabEnabled(false);
    if (handler)
        handler(*end);
    if (centerHandler)
        centerHandler(*centerEnd);
}

void MprCanvas::requestSliceRedraw() {
    QMetaObject::invokeMethod(this, [this] {
        if (isExposed())
            requestUpdate();
    }, Qt::QueuedConnection);
}

void MprCanvas::setVulkanFailureHandler(std::function<void(const QString&)> handler) {
    failureHandler_ = std::move(handler);
}

void MprCanvas::dispatchVulkanFailure(const QString& reason) {
    if (failureHandler_) failureHandler_(reason);
}

QVulkanWindowRenderer* MprCanvas::createRenderer() {
    return new MprCanvasRenderer(this, accent_);
}
