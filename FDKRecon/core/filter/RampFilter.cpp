#include "Filter.h"

namespace recon {

std::vector<std::complex<double>> buildRampFilter(const FFT& fft, double spacing) {
    std::vector<std::complex<double>> response(fft.n);
    response[0] = 1.0 / (4.0 * spacing);
    for (uint32_t tap = 1; tap < fft.n / 2; tap += 2) {
        const double value = -1.0 / (pi * pi * double(tap) * double(tap) * spacing);
        response[tap] = value;
        response[fft.n - tap] = value;
    }
    fft.run(response.data(), false);
    return response;
}

}
