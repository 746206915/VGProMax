#include "ForestHybridDetector.h"

#include "BallAdaptiveRefiner.h"
#include "BallUInt16EdgeDetector.h"

#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace vg::balldetection {
namespace {

constexpr double kScale = 6.0;
constexpr double kHeatThreshold = 0.45;
constexpr double kHeatOnlyThreshold = 0.45;
constexpr int kNmsSize = 9;
constexpr int kHeatOnlyNmsSize = 9;
constexpr std::size_t kMaximumCandidates = 32;
constexpr double kDirectMinimumRadius = 20.0;
constexpr double kDirectMaximumRadius = 104.0;
constexpr double kDirectMaximumFitRms = 3.5;

struct ModelState {
    cv::dnn::Net network;
    bool heatOnly = false;
    std::string inputName = "preprocessed";
    std::string heatOutputName = "heat_logits";
};
std::once_flag modelOnce;
std::shared_ptr<ModelState> modelState;
std::string modelError;
std::mutex modelMutex;

bool isCancelled(const ForestCancel& cancel) { return cancel && cancel(); }

bool isOutOfMemory(const cv::Exception& error) {
    return error.code == cv::Error::StsNoMem;
}

std::filesystem::path moduleDirectory() {
#if defined(_WIN32)
    std::wstring buffer(32768, L'\0');
    HMODULE module = GetModuleHandleW(L"BallDetection.dll");
    if (!module) {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&moduleDirectory), &module);
    }
    const auto length = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length > 0 && length < buffer.size()) {
        buffer.resize(length);
        return std::filesystem::path(buffer).parent_path();
    }
#endif
    return std::filesystem::current_path();
}

std::filesystem::path locateModel() {
    constexpr const char* name = "forest_multidomain_pseudo.onnx";
    const auto modulePath = moduleDirectory() / "models" / name;
    if (std::filesystem::exists(modulePath)) return modulePath;
    const auto workingPath = std::filesystem::current_path() / "models" / name;
    if (std::filesystem::exists(workingPath)) return workingPath;
    const auto localPath = std::filesystem::current_path() / name;
    if (std::filesystem::exists(localPath)) return localPath;
    return modulePath;
}

void loadModelOnce() noexcept {
    try {
        const auto path = locateModel();
        if (!std::filesystem::exists(path)) {
            modelError = "Forest ONNX model was not found: " + path.string();
            return;
        }
        auto state = std::make_shared<ModelState>();
        state->network = cv::dnn::readNetFromONNX(path.string());
        state->network.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
        state->network.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
        const auto outputs = state->network.getUnconnectedOutLayersNames();
        if (outputs.size() != 1 || outputs.front() != "heatmap") {
            modelError = "Canonical Forest multi-domain model must expose one heatmap output.";
            return;
        }
        state->heatOnly = true;
        state->inputName = "contrast";
        state->heatOutputName = "heatmap";
        modelState = std::move(state);
    } catch (const cv::Exception& e) {
        modelError = std::string("OpenCV could not load Forest ONNX model: ") + e.what();
    } catch (const std::exception& e) {
        modelError = std::string("Forest ONNX model load failed: ") + e.what();
    } catch (...) {
        modelError = "Forest ONNX model load failed unexpectedly.";
    }
}

std::shared_ptr<ModelState> model() {
    std::call_once(modelOnce, loadModelOnce);
    return modelState;
}

double sigmoid(double value) {
    if (value >= 0.0) {
        const double e = std::exp(-value);
        return 1.0 / (1.0 + e);
    }
    const double e = std::exp(value);
    return e / (1.0 + e);
}

double softplus(double value) {
    if (value > 20.0) return value;
    if (value < -20.0) return std::exp(value);
    return std::log1p(std::exp(value));
}

