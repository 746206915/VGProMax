#include "BallSegmentation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vg::calibration::ball {
namespace {

constexpr std::array<std::uint32_t, kFeatureCount - 1> kContrastRadiiPixels{8, 32, 80};
constexpr std::size_t kFirstWeightsOffset = 0;
constexpr std::size_t kFirstBiasOffset =
    4 * kConvolutionKernelSide * kConvolutionKernelSide * kFeatureCount;
constexpr std::size_t kSecondWeightsOffset = kFirstBiasOffset + kFirstConvolutionChannels;
constexpr std::size_t kSecondBiasOffset = kSecondWeightsOffset +
    kSecondConvolutionChannels * kConvolutionKernelSide * kConvolutionKernelSide * kFirstConvolutionChannels;
constexpr std::size_t kOutputWeightsOffset = kSecondBiasOffset + kSecondConvolutionChannels;
constexpr std::size_t kOutputBiasOffset = kOutputWeightsOffset + kSecondConvolutionChannels;
static_assert(kOutputBiasOffset + 1 == kNetworkWeightCount);
constexpr std::size_t kAugmentedSamplesPerPoint = 4;
constexpr std::size_t kMaximumSamplesPerClass = 192;
constexpr std::size_t kMaximumRegionSamplesPerClass = 384;
constexpr std::uint32_t kEpochCount = 55;
constexpr std::size_t kBatchSize = 16;
constexpr std::size_t kMaximumLabelSitesPerClass = 16;

[[nodiscard]] bool cancelled(const Cancel& cancel);

struct RegionSampleBucket {
    std::vector<TrainingSample> samples;
    std::vector<PointLabel> validationLabels;
    std::vector<std::size_t> validationGridIndices;
};

class RangeMaximumTree {
public:
    explicit RangeMaximumTree(std::size_t extent)
        : extent_(extent), maximum_(extent * 4, 0), lazy_(extent * 4, 0) {}

    [[nodiscard]] int maximum(std::size_t first, std::size_t last) const {
        return maximum(1, 0, extent_ - 1, first, last, 0);
    }

    void add(std::size_t first, std::size_t last, int value) {
        add(1, 0, extent_ - 1, first, last, value);
    }

private:
    [[nodiscard]] int maximum(std::size_t node, std::size_t left, std::size_t right,
                              std::size_t queryLeft, std::size_t queryRight, int inherited) const {
        if (queryLeft <= left && right <= queryRight) return maximum_[node] + inherited;
        inherited += lazy_[node];
        const auto middle = left + (right - left) / 2;
        int result = 0;
        if (queryLeft <= middle)
            result = maximum(node * 2, left, middle, queryLeft, queryRight, inherited);
        if (queryRight > middle)
            result = std::max(result, maximum(node * 2 + 1, middle + 1, right,
                                              queryLeft, queryRight, inherited));
        return result;
    }

    void add(std::size_t node, std::size_t left, std::size_t right,
             std::size_t queryLeft, std::size_t queryRight, int value) {
        if (queryLeft <= left && right <= queryRight) {
            maximum_[node] += value;
            lazy_[node] += value;
            return;
        }
        const auto middle = left + (right - left) / 2;
        if (queryLeft <= middle) add(node * 2, left, middle, queryLeft, queryRight, value);
        if (queryRight > middle) add(node * 2 + 1, middle + 1, right, queryLeft, queryRight, value);
        maximum_[node] = lazy_[node] + std::max(maximum_[node * 2], maximum_[node * 2 + 1]);
    }

