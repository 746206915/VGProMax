#include "Filter.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace recon {

std::vector<std::complex<double>> buildRampFilter(const FFT& fft, double spacing, double cutoff) {
    if (!std::isfinite(cutoff) || !(cutoff > 0.0 && cutoff <= 1.0)) {
        throw std::invalid_argument("filter cutoff must be in (0, 1]");
    }
    std::vector<std::complex<double>> response(fft.n);
    response[0] = 1.0 / (4.0 * spacing);
    for (uint32_t tap = 1; tap < fft.n / 2; tap += 2) {
        const double value = -1.0 / (pi * pi * double(tap) * double(tap) * spacing);
        response[tap] = value;
        response[fft.n - tap] = value;
    }
    fft.run(response.data(), false);
    if (cutoff < 1.0) {
        const double half = 0.5 * double(fft.n);
        for (uint32_t frequency = 0; frequency < fft.n; ++frequency) {
            const uint32_t folded = std::min(frequency, fft.n - frequency);
            const double normalized = double(folded) / half;
            if (normalized > cutoff) {
                response[frequency] = {0.0, 0.0};
            }
        }
        for (uint32_t frequency = 1; frequency < fft.n / 2; ++frequency) {
            const double symmetric = 0.5 * (response[frequency].real() + response[fft.n - frequency].real());
            response[frequency] = {symmetric, 0.0};
            response[fft.n - frequency] = {symmetric, 0.0};
        }
        response[0] = {response[0].real(), 0.0};
        response[fft.n / 2] = {0.0, 0.0};
    }
    return response;
}

}