std::vector<Candidate> decodeNetwork(const cv::Mat& heat, const cv::Mat& offset,
                                     const cv::Mat& radius) {
    if (heat.dims != 4 || offset.dims != 4 || radius.dims != 4 ||
        heat.size[0] != 1 || offset.size[0] != 1 || radius.size[0] != 1 ||
        heat.size[1] != 1 || offset.size[1] != 2 || radius.size[1] != 1 ||
        heat.size[2] <= 0 || heat.size[3] <= 0 ||
        offset.size[2] != heat.size[2] || offset.size[3] != heat.size[3] ||
        radius.size[2] != heat.size[2] || radius.size[3] != heat.size[3]) return {};

    const int rows = heat.size[2];
    const int cols = heat.size[3];
    const auto* heatData = reinterpret_cast<const float*>(heat.data);
    const auto* offsetData = reinterpret_cast<const float*>(offset.data);
    const auto* radiusData = reinterpret_cast<const float*>(radius.data);
    struct Peak { int x; int y; double score; };
    std::vector<Peak> peaks;
    const int half = kNmsSize / 2;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < cols; ++x) {
            const double score = sigmoid(heatData[y * cols + x]);
            if (score <= kHeatThreshold) continue;
            double localMaximum = 0.0;
            for (int dy = -half; dy <= half; ++dy) {
                const int yy = y + dy;
                if (yy < 0 || yy >= rows) continue;
                for (int dx = -half; dx <= half; ++dx) {
                    const int xx = x + dx;
                    if (xx < 0 || xx >= cols) continue;
                    localMaximum = std::max(localMaximum, sigmoid(heatData[yy * cols + xx]));
                }
            }
            if (score >= localMaximum) peaks.push_back({x, y, score});
        }
    }
    std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
        return a.score > b.score;
    });
    if (peaks.size() > kMaximumCandidates) peaks.resize(kMaximumCandidates);

    const auto offsetPlane = static_cast<std::size_t>(rows) * cols;
    std::vector<Candidate> result;
    result.reserve(peaks.size());
    for (const auto& peak : peaks) {
        const auto index = static_cast<std::size_t>(peak.y) * cols + peak.x;
        result.push_back({
            2.0 * peak.x + 0.5 + std::tanh(offsetData[index]),
            2.0 * peak.y + 0.5 + std::tanh(offsetData[offsetPlane + index]),
            softplus(radiusData[index]) + 1.0,
            peak.score, 0.0, 0.0, false});
    }
    return result;
}

std::vector<Candidate> decodeHeatOnly(const cv::Mat& heat) {
    if (heat.dims != 4 || heat.size[0] != 1 || heat.size[1] != 1 ||
        heat.size[2] <= 0 || heat.size[3] <= 0) return {};
    const int rows = heat.size[2];
    const int cols = heat.size[3];
    const auto* heatData = reinterpret_cast<const float*>(heat.data);
    struct Peak { int x; int y; double score; double offsetX; double offsetY; };
    std::vector<Peak> peaks;
    const int half = kHeatOnlyNmsSize / 2;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < cols; ++x) {
            const auto at = [&](int yy, int xx) {
                return static_cast<double>(heatData[yy * cols + xx]);
            };
            const double score = at(y, x);
            if (score <= kHeatOnlyThreshold) continue;
            double localMaximum = 0.0;
            for (int dy = -half; dy <= half; ++dy) {
                const int yy = y + dy;
                if (yy < 0 || yy >= rows) continue;
                for (int dx = -half; dx <= half; ++dx) {
                    const int xx = x + dx;
                    if (xx < 0 || xx >= cols) continue;
                    localMaximum = std::max(localMaximum, at(yy, xx));
                }
            }
            if (score < localMaximum) continue;

            double offsetX = 0.0;
            if (x > 0 && x + 1 < cols) {
                const double left = std::log(std::max(at(y, x - 1), 1e-8));
                const double middle = std::log(std::max(score, 1e-8));
                const double right = std::log(std::max(at(y, x + 1), 1e-8));
                const double curvature = left - 2.0 * middle + right;
                if (curvature < -1e-6)
                    offsetX = std::clamp(0.5 * (left - right) / curvature, -0.5, 0.5);
            }
            double offsetY = 0.0;
            if (y > 0 && y + 1 < rows) {
                const double left = std::log(std::max(at(y - 1, x), 1e-8));
                const double middle = std::log(std::max(score, 1e-8));
                const double right = std::log(std::max(at(y + 1, x), 1e-8));
                const double curvature = left - 2.0 * middle + right;
                if (curvature < -1e-6)
                    offsetY = std::clamp(0.5 * (left - right) / curvature, -0.5, 0.5);
            }
            peaks.push_back({x, y, score, offsetX, offsetY});
        }
    }
    std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
        return a.score > b.score;
    });
    if (peaks.size() > kMaximumCandidates) peaks.resize(kMaximumCandidates);

    std::vector<Candidate> result;
    result.reserve(peaks.size());
    for (const auto& peak : peaks) {
        result.push_back({
            (static_cast<double>(peak.x) + peak.offsetX) * 2.0 + 0.5,
            (static_cast<double>(peak.y) + peak.offsetY) * 2.0 + 0.5,
            0.0, peak.score, 0.0, 0.0, false});
    }
    return result;
}