    std::size_t extent_;
    std::vector<int> maximum_;
    std::vector<int> lazy_;
};

struct RegionSweepEvent {
    std::uint32_t x = 0;
    std::size_t top = 0;
    std::size_t bottom = 0;
    std::size_t classIndex = 0;
    bool entering = false;
};

bool hasOppositeClassRegionOverlap(std::span<const LabelRegion> regions,
                                   const Cancel& cancel) {
    std::vector<std::uint32_t> yCoordinates;
    std::vector<RegionSweepEvent> events;
    yCoordinates.reserve(regions.size() * 2);
    events.reserve(regions.size() * 2);
    for (const auto& region : regions) {
        if (cancelled(cancel)) return true;
        if (region.left >= region.right || region.top >= region.bottom) continue;
        yCoordinates.push_back(region.top);
        yCoordinates.push_back(region.bottom);
    }
    if (yCoordinates.empty()) return false;
    std::sort(yCoordinates.begin(), yCoordinates.end());
    yCoordinates.erase(std::unique(yCoordinates.begin(), yCoordinates.end()), yCoordinates.end());
    for (const auto& region : regions) {
        if (cancelled(cancel)) return true;
        if (region.left >= region.right || region.top >= region.bottom) continue;
        const auto top = static_cast<std::size_t>(std::lower_bound(yCoordinates.begin(), yCoordinates.end(), region.top) -
                                                  yCoordinates.begin());
        const auto bottom = static_cast<std::size_t>(std::lower_bound(yCoordinates.begin(), yCoordinates.end(), region.bottom) -
                                                     yCoordinates.begin());
        const auto classIndex = region.foreground ? std::size_t{1} : std::size_t{0};
        events.push_back({region.left, top, bottom, classIndex, true});
        events.push_back({region.right, top, bottom, classIndex, false});
    }
    std::sort(events.begin(), events.end(), [](const auto& left, const auto& right) {
        if (left.x != right.x) return left.x < right.x;
        return left.entering < right.entering;
    });
    const auto intervalCount = yCoordinates.size() - 1;
    if (!intervalCount) return false;
    std::array<RangeMaximumTree, 2> active{
        RangeMaximumTree(intervalCount), RangeMaximumTree(intervalCount)};
    for (const auto& event : events) {
        if (cancelled(cancel)) return true;
        const auto last = event.bottom - 1;
        if (event.entering && active[1 - event.classIndex].maximum(event.top, last) > 0) return true;
        active[event.classIndex].add(event.top, last, event.entering ? 1 : -1);
    }
    return false;
}

template <typename Value>
std::vector<Value> roundRobinRegionValues(
    std::vector<RegionSampleBucket>& regions,
    std::vector<Value> RegionSampleBucket::*valuesMember,
    std::size_t limit) {
    std::vector<Value> values;
    values.reserve(limit);
    std::vector<std::size_t> nextIndex(regions.size(), 0);
    while (values.size() < limit) {
        bool addedValue = false;
        for (std::size_t regionIndex = 0;
             regionIndex < regions.size() && values.size() < limit; ++regionIndex) {
            auto& regionValues = regions[regionIndex].*valuesMember;
            if (nextIndex[regionIndex] >= regionValues.size()) continue;
            values.push_back(std::move(regionValues[nextIndex[regionIndex]++]));
            addedValue = true;
        }
        if (!addedValue) break;
    }
    return values;
}

struct ForwardState {
    std::array<float, 25 * kFirstConvolutionChannels> firstPreActivation{};
    std::array<float, 25 * kFirstConvolutionChannels> firstActivation{};
    std::array<float, kSecondConvolutionChannels> secondPreActivation{};
    std::array<float, kSecondConvolutionChannels> secondActivation{};
    float logit = 0.0f;
    float probability = 0.0f;
};

struct Gradients {
    std::array<float, kNetworkWeightCount> values{};
};

struct AdamState {
    std::array<float, kNetworkWeightCount> firstMoment{};
    std::array<float, kNetworkWeightCount> secondMoment{};
};

[[nodiscard]] bool cancelled(const Cancel& cancel) {
    return cancel && cancel();
}

[[nodiscard]] bool productOverflows(std::size_t left, std::size_t right) noexcept {
    return right != 0 && left > std::numeric_limits<std::size_t>::max() / right;
}

[[nodiscard]] bool validInput(const Input& input) noexcept {
    if (input.width == 0 || input.height == 0 || input.step == 0 ||
        input.gridWidth == 0 || input.gridHeight == 0)
        return false;
    const auto expectedWidth = (static_cast<std::uint64_t>(input.width) + input.step - 1) / input.step;
    const auto expectedHeight = (static_cast<std::uint64_t>(input.height) + input.step - 1) / input.step;
    if (expectedWidth != input.gridWidth || expectedHeight != input.gridHeight ||
        input.gridWidth > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        input.gridHeight > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        productOverflows(input.gridWidth, input.gridHeight))
        return false;
    const auto gridPixels = static_cast<std::size_t>(input.gridWidth) * input.gridHeight;
    if (productOverflows(gridPixels, kFeatureCount)) return false;
    return input.features.size() == gridPixels * kFeatureCount &&
        std::all_of(input.features.begin(), input.features.end(),
                    [](float value) { return std::isfinite(value); });
}

[[nodiscard]] std::uint32_t firstWeightIndex(std::uint32_t outputChannel, int y, int x,
                                              std::uint32_t inputChannel) noexcept {
    return static_cast<std::uint32_t>(kFirstWeightsOffset +
        (((static_cast<std::size_t>(outputChannel) * kConvolutionKernelSide + y) *
           kConvolutionKernelSide + x) * kFeatureCount + inputChannel));
}

[[nodiscard]] std::uint32_t secondWeightIndex(std::uint32_t outputChannel, int y, int x,
                                               std::uint32_t inputChannel) noexcept {
    return static_cast<std::uint32_t>(kSecondWeightsOffset +
        (((static_cast<std::size_t>(outputChannel) * kConvolutionKernelSide + y) *
           kConvolutionKernelSide + x) * kFirstConvolutionChannels + inputChannel));
}

[[nodiscard]] std::uint32_t firstActivationIndex(int y, int x, std::uint32_t channel) noexcept {
    return static_cast<std::uint32_t>((static_cast<std::size_t>(y) * kConvolutionKernelSide + x) *
                                      kFirstConvolutionChannels + channel);
}

[[nodiscard]] std::uint32_t firstWeightIndex(int y, int x, std::uint32_t inputChannel,
                                              std::uint32_t outputChannel) noexcept {
    return static_cast<std::uint32_t>(kFirstWeightsOffset +
        (((static_cast<std::size_t>(outputChannel) * kConvolutionKernelSide + y) *
           kConvolutionKernelSide + x) * kFeatureCount + inputChannel));
}

[[nodiscard]] std::uint32_t patchIndex(int y, int x, std::uint32_t channel) noexcept {
    constexpr int radius = static_cast<int>(kNeighborhoodSide / 2);
    return static_cast<std::uint32_t>((static_cast<std::size_t>(y + radius) * kNeighborhoodSide +
                                      static_cast<std::size_t>(x + radius)) * kFeatureCount + channel);
}

[[nodiscard]] int reflectIndex(int value, int length) noexcept {
    if (length <= 1) return 0;
    const int period = 2 * length - 2;
    value %= period;
    if (value < 0) value += period;
    return value < length ? value : period - value;
}

[[nodiscard]] float featureAt(const Input& input, int x, int y, std::uint32_t channel) noexcept {
    x = reflectIndex(x, static_cast<int>(input.gridWidth));
    y = reflectIndex(y, static_cast<int>(input.gridHeight));
    const auto index = (static_cast<std::size_t>(y) * input.gridWidth + static_cast<std::size_t>(x)) *
        kFeatureCount + channel;
    return input.features[index];
}

[[nodiscard]] std::array<float, kNeighborhoodValueCount> neighborhoodAt(
    const Input& input, int centerX, int centerY) {
    std::array<float, kNeighborhoodValueCount> patch{};
    constexpr int radius = static_cast<int>(kNeighborhoodSide / 2);
    for (int y = -radius; y <= radius; ++y)
        for (int x = -radius; x <= radius; ++x)
            for (std::uint32_t channel = 0; channel < kFeatureCount; ++channel)
                patch[patchIndex(y, x, channel)] = featureAt(input, centerX + x, centerY + y, channel);
    return patch;
}

[[nodiscard]] float sigmoid(float value) noexcept {
    value = std::clamp(value, -18.0f, 18.0f);
    return 1.0f / (1.0f + std::exp(-value));
}

[[nodiscard]] float forward(const std::vector<float>& weights,
                            const std::array<float, kNeighborhoodValueCount>& patch,
                            ForwardState& state) noexcept {
    constexpr int kernelRadius = static_cast<int>(kConvolutionKernelSide / 2);
    constexpr int contextRadius = static_cast<int>(kNeighborhoodSide / 2);
    for (int y = 0; y < static_cast<int>(kConvolutionKernelSide); ++y) {
        for (int x = 0; x < static_cast<int>(kConvolutionKernelSide); ++x) {
            for (std::uint32_t outputChannel = 0; outputChannel < kFirstConvolutionChannels; ++outputChannel) {
                const auto activation = firstActivationIndex(y, x, outputChannel);
                float sum = weights[kFirstBiasOffset + outputChannel];
                for (int kernelY = -2; kernelY <= 2; ++kernelY)
                    for (int kernelX = -2; kernelX <= 2; ++kernelX)
                        for (std::uint32_t inputChannel = 0; inputChannel < kFeatureCount; ++inputChannel)
                            sum += weights[firstWeightIndex(kernelY + 2, kernelX + 2, inputChannel, outputChannel)] *
                                   patch[patchIndex(std::clamp(y - kernelRadius + kernelY, -contextRadius, contextRadius),
                                                    std::clamp(x - kernelRadius + kernelX, -contextRadius, contextRadius),
                                                    inputChannel)];
                state.firstPreActivation[activation] = sum;
                state.firstActivation[activation] = std::max(0.0f, sum);
            }
        }
    }

    for (std::uint32_t outputChannel = 0; outputChannel < kSecondConvolutionChannels; ++outputChannel) {
        float sum = weights[kSecondBiasOffset + outputChannel];
        for (int y = 0; y < static_cast<int>(kConvolutionKernelSide); ++y)
            for (int x = 0; x < static_cast<int>(kConvolutionKernelSide); ++x)
                for (std::uint32_t inputChannel = 0; inputChannel < kFirstConvolutionChannels; ++inputChannel)
                    sum += weights[secondWeightIndex(outputChannel, y, x, inputChannel)] *
                           state.firstActivation[firstActivationIndex(y, x, inputChannel)];
        state.secondPreActivation[outputChannel] = sum;
        state.secondActivation[outputChannel] = std::max(0.0f, sum);
    }

    state.logit = weights[kOutputBiasOffset];
    for (std::uint32_t channel = 0; channel < kSecondConvolutionChannels; ++channel)
        state.logit += weights[kOutputWeightsOffset + channel] * state.secondActivation[channel];
    state.probability = sigmoid(state.logit);
    return state.probability;
}

void accumulateGradient(const std::vector<float>& weights,
                        const std::array<float, kNeighborhoodValueCount>& patch,
                        float target, Gradients& gradients) {
    constexpr int kernelRadius = static_cast<int>(kConvolutionKernelSide / 2);
    constexpr int contextRadius = static_cast<int>(kNeighborhoodSide / 2);
    ForwardState state;
    const float outputGradient = forward(weights, patch, state) - target;
    gradients.values[kOutputBiasOffset] += outputGradient;

    std::array<float, kSecondConvolutionChannels> secondGradients{};
    std::array<float, 25 * kFirstConvolutionChannels> firstGradients{};
    for (std::uint32_t channel = 0; channel < kSecondConvolutionChannels; ++channel) {
        gradients.values[kOutputWeightsOffset + channel] +=
            outputGradient * state.secondActivation[channel];
        secondGradients[channel] = outputGradient * weights[kOutputWeightsOffset + channel] *
            (state.secondPreActivation[channel] > 0.0f ? 1.0f : 0.0f);
    }

    for (std::uint32_t outputChannel = 0; outputChannel < kSecondConvolutionChannels; ++outputChannel) {
        const float delta = secondGradients[outputChannel];
        gradients.values[kSecondBiasOffset + outputChannel] += delta;
        for (int y = 0; y < static_cast<int>(kConvolutionKernelSide); ++y)
            for (int x = 0; x < static_cast<int>(kConvolutionKernelSide); ++x)
                for (std::uint32_t inputChannel = 0; inputChannel < kFirstConvolutionChannels; ++inputChannel) {
                    const auto weight = secondWeightIndex(outputChannel, y, x, inputChannel);
                    const auto activation = firstActivationIndex(y, x, inputChannel);
                    gradients.values[weight] += delta * state.firstActivation[activation];
                    firstGradients[activation] += delta * weights[weight];
                }
    }

    for (int y = 0; y < static_cast<int>(kConvolutionKernelSide); ++y) {
        for (int x = 0; x < static_cast<int>(kConvolutionKernelSide); ++x) {
            for (std::uint32_t outputChannel = 0; outputChannel < kFirstConvolutionChannels; ++outputChannel) {
                const auto activation = firstActivationIndex(y, x, outputChannel);
                const float delta = firstGradients[activation] *
                    (state.firstPreActivation[activation] > 0.0f ? 1.0f : 0.0f);
                gradients.values[kFirstBiasOffset + outputChannel] += delta;
                for (int kernelY = -2; kernelY <= 2; ++kernelY)
                    for (int kernelX = -2; kernelX <= 2; ++kernelX)
                        for (std::uint32_t inputChannel = 0; inputChannel < kFeatureCount; ++inputChannel)
                            gradients.values[firstWeightIndex(kernelY + 2, kernelX + 2, inputChannel, outputChannel)] +=
                                delta * patch[patchIndex(std::clamp(y - kernelRadius + kernelY, -contextRadius, contextRadius),
                                                         std::clamp(x - kernelRadius + kernelX, -contextRadius, contextRadius),
                                                         inputChannel)];
            }
        }
    }
}

[[nodiscard]] std::uint32_t nextRandom(std::uint32_t& state) noexcept {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

[[nodiscard]] float uniform(std::uint32_t& state) noexcept {
    return static_cast<float>(nextRandom(state) & 0x00ffffffu) / 16777215.0f;
}

[[nodiscard]] std::vector<float> makeInitialWeights() {
    std::vector<float> weights(kNetworkWeightCount, 0.0f);
    std::uint32_t randomState = 0x6d2b79f5u;
    const auto initializeRange = [&weights, &randomState](std::size_t start, std::size_t end, float fanIn) {
        const float limit = std::sqrt(6.0f / fanIn);
        for (std::size_t index = start; index < end; ++index)
            weights[index] = (uniform(randomState) * 2.0f - 1.0f) * limit;
    };
    initializeRange(kFirstWeightsOffset, kFirstBiasOffset,
                    kConvolutionKernelSide * kConvolutionKernelSide * kFeatureCount);
    initializeRange(kSecondWeightsOffset, kSecondBiasOffset,
                    kConvolutionKernelSide * kConvolutionKernelSide * kFirstConvolutionChannels);
    initializeRange(kOutputWeightsOffset, kOutputBiasOffset, kSecondConvolutionChannels);
    return weights;
}

void applyAdam(std::vector<float>& weights, const Gradients& gradients, AdamState& adam,
               std::uint64_t update, float scale) noexcept {
    constexpr float learningRate = 0.0009f;
    constexpr float betaOne = 0.9f;
    constexpr float betaTwo = 0.999f;
    constexpr float epsilon = 1.0e-8f;
    const float firstCorrection = 1.0f - std::pow(betaOne, static_cast<float>(update));
    const float secondCorrection = 1.0f - std::pow(betaTwo, static_cast<float>(update));
    for (std::size_t index = 0; index < weights.size(); ++index) {
        const float gradient = gradients.values[index] * scale;
        adam.firstMoment[index] = betaOne * adam.firstMoment[index] + (1.0f - betaOne) * gradient;
        adam.secondMoment[index] = betaTwo * adam.secondMoment[index] + (1.0f - betaTwo) * gradient * gradient;
        weights[index] -= learningRate * (adam.firstMoment[index] / firstCorrection) /
            (std::sqrt(adam.secondMoment[index] / secondCorrection) + epsilon);
    }
}

[[nodiscard]] TrainingSample augment(const TrainingSample& sample, std::uint32_t transform) {
    TrainingSample output;
    output.foreground = sample.foreground;
    const int rotation = static_cast<int>(transform % 8u);
    const float gain = 0.95f + 0.05f * static_cast<float>(transform / 4u);
    constexpr float bias = 0.0f;
    constexpr int radius = static_cast<int>(kNeighborhoodSide / 2);

    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            int sourceX = rotation >= 4 ? -x : x;
            int sourceY = y;
            for (int turn = 0; turn < rotation % 4; ++turn) {
                const int previousX = sourceX;
                sourceX = -sourceY;
                sourceY = previousX;
            }
            const auto source = patchIndex(sourceY, sourceX, 0);
            const auto destination = patchIndex(y, x, 0);
            for (std::uint32_t channel = 0; channel < kFeatureCount; ++channel) {
                float value = sample.features[source + channel];
                if (channel == 0)
                    value = std::clamp((value - 0.5f) * gain + 0.5f + bias, 0.0f, 1.0f);
                else
                    value = std::clamp(value * gain, -1.0f, 1.0f);
                output.features[destination + channel] = value;
            }
        }
    }
    return output;
}

