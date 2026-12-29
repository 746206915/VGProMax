#include "Filter.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace recon {
namespace {

template <class WindowFn>
std::vector<std::complex<double>> buildWindowedRamLakFilter(const FFT& fft, double spacing, double cutoff,
                                                            WindowFn&& windowAt, bool zeroNyquistAtFullCutoff) {
    if (!std::isfinite(cutoff) || !(cutoff > 0.0 && cutoff <= 1.0)) {
        throw std::invalid_argument("filter cutoff must be in (0, 1]");
    }
    auto response = buildRampFilter(fft, spacing, 1.0);
    const double half = 0.5 * double(fft.n);
    for (uint32_t frequency = 0; frequency < fft.n; ++frequency) {
        const uint32_t folded = std::min(frequency, fft.n - frequency);
        const double normalized = double(folded) / half;
        const double window = windowAt(normalized, cutoff);
        response[frequency] *= window;
    }
    for (uint32_t frequency = 1; frequency < fft.n / 2; ++frequency) {
        const double symmetric = 0.5 * (response[frequency].real() + response[fft.n - frequency].real());
        response[frequency] = {symmetric, 0.0};
        response[fft.n - frequency] = {symmetric, 0.0};
    }
    response[0] = {response[0].real(), 0.0};
    if (zeroNyquistAtFullCutoff || cutoff < 1.0) {
        response[fft.n / 2] = {0.0, 0.0};
    } else {
        response[fft.n / 2] = {response[fft.n / 2].real(), 0.0};
    }
    return response;
}

} // namespace

std::vector<std::complex<double>> buildHannRamLakFilter(const FFT& fft, double spacing, double cutoff) {
    return buildWindowedRamLakFilter(
        fft, spacing, cutoff,
        [](double normalized, double c) {
            if (normalized >= c) return 0.0;
            return 0.5 + 0.5 * std::cos(std::numbers::pi * (normalized / c));
        },
        true);
}

std::vector<std::complex<double>> buildCosineRamLakFilter(const FFT& fft, double spacing, double cutoff) {
    return buildWindowedRamLakFilter(
        fft, spacing, cutoff,
        [](double normalized, double c) {
            if (normalized >= c) return 0.0;
            return std::cos(0.5 * std::numbers::pi * (normalized / c));
        },
        true);
}

std::vector<std::complex<double>> buildHammingRamLakFilter(const FFT& fft, double spacing, double cutoff) {
    return buildWindowedRamLakFilter(
        fft, spacing, cutoff,
        [](double normalized, double c) {
            if (normalized > c) return 0.0;
            return 0.54 + 0.46 * std::cos(std::numbers::pi * (normalized / c));
        },
        false);
}

}