ForestCandidate directCandidate(const Candidate& candidate, std::uint32_t width,
                                std::uint32_t height) {
    const bool truncated = candidate.x - candidate.radius < 0.0 ||
        candidate.y - candidate.radius < 0.0 ||
        candidate.x + candidate.radius > static_cast<double>(width - 1) ||
        candidate.y + candidate.radius > static_cast<double>(height - 1);
    return {candidate.x, candidate.y, candidate.radius,
            candidate.edgeRefined ? 1.0 : 0.5,
            truncated ? BALL_DETECTION_CANDIDATE_TRUNCATED :
                        BALL_DETECTION_CANDIDATE_VALID,
            std::clamp(candidate.edgeCoverage, 0.0, 1.0),
            std::max(0.0, candidate.score),
            std::max(0.0, candidate.edgeRmsPx / std::max(candidate.radius, 1e-6))};
}

bool overlaps(const ForestCandidate& left, const ForestCandidate& right) {
    const double distance = std::hypot(left.x - right.x, left.y - right.y);
    return distance < 0.65 * std::min(left.radius, right.radius);
}

cv::Mat preprocess(const ForestFrameView& frame) {
    const cv::Mat source(static_cast<int>(frame.height), static_cast<int>(frame.width),
                         CV_16UC1, const_cast<std::uint16_t*>(frame.pixels), frame.strideBytes);
    cv::Mat reduced;
    const int lowWidth = std::max(2, static_cast<int>(std::lround(frame.width / kScale)));
    const int lowHeight = std::max(2, static_cast<int>(std::lround(frame.height / kScale)));
    cv::resize(source, reduced, cv::Size(lowWidth, lowHeight), 0.0, 0.0, cv::INTER_AREA);
    cv::Mat value;
    reduced.convertTo(value, CV_32F);
    cv::max(value, 1.0, value);
    cv::log(value, value);
    cv::Mat blurred;
    cv::GaussianBlur(value, blurred, cv::Size(0, 0), 9.0);
    return (blurred - value) * 10.0;
}

} // namespace