[[nodiscard]] std::uint32_t labelGridIndex(std::uint32_t pixel, std::uint32_t step,
                                            std::uint32_t gridLength) noexcept {
    const auto nearest = (static_cast<std::uint64_t>(pixel) + step / 2) / step;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(nearest, gridLength - 1));
}

} // namespace

bool Network::trained() const noexcept {
    return weights.size() == kNetworkWeightCount &&
        std::all_of(weights.begin(), weights.end(), [](float value) { return std::isfinite(value); });
}

Input prepare(FrameView frame, const Cancel& cancel, const Progress& progress) {
    if (frame.width == 0 || frame.height == 0 || frame.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        frame.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        productOverflows(frame.width, frame.height) ||
        frame.pixels.size() < static_cast<std::size_t>(frame.width) * frame.height || cancelled(cancel))
        return {};

    try {
        Input input;
        input.width = frame.width;
        input.height = frame.height;
        const auto longestSide = static_cast<std::uint64_t>(std::max(frame.width, frame.height));
        constexpr std::uint32_t maximumSourceStep = 4;
        input.step = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(
            (longestSide + kTargetGridDimension - 1) / kTargetGridDimension, 1, maximumSourceStep));
        input.gridWidth = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(input.width) + input.step - 1) / input.step);
        input.gridHeight = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(input.height) + input.step - 1) / input.step);
        const auto gridPixels = static_cast<std::size_t>(input.gridWidth) * input.gridHeight;
        if (productOverflows(gridPixels, kFeatureCount)) return {};

        std::vector<float> intensity(gridPixels);
        input.features.resize(gridPixels * kFeatureCount);
        for (std::uint32_t y = 0; y < input.gridHeight; ++y) {
            if (cancelled(cancel)) return {};
            const auto sourceY = static_cast<std::size_t>(y) * input.step;
            for (std::uint32_t x = 0; x < input.gridWidth; ++x) {
                const auto sourceX = static_cast<std::size_t>(x) * input.step;
                const auto gridIndex = static_cast<std::size_t>(y) * input.gridWidth + x;
                const auto pixel = frame.pixels[sourceY * frame.width + sourceX];
                intensity[gridIndex] = static_cast<float>(pixel) / 65535.0f;
                input.features[gridIndex * kFeatureCount] = intensity[gridIndex];
            }
            if (progress) progress(0.20f * static_cast<float>(y + 1) / input.gridHeight);
        }

        const auto integralWidth = static_cast<std::size_t>(input.gridWidth) + 1;
        const auto integralHeight = static_cast<std::size_t>(input.gridHeight) + 1;
        if (productOverflows(integralWidth, integralHeight)) return {};
        std::vector<float> integral(integralWidth * integralHeight, 0.0f);
        for (std::uint32_t y = 0; y < input.gridHeight; ++y) {
            if (cancelled(cancel)) return {};
            float rowSum = 0.0f;
            for (std::uint32_t x = 0; x < input.gridWidth; ++x) {
                rowSum += intensity[static_cast<std::size_t>(y) * input.gridWidth + x];
                integral[(static_cast<std::size_t>(y) + 1) * integralWidth + x + 1] =
                    integral[static_cast<std::size_t>(y) * integralWidth + x + 1] + rowSum;
            }
            if (progress) progress(0.20f + 0.20f * static_cast<float>(y + 1) / input.gridHeight);
        }

        for (std::uint32_t scale = 0; scale < kContrastRadiiPixels.size(); ++scale) {
            const auto radius = std::max(1, static_cast<int>(std::lround(
                static_cast<double>(kContrastRadiiPixels[scale]) / input.step)));
            for (std::uint32_t y = 0; y < input.gridHeight; ++y) {
                if (cancelled(cancel)) return {};
                const int top = std::max(0, static_cast<int>(y) - radius);
                const int bottom = std::min(static_cast<int>(input.gridHeight), static_cast<int>(y) + radius + 1);
                for (std::uint32_t x = 0; x < input.gridWidth; ++x) {
                    const int left = std::max(0, static_cast<int>(x) - radius);
                    const int right = std::min(static_cast<int>(input.gridWidth), static_cast<int>(x) + radius + 1);
                    const auto a = static_cast<std::size_t>(top) * integralWidth + left;
                    const auto b = static_cast<std::size_t>(top) * integralWidth + right;
                    const auto c = static_cast<std::size_t>(bottom) * integralWidth + left;
                    const auto d = static_cast<std::size_t>(bottom) * integralWidth + right;
                    const double sum = integral[d] - integral[b] - integral[c] + integral[a];
                    const auto area = static_cast<float>((bottom - top) * (right - left));
                    const auto gridIndex = static_cast<std::size_t>(y) * input.gridWidth + x;
                    input.features[gridIndex * kFeatureCount + scale + 1] =
                        intensity[gridIndex] - static_cast<float>(sum / area);
                }
                if (progress) {
                    const auto completedRows = scale * input.gridHeight + y + 1;
                    const auto totalRows = static_cast<std::size_t>(kContrastRadiiPixels.size()) * input.gridHeight;
                    progress(0.40f + 0.60f * static_cast<float>(completedRows) /
                        static_cast<float>(totalRows));
                }
            }
        }
        if (progress) progress(1.0f);
        return input;
    } catch (...) {
        return {};
    }
}

