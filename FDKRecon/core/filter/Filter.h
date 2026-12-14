#pragma once

#include <ReconApi.h>
#include <ReconMath.h>

#include <complex>
#include <vector>

namespace recon {

std::vector<std::complex<double>> buildFilter(const FFT& fft, double spacing, ReconFilterType type);
std::vector<std::complex<double>> buildRampFilter(const FFT& fft, double spacing);
std::vector<std::complex<double>> buildHannRamLakFilter(const FFT& fft, double spacing);

inline std::vector<std::complex<double>> buildFilter(const FFT& fft, double spacing, ReconFilterType type) {
    switch (type) {
    case RECON_FILTER_RAMP:
        return buildRampFilter(fft, spacing);
    case RECON_FILTER_HANN_RAM_LAK:
        return buildHannRamLakFilter(fft, spacing);
    default:
        throw std::invalid_argument("invalid FDK filter type");
    }
}

}
