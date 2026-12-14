#include "Filter.h"

#include <algorithm>
#include <numbers>

namespace recon {

std::vector<std::complex<double>> buildHannRamLakFilter(const FFT& fft, double spacing) {
    auto response = buildRampFilter(fft, spacing);
    for (uint32_t frequency = 0; frequency < fft.n; ++frequency) {
        const uint32_t folded = std::min(frequency, fft.n - frequency);
        const double window = 0.5 + 0.5 * std::cos(2.0 * std::numbers::pi * double(folded) / fft.n);
        response[frequency] *= window;
    }
    for (uint32_t frequency = 1; frequency < fft.n / 2; ++frequency) {
        const double symmetric = 0.5 * (response[frequency].real() + response[fft.n - frequency].real());
        response[frequency] = {symmetric, 0.0};
        response[fft.n - frequency] = {symmetric, 0.0};
    }
    response[0] = {response[0].real(), 0.0};
    response[fft.n / 2] = {0.0, 0.0};
    return response;
}

}