std::vector<TrainingSample> makeSamples(const Input& input, std::span<const PointLabel> labels,
                                        const Cancel& cancel, const Progress& progress) {
    if (!validInput(input) || labels.empty() || cancelled(cancel)) return {};
    try {
        std::array<std::vector<TrainingSample>, 2> byClass;
        std::array<std::size_t, 2> labelCounts{};
        std::array<std::size_t, 2> siteCounts{};
        for (std::size_t labelIndex = 0; labelIndex < labels.size(); ++labelIndex) {
            if ((labelIndex & 0x0fu) == 0 && cancelled(cancel)) return {};
            if (progress && (labelIndex & 0x0fu) == 0)
                progress(static_cast<float>(labelIndex) / static_cast<float>(labels.size()));
            const auto& label = labels[labelIndex];
            if (label.x >= input.width || label.y >= input.height) continue;
            const std::size_t classIndex = label.foreground ? 1 : 0;
            if (labelCounts[classIndex] >= kMaximumSamplesPerClass) continue;
            const auto centerX = static_cast<int>(labelGridIndex(label.x, input.step, input.gridWidth));
            const auto centerY = static_cast<int>(labelGridIndex(label.y, input.step, input.gridHeight));
            const int spatialRadius = std::clamp(static_cast<int>(std::lround(12.0 / input.step)), 1, 3);
            for (int offsetY = -spatialRadius; offsetY <= spatialRadius; ++offsetY) {
                for (int offsetX = -spatialRadius; offsetX <= spatialRadius; ++offsetX) {
                    if (offsetX * offsetX + offsetY * offsetY > spatialRadius * spatialRadius) continue;
                    const int sampleX = std::clamp(centerX + offsetX, 0, static_cast<int>(input.gridWidth) - 1);
                    const int sampleY = std::clamp(centerY + offsetY, 0, static_cast<int>(input.gridHeight) - 1);
                    TrainingSample original;
                    original.features = neighborhoodAt(input, sampleX, sampleY);
                    original.foreground = label.foreground;
                    if (siteCounts[classIndex] < kMaximumLabelSitesPerClass) {
                        byClass[classIndex].push_back(original);
                        ++siteCounts[classIndex];
                    }
                    for (std::size_t transform = 0; transform < kAugmentedSamplesPerPoint; ++transform) {
                        if (byClass[classIndex].size() >= kMaximumSamplesPerClass) break;
                        byClass[classIndex].push_back(augment(original, static_cast<std::uint32_t>(transform)));
                    }
                    if (byClass[classIndex].size() >= kMaximumSamplesPerClass) break;
                }
                if (byClass[classIndex].size() >= kMaximumSamplesPerClass) break;
            }
            ++labelCounts[classIndex];
        }

        if (byClass[0].empty() && byClass[1].empty()) return {};
        if (byClass[0].empty()) return std::move(byClass[1]);
        if (byClass[1].empty()) return std::move(byClass[0]);
        const auto balancedCount = std::min({byClass[0].size(), byClass[1].size(), kMaximumSamplesPerClass});
        std::vector<TrainingSample> samples;
        samples.reserve(balancedCount * 2);
        for (std::size_t index = 0; index < balancedCount; ++index) {
            if ((index & 0x0fu) == 0 && cancelled(cancel)) return {};
            samples.push_back(std::move(byClass[0][index]));
            samples.push_back(std::move(byClass[1][index]));
        }
        if (progress) progress(1.0f);
        return samples;
    } catch (...) {
        return {};
    }
}

