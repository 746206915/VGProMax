#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace vg::calibration::ball {

struct FrameView {
    std::span<const std::uint16_t> pixels;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct PointLabel {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    bool foreground = true;
};

// Right and bottom are exclusive. The box must contain only one class.
struct LabelRegion {
    std::uint32_t left = 0;
    std::uint32_t top = 0;
    std::uint32_t right = 0;
    std::uint32_t bottom = 0;
    bool foreground = true;
};

using Cancel = std::function<bool()>;
using Progress = std::function<void(float)>;

inline constexpr std::uint32_t kFeatureCount = 4;
inline constexpr std::uint32_t kConvolutionKernelSide = 5;
inline constexpr std::uint32_t kNeighborhoodSide = 9;
inline constexpr std::uint32_t kFirstConvolutionChannels = 4;
inline constexpr std::uint32_t kSecondConvolutionChannels = 4;
inline constexpr std::uint32_t kTargetGridDimension = 768;
inline constexpr std::size_t kNeighborhoodValueCount =
    kNeighborhoodSide * kNeighborhoodSide * kFeatureCount;
inline constexpr std::size_t kNetworkWeightCount = 813;

// `features` is row-major HWC float data normalized from source UInt16 pixels.
// The four values are intensity and 8, 32, and 80 px local contrasts. The
// sampled grid uses a source-pixel step of at most 4, so a 3072 x 3060
// frame uses a 768 x 765 score grid while preserving 4 px samples.
struct Input {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t step = 0;
    std::uint32_t gridWidth = 0;
    std::uint32_t gridHeight = 0;
    std::vector<float> features;
};

struct TrainingSample {
    std::array<float, kNeighborhoodValueCount> features{};
    bool foreground = true;
};

struct RegionTrainingData {
    std::vector<TrainingSample> samples;
    std::vector<PointLabel> validationLabels;
};

struct ScoreMap {
    // Width and height describe the probability grid. Grid coordinate (gx, gy)
    // maps to source pixel (gx * step, gy * step). Scores are row-major [0, 1].
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t step = 0;
    std::vector<float> scores;
};

struct Network {
    std::vector<float> weights;

    [[nodiscard]] bool trained() const noexcept;
};

[[nodiscard]] Input prepare(FrameView frame, const Cancel& cancel = {},
                            const Progress& progress = {});
[[nodiscard]] std::vector<TrainingSample> makeSamples(
    const Input& input, std::span<const PointLabel> labels, const Cancel& cancel = {},
    const Progress& progress = {});
[[nodiscard]] RegionTrainingData makeSamples(
    const Input& input, std::span<const LabelRegion> regions, const Cancel& cancel = {},
    const Progress& progress = {});
[[nodiscard]] bool train(Network& network, std::span<const TrainingSample> samples,
                         const Cancel& cancel = {}, const Progress& progress = {});
[[nodiscard]] ScoreMap predict(const Network& network, const Input& input,
                               const Cancel& cancel = {}, const Progress& progress = {});

// Empty inputs/results indicate invalid data, allocation failure, or cancellation.
// makeSamples may return a single class for accumulation across annotated frames.
// train requires both classes in the final combined sample set and is transactional.
// A false result leaves the supplied network weights untouched.

} // namespace vg::calibration::ball
