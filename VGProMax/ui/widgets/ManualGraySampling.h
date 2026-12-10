#pragma once

#include "../../imaging/ScalarType.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

namespace vg::ui::gray_sampling {

using Range = std::pair<double, double>;

struct Histogram {
    std::array<std::uint64_t, 256> bins{};
    std::size_t finiteSamples = 0;
    std::optional<Range> rawRange;
    double domainMin = 0.0;
    double domainMax = 1.0;
    bool integral = false;
};

template<std::size_t SourceCount>
using Sources = std::array<std::span<const std::byte>, SourceCount>;

template<class Scalar, std::size_t SourceCount>
Histogram sampleTyped(const Sources<SourceCount>& sources, std::optional<Range> knownRange) {
    constexpr std::size_t blockSize = 64;
    constexpr std::size_t blockBudget = 256;
    static_assert(SourceCount == 1 || SourceCount == 3);
    constexpr auto blocks = blockBudget / SourceCount;
    const auto visitFinite = [&](auto consume) {
        for (const auto bytes : sources) {
            const auto count = bytes.size() / sizeof(Scalar);
            const auto visitBlock = [&](std::size_t start, std::size_t length) {
                for (auto index = start; index < start + length; ++index) {
                    Scalar scalar;
                    std::memcpy(&scalar, bytes.data() + index * sizeof(Scalar), sizeof(Scalar));
                    const double value = static_cast<double>(scalar);
                    if (std::isfinite(value)) consume(value);
                }
            };
            if (count <= blocks * blockSize) {
                visitBlock(0, count);
            } else {
                const auto lastStart = count - blockSize;
                constexpr auto gaps = blocks - 1;
                for (std::size_t block = 0; block < blocks; ++block) {
                    const auto start = (lastStart / gaps) * block + (lastStart % gaps) * block / gaps;
                    visitBlock(start, blockSize);
                }
            }
        }
    };

    Histogram result;
    result.integral = std::is_integral_v<Scalar>;
    constexpr double scalarMin = std::numeric_limits<Scalar>::lowest();
    constexpr double scalarMax = std::numeric_limits<Scalar>::max();
    if (knownRange && !(scalarMin <= knownRange->first && knownRange->first <= knownRange->second && knownRange->second <= scalarMax))
        knownRange.reset();
    if (!knownRange) {
        double low = std::numeric_limits<double>::infinity(), high = -low;
        visitFinite([&](double value) {
            low = std::min(low, value);
            high = std::max(high, value);
        });
        if (!std::isfinite(low)) return result;
        knownRange.emplace(low, high);
    }
    const auto [low, high] = *knownRange;
    result.rawRange = knownRange;
    result.domainMin = low;
    result.domainMax = high;
    if (low == high) {
        double padding = 1.0;
        if constexpr (std::is_floating_point_v<Scalar>)
            padding = std::max(static_cast<double>(std::numeric_limits<Scalar>::min()),
                               std::abs(low) * std::numeric_limits<Scalar>::epsilon());
        result.domainMin = static_cast<Scalar>(std::max(scalarMin, low - padding));
        result.domainMax = static_cast<Scalar>(std::min(scalarMax, high + padding));
    }
    visitFinite([&](double value) {
        const auto fraction = std::clamp((value - result.domainMin) / (result.domainMax - result.domainMin), 0.0, 1.0);
        const auto bin = std::min(static_cast<std::size_t>(fraction * result.bins.size()), result.bins.size() - 1);
        ++result.bins[bin];
        ++result.finiteSamples;
    });
    return result;
}

template<std::size_t SourceCount>
Histogram sampleFloat16(const Sources<SourceCount>& sources, std::optional<Range> knownRange) {
    Sources<SourceCount> converted;
    std::array<std::vector<float>, SourceCount> storage;
    constexpr std::size_t blockSize = 64;
    constexpr std::size_t blockBudget = 256;
    constexpr auto blocks = blockBudget / SourceCount;
    for (std::size_t source = 0; source < sources.size(); ++source) {
        const auto bytes = sources[source];
        const auto count = bytes.size() / sizeof(std::uint16_t);
        const auto appendBlock = [&](std::size_t start) {
            for (std::size_t index = start; index < start + blockSize; ++index) {
                std::uint16_t bits;
                std::memcpy(&bits, bytes.data() + index * sizeof(bits), sizeof(bits));
                storage[source].push_back(imaging::Float16ToFloat(bits));
            }
        };
        if (count <= blocks * blockSize) {
            storage[source].reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                std::uint16_t bits;
                std::memcpy(&bits, bytes.data() + index * sizeof(bits), sizeof(bits));
                storage[source].push_back(imaging::Float16ToFloat(bits));
            }
        } else {
            storage[source].reserve(blocks * blockSize);
            const auto lastStart = count - blockSize;
            constexpr auto gaps = blocks - 1;
            for (std::size_t block = 0; block < blocks; ++block) {
                const auto start = (lastStart / gaps) * block + (lastStart % gaps) * block / gaps;
                appendBlock(start);
            }
        }
        converted[source] = std::as_bytes(std::span(storage[source]));
    }
    return sampleTyped<float>(converted, knownRange);
}

template<std::size_t SourceCount>
Histogram sampleHistogram(imaging::ScalarType type, const Sources<SourceCount>& sources,
                          std::optional<Range> knownRange = {}) {
    using imaging::ScalarType;
    switch (type) {
    case ScalarType::UInt8: return sampleTyped<std::uint8_t>(sources, knownRange);
    case ScalarType::Int8: return sampleTyped<std::int8_t>(sources, knownRange);
    case ScalarType::UInt16: return sampleTyped<std::uint16_t>(sources, knownRange);
    case ScalarType::Int16: return sampleTyped<std::int16_t>(sources, knownRange);
    case ScalarType::UInt32: return sampleTyped<std::uint32_t>(sources, knownRange);
    case ScalarType::Int32: return sampleTyped<std::int32_t>(sources, knownRange);
    case ScalarType::Float32: return sampleTyped<float>(sources, knownRange);
    case ScalarType::Float16: return sampleFloat16(sources, knownRange);
    }
    return {};
}

} // namespace vg::ui::gray_sampling