RegionTrainingData makeSamples(const Input& input, std::span<const LabelRegion> regions,
                               const Cancel& cancel, const Progress& progress) {
    if (!validInput(input) || regions.empty() || cancelled(cancel)) return {};
    try {
        constexpr std::size_t samplesPerRegion = 24;
        constexpr std::size_t validationSamplesPerRegion = 12;
        constexpr std::uint32_t minimumGridWidth = 12;
        constexpr std::uint32_t minimumGridHeight = 10;
        constexpr std::uint32_t trainingColumns = 3;
        constexpr std::uint32_t trainingRows = 8;
        constexpr std::uint32_t validationColumns = 3;
        constexpr std::uint32_t validationRows = 4;
        const std::size_t maximumRegionsPerClass =
            kMaximumRegionSamplesPerClass / (samplesPerRegion + validationSamplesPerRegion);
        std::array<std::size_t, 2> regionsPerClass{};
        std::array<std::vector<RegionSampleBucket>, 2> regionBuckets;
        std::vector<std::uint8_t> trainingGrid(
            static_cast<std::size_t>(input.gridWidth) * input.gridHeight, 0);

        if (hasOppositeClassRegionOverlap(regions, cancel)) return {};

        for (std::size_t regionIndex = 0; regionIndex < regions.size(); ++regionIndex) {
            if (cancelled(cancel)) return {};
            if (progress) progress(static_cast<float>(regionIndex) / static_cast<float>(regions.size()));
            const auto& region = regions[regionIndex];
            if (region.left >= input.width || region.top >= input.height ||
                region.right > input.width || region.bottom > input.height ||
                region.right <= region.left || region.bottom <= region.top)
                continue;

            const std::size_t classIndex = region.foreground ? 1 : 0;
            if (regionsPerClass[classIndex] >= maximumRegionsPerClass) continue;

            const auto gridLeft = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(region.left) + input.step - 1) / input.step);
            const auto gridTop = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(region.top) + input.step - 1) / input.step);
            const auto gridRight = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(region.right) - 1) / input.step);
            const auto gridBottom = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(region.bottom) - 1) / input.step);
            if (gridRight < gridLeft || gridBottom < gridTop ||
                gridRight - gridLeft + 1 < minimumGridWidth ||
                gridBottom - gridTop + 1 < minimumGridHeight)
                continue;

            RegionSampleBucket bucket;
            std::vector<std::size_t> regionTrainingGridIndices;
            bucket.samples.reserve(samplesPerRegion);
            bucket.validationLabels.reserve(validationSamplesPerRegion);
            bucket.validationGridIndices.reserve(validationSamplesPerRegion);
            regionTrainingGridIndices.reserve(samplesPerRegion);
            bool regionUsable = true;
            const auto sampleRectangle = [&](std::uint32_t insetLeft, std::uint32_t insetTop,
                                             std::uint32_t insetRight, std::uint32_t insetBottom,
                                             std::uint32_t columns, std::uint32_t rows,
                                             bool collectValidation) {
                for (std::uint32_t row = 0; row < rows; ++row) {
                    for (std::uint32_t column = 0; column < columns; ++column) {
                        const auto x = insetLeft + static_cast<std::uint32_t>(
                            static_cast<std::uint64_t>(insetRight - insetLeft) * column / (columns - 1));
                        const auto y = insetTop + static_cast<std::uint32_t>(
                            static_cast<std::uint64_t>(insetBottom - insetTop) * row / (rows - 1));
                        const auto sourceX = static_cast<std::uint64_t>(x) * input.step;
                        const auto sourceY = static_cast<std::uint64_t>(y) * input.step;
                        if (sourceX < region.left || sourceX >= region.right ||
                            sourceY < region.top || sourceY >= region.bottom)
                            return false;
                        const auto index = static_cast<std::size_t>(y) * input.gridWidth + x;
                        if (collectValidation) {
                            bucket.validationLabels.push_back({static_cast<std::uint32_t>(sourceX),
                                                               static_cast<std::uint32_t>(sourceY),
                                                               region.foreground});
                            bucket.validationGridIndices.push_back(index);
                        } else {
                            TrainingSample sample;
                            sample.features = neighborhoodAt(input, static_cast<int>(x), static_cast<int>(y));
                            sample.foreground = region.foreground;
                            bucket.samples.push_back(std::move(sample));
                            regionTrainingGridIndices.push_back(index);
                        }
                    }
                }
                return true;
            };

            const auto innerLeft = gridLeft + 1;
            const auto innerTop = gridTop + 1;
            const auto innerRight = gridRight - 1;
            const auto innerBottom = gridBottom - 1;
            if (innerRight < innerLeft || innerBottom < innerTop) return {};
            const auto extentX = innerRight - innerLeft + 1;
            const auto splitX = innerLeft + extentX / 3;
            const auto validationLeft = innerLeft + 2 * extentX / 3;
            const auto trainRight = splitX > innerLeft ? splitX - 1 : innerLeft;
            const auto validationRight = innerRight;
            if (trainRight - innerLeft + 1 < 3 || validationRight - validationLeft + 1 < 3 ||
                !sampleRectangle(innerLeft, innerTop, trainRight, innerBottom,
                                 trainingColumns, trainingRows, false) ||
                !sampleRectangle(validationLeft, innerTop, validationRight, innerBottom,
                                 validationColumns, validationRows, true))
                regionUsable = false;
            if (!regionUsable) continue;

            ++regionsPerClass[classIndex];
            for (const auto index : regionTrainingGridIndices) trainingGrid[index] = 1;
            regionBuckets[classIndex].push_back(std::move(bucket));
        }

        RegionTrainingData result;
        if (progress) progress(1.0f);
        std::array<std::size_t, 2> sampleCounts{};
        std::array<std::size_t, 2> validationCounts{};
        for (std::size_t classIndex = 0; classIndex < regionBuckets.size(); ++classIndex) {
            for (const auto& bucket : regionBuckets[classIndex]) {
                sampleCounts[classIndex] += bucket.samples.size();
                validationCounts[classIndex] += static_cast<std::size_t>(std::count_if(
                    bucket.validationGridIndices.begin(), bucket.validationGridIndices.end(),
                    [&trainingGrid](std::size_t index) { return trainingGrid[index] == 0; }));
            }
        }

        const auto balancedSampleCount = sampleCounts[0] && sampleCounts[1]
            ? std::min(sampleCounts[0], sampleCounts[1])
            : std::max(sampleCounts[0], sampleCounts[1]);
        const auto balancedSamples = std::array{
            roundRobinRegionValues(regionBuckets[0], &RegionSampleBucket::samples, balancedSampleCount),
            roundRobinRegionValues(regionBuckets[1], &RegionSampleBucket::samples, balancedSampleCount)};
        result.samples.reserve(balancedSampleCount * 2);
        for (std::size_t index = 0; index < balancedSampleCount; ++index) {
            for (std::size_t classIndex = 0; classIndex < balancedSamples.size(); ++classIndex) {
                if (index < balancedSamples[classIndex].size())
                    result.samples.push_back(std::move(balancedSamples[classIndex][index]));
            }
        }

        const auto balancedValidationCount = validationCounts[0] && validationCounts[1]
            ? std::min(validationCounts[0], validationCounts[1])
            : std::max(validationCounts[0], validationCounts[1]);
        std::array<std::vector<PointLabel>, 2> balancedValidation;
        for (std::size_t classIndex = 0; classIndex < balancedValidation.size(); ++classIndex) {
            std::vector<RegionSampleBucket> eligibleBuckets;
            eligibleBuckets.reserve(regionBuckets[classIndex].size());
            for (const auto& sourceBucket : regionBuckets[classIndex]) {
                RegionSampleBucket bucket;
                for (std::size_t index = 0; index < sourceBucket.validationLabels.size(); ++index) {
                    if (trainingGrid[sourceBucket.validationGridIndices[index]]) continue;
                    bucket.validationLabels.push_back(sourceBucket.validationLabels[index]);
                }
                eligibleBuckets.push_back(std::move(bucket));
            }
            balancedValidation[classIndex] = roundRobinRegionValues(
                eligibleBuckets, &RegionSampleBucket::validationLabels, balancedValidationCount);
        }
        result.validationLabels.reserve(balancedValidationCount * 2);
        for (std::size_t index = 0; index < balancedValidationCount; ++index) {
            for (std::size_t classIndex = 0; classIndex < balancedValidation.size(); ++classIndex) {
                if (index < balancedValidation[classIndex].size())
                    result.validationLabels.push_back(std::move(balancedValidation[classIndex][index]));
            }
        }
        return result;
    } catch (...) {
        return {};
    }
}