std::vector<ForestCandidate> findForestHybrid(
    ForestFrameView frame, std::uint32_t roiLeft, std::uint32_t roiTop,
    std::uint32_t roiWidth, std::uint32_t roiHeight,
    double minimumRadiusPx, double maximumRadiusPx,
    const ForestCancel& cancel, const ForestProgress& progress,
    ForestEngineError& error, std::string& detail) {
    error = ForestEngineError::None;
    detail.clear();
    if (isCancelled(cancel)) { error = ForestEngineError::Cancelled; return {}; }
    const auto state = model();
    if (!state) {
        error = ForestEngineError::ModelUnavailable;
        detail = modelError.empty() ? "Forest ONNX model is unavailable." : modelError;
        return {};
    }
    if (progress) progress(0.05f);
    cv::Mat input;
    try { input = preprocess(frame); }
    catch (const cv::Exception& e) {
        error = isOutOfMemory(e) ? ForestEngineError::OutOfMemory
                                 : ForestEngineError::InferenceFailed;
        detail = std::string("Forest preprocessing failed: ") + e.what();
        return {};
    }
    if (isCancelled(cancel)) { error = ForestEngineError::Cancelled; return {}; }
    if (progress) progress(0.25f);

    std::vector<Candidate> seeds;
    {
        std::scoped_lock lock(modelMutex);
        try {
            const int dimensions[] = {1, 1, input.rows, input.cols};
            cv::Mat blob(4, dimensions, CV_32F, input.data);
            state->network.setInput(blob, state->inputName);
            if (state->heatOnly) {
                seeds = decodeHeatOnly(state->network.forward(state->heatOutputName));
            } else {
                seeds = decodeNetwork(state->network.forward("heat_logits"),
                                      state->network.forward("offset"),
                                      state->network.forward("radius"));
            }
        } catch (const cv::Exception& e) {
            error = isOutOfMemory(e) ? ForestEngineError::OutOfMemory
                                     : ForestEngineError::InferenceFailed;
            detail = std::string("Forest network inference failed: ") + e.what();
            return {};
        }
    }
    if (progress) progress(0.45f);
    if (isCancelled(cancel)) { error = ForestEngineError::Cancelled; return {}; }

    std::vector<std::uint16_t> contiguous;
    const auto tightStride = static_cast<std::size_t>(frame.width) * sizeof(std::uint16_t);
    const std::uint16_t* pixels = frame.pixels;
    if (frame.strideBytes != tightStride) {
        contiguous.resize(static_cast<std::size_t>(frame.width) * frame.height);
        for (std::uint32_t y = 0; y < frame.height; ++y) {
            const auto* source = reinterpret_cast<const std::uint16_t*>(
                reinterpret_cast<const std::uint8_t*>(frame.pixels) +
                static_cast<std::size_t>(y) * frame.strideBytes);
            std::copy_n(source, frame.width,
                        contiguous.begin() + static_cast<std::size_t>(y) * frame.width);
        }
        pixels = contiguous.data();
    }
    FrameView tightFrame{std::span<const std::uint16_t>(pixels,
        static_cast<std::size_t>(frame.width) * frame.height), frame.width, frame.height};
    std::vector<ForestCandidate> networkResult;
    networkResult.reserve(seeds.size());
    for (std::size_t index = 0; index < seeds.size(); ++index) {
        if (isCancelled(cancel)) { error = ForestEngineError::Cancelled; return {}; }
        auto seed = seeds[index];
        seed.x = seed.x * kScale + (kScale - 1.0) * 0.5;
        seed.y = seed.y * kScale + (kScale - 1.0) * 0.5;
        if (!state->heatOnly) seed.radius *= kScale;
        const auto adaptive = refineAdaptiveCircle(
            tightFrame, seed.x, seed.y,
            {seed.score, !state->heatOnly, state->heatOnly ? 0.0 : seed.radius}, cancel);
        const bool finiteRadius = std::isfinite(adaptive.radius) && adaptive.radius > 0.0;
        const double refinedX = std::isfinite(adaptive.x) ? adaptive.x : seed.x;
        const double refinedY = std::isfinite(adaptive.y) ? adaptive.y : seed.y;
        const double fallbackRadius = state->heatOnly
            ? std::max(2.0, 0.035 * static_cast<double>(std::min(frame.width, frame.height)))
            : seed.radius;
        const double radius = finiteRadius ? adaptive.radius : fallbackRadius;
        // Match the Python B caller's final 0.7 blend between the network
        // seed and the adaptive center correction.
        constexpr double blendAlpha = 0.7;
        const double x = seed.x + blendAlpha * (refinedX - seed.x);
        const double y = seed.y + blendAlpha * (refinedY - seed.y);
        const bool truncated = x - radius < 0.0 || y - radius < 0.0 ||
            x + radius > static_cast<double>(frame.width - 1) ||
            y + radius > static_cast<double>(frame.height - 1);
        const auto status = truncated
            ? BALL_DETECTION_CANDIDATE_TRUNCATED
            : static_cast<std::int32_t>(adaptive.status);
        if (x >= static_cast<double>(roiLeft) &&
            x < static_cast<double>(roiLeft + roiWidth) &&
            y >= static_cast<double>(roiTop) &&
            y < static_cast<double>(roiTop + roiHeight)) {
            networkResult.push_back({x, y, radius,
                              std::clamp(adaptive.quality, 0.0, 1.0), status,
                              std::clamp(adaptive.coverage, 0.0, 1.0),
                              std::max(0.0, adaptive.radialSnr),
                              std::max(0.0, adaptive.fitRmsOverRadius)});
        }
        if (progress) progress(0.45f + 0.25f * static_cast<float>(index + 1) /
                               static_cast<float>(std::max<std::size_t>(1, seeds.size())));
    }
    std::vector<Candidate> directCandidates;
    const double directMinimumRadius = std::max(kDirectMinimumRadius, minimumRadiusPx);
    const double directMaximumRadius = std::min(kDirectMaximumRadius, maximumRadiusPx);
    if (directMaximumRadius > directMinimumRadius) {
        const auto roiMargin = static_cast<std::uint32_t>(std::ceil(directMaximumRadius));
        const auto edgeRoiLeft = roiLeft > roiMargin ? roiLeft - roiMargin : 0;
        const auto edgeRoiTop = roiTop > roiMargin ? roiTop - roiMargin : 0;
        const auto edgeRoiRight = std::min(frame.width, roiLeft + roiWidth + roiMargin);
        const auto edgeRoiBottom = std::min(frame.height, roiTop + roiHeight + roiMargin);
        directCandidates = findUInt16EdgeCircles(
            tightFrame,
            {edgeRoiLeft, edgeRoiTop, edgeRoiRight - edgeRoiLeft, edgeRoiBottom - edgeRoiTop,
             directMinimumRadius, directMaximumRadius, kDirectMaximumFitRms,
             static_cast<std::uint32_t>(kMaximumCandidates)},
            cancel,
            [&](float value) { if (progress) progress(0.70f + 0.30f * value); });
    }
    if (isCancelled(cancel)) { error = ForestEngineError::Cancelled; return {}; }

    // Heatmap proposals define the final detection list. Direct edge fitting
    // is a refinement/rescue source only when it overlaps a proposal; a
    // direct-only circle is deliberately excluded so small edge artefacts
    // cannot displace a real heatmap ball during Y/X ordering.
    std::vector<ForestCandidate> result = networkResult;
    for (const auto& direct : directCandidates) {
        if (direct.x < static_cast<double>(roiLeft) ||
            direct.x >= static_cast<double>(roiLeft + roiWidth) ||
            direct.y < static_cast<double>(roiTop) ||
            direct.y >= static_cast<double>(roiTop + roiHeight)) continue;
        const auto refined = directCandidate(direct, frame.width, frame.height);
        const auto duplicate = std::find_if(result.begin(), result.end(),
            [&refined](const ForestCandidate& existing) { return overlaps(existing, refined); });
        if (duplicate != result.end() &&
            refined.status != BALL_DETECTION_CANDIDATE_TRUNCATED) {
            *duplicate = refined;
        }
    }
    std::sort(result.begin(), result.end(), [](const ForestCandidate& a, const ForestCandidate& b) {
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
    if (result.size() > kMaximumCandidates) result.resize(kMaximumCandidates);
    if (progress) progress(1.0f);
    return result;
}

} // namespace vg::balldetection