bool train(Network& network, std::span<const TrainingSample> samples, const Cancel& cancel,
           const Progress& progress) {
    if (samples.empty() || cancelled(cancel)) return false;
    try {
        std::array<std::vector<std::size_t>, 2> byClass;
        for (std::size_t index = 0; index < samples.size(); ++index) {
            if ((index & 0x3fu) == 0 && cancelled(cancel)) return false;
            if (!std::all_of(samples[index].features.begin(), samples[index].features.end(),
                             [](float value) { return std::isfinite(value); }))
                return false;
            byClass[samples[index].foreground ? 1 : 0].push_back(index);
        }
        if (byClass[0].empty() || byClass[1].empty()) return false;
        for (auto& indices : byClass) {
            if (indices.size() <= kMaximumSamplesPerClass) continue;
            std::vector<std::size_t> evenlySampled;
            evenlySampled.reserve(kMaximumSamplesPerClass);
            for (std::size_t index = 0; index < kMaximumSamplesPerClass; ++index)
                evenlySampled.push_back(indices[index * indices.size() / kMaximumSamplesPerClass]);
            indices = std::move(evenlySampled);
        }
        const auto examplesPerClass = std::max(byClass[0].size(), byClass[1].size());

        auto candidateWeights = network.trained() ? network.weights : makeInitialWeights();
        Gradients gradients;
        AdamState adam;
        std::vector<std::size_t> epochOrder;
        epochOrder.reserve(examplesPerClass * 2);
        std::uint32_t randomState = 0x91e10da5u;
        std::uint64_t update = 0;

        for (std::uint32_t epoch = 0; epoch < kEpochCount; ++epoch) {
            if (cancelled(cancel)) return false;
            epochOrder.clear();
            for (std::size_t index = 0; index < examplesPerClass; ++index) {
                epochOrder.push_back(byClass[0][index % byClass[0].size()]);
                epochOrder.push_back(byClass[1][index % byClass[1].size()]);
            }
            for (std::size_t index = epochOrder.size(); index > 1; --index) {
                const std::size_t other = nextRandom(randomState) % index;
                std::swap(epochOrder[index - 1], epochOrder[other]);
            }

            for (std::size_t start = 0; start < epochOrder.size(); start += kBatchSize) {
                if (cancelled(cancel)) return false;
                gradients.values.fill(0.0f);
                const auto end = std::min(start + kBatchSize, epochOrder.size());
                for (std::size_t index = start; index < end; ++index) {
                    const auto& sample = samples[epochOrder[index]];
                    accumulateGradient(candidateWeights, sample.features,
                                       sample.foreground ? 1.0f : 0.0f, gradients);
                }
                applyAdam(candidateWeights, gradients, adam, ++update,
                          1.0f / static_cast<float>(end - start));
            }
            if (progress) progress(static_cast<float>(epoch + 1) / kEpochCount);
        }

        if (cancelled(cancel) ||
            !std::all_of(candidateWeights.begin(), candidateWeights.end(),
                         [](float value) { return std::isfinite(value); }))
            return false;
        network.weights = std::move(candidateWeights);
        if (progress) progress(1.0f);
        return network.trained();
    } catch (...) {
        return false;
    }
}

ScoreMap predict(const Network& network, const Input& input, const Cancel& cancel,
                 const Progress& progress) {
    if (!network.trained() || !validInput(input) || cancelled(cancel)) return {};
    try {
        ScoreMap scores;
        scores.width = input.gridWidth;
        scores.height = input.gridHeight;
        scores.step = input.step;
        const auto count = static_cast<std::size_t>(input.gridWidth) * input.gridHeight;
        scores.scores.resize(count);
        std::vector<float> firstActivation(count * kFirstConvolutionChannels, 0.0f);

        for (std::uint32_t y = 0; y < input.gridHeight; ++y) {
            if (cancelled(cancel)) return {};
            for (std::uint32_t x = 0; x < input.gridWidth; ++x) {
                const auto base = (static_cast<std::size_t>(y) * input.gridWidth + x) *
                    kFirstConvolutionChannels;
                for (std::uint32_t outputChannel = 0; outputChannel < kFirstConvolutionChannels; ++outputChannel) {
                    float sum = network.weights[kFirstBiasOffset + outputChannel];
                    for (int kernelY = -2; kernelY <= 2; ++kernelY)
                        for (int kernelX = -2; kernelX <= 2; ++kernelX)
                            for (std::uint32_t channel = 0; channel < kFeatureCount; ++channel)
                                sum += network.weights[firstWeightIndex(kernelY + 2, kernelX + 2,
                                                                        channel, outputChannel)] *
                                    featureAt(input, static_cast<int>(x) + kernelX,
                                              static_cast<int>(y) + kernelY, channel);
                    firstActivation[base + outputChannel] = std::max(0.0f, sum);
                }
            }
            if (progress) progress(0.5f * static_cast<float>(y + 1) / input.gridHeight);
        }

        for (std::uint32_t y = 0; y < input.gridHeight; ++y) {
            if (cancelled(cancel)) return {};
            for (std::uint32_t x = 0; x < input.gridWidth; ++x) {
                float logit = network.weights[kOutputBiasOffset];
                for (std::uint32_t outputChannel = 0; outputChannel < kSecondConvolutionChannels; ++outputChannel) {
                    float sum = network.weights[kSecondBiasOffset + outputChannel];
                    for (int kernelY = -2; kernelY <= 2; ++kernelY) {
                        const int sourceY = reflectIndex(static_cast<int>(y) + kernelY,
                                                          static_cast<int>(input.gridHeight));
                        for (int kernelX = -2; kernelX <= 2; ++kernelX) {
                            const int sourceX = reflectIndex(static_cast<int>(x) + kernelX,
                                                              static_cast<int>(input.gridWidth));
                            const auto base = (static_cast<std::size_t>(sourceY) * input.gridWidth +
                                               static_cast<std::size_t>(sourceX)) * kFirstConvolutionChannels;
                            for (std::uint32_t inputChannel = 0; inputChannel < kFirstConvolutionChannels; ++inputChannel)
                                sum += network.weights[secondWeightIndex(outputChannel, kernelY + 2,
                                                                           kernelX + 2, inputChannel)] *
                                    firstActivation[base + inputChannel];
                        }
                    }
                    const float activation = std::max(0.0f, sum);
                logit += network.weights[kOutputWeightsOffset + outputChannel] * activation;
                }
                scores.scores[static_cast<std::size_t>(y) * input.gridWidth + x] = sigmoid(logit);
            }
            if (progress) progress(0.5f + 0.5f * static_cast<float>(y + 1) / input.gridHeight);
        }
        if (progress) progress(1.0f);
        return scores;
    } catch (...) {
        return {};
    }
}

} // namespace vg::calibration::ball

