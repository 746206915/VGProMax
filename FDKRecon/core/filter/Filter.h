#pragma once

#include <ReconApi.h>
#include <ReconMath.h>

#include <complex>
#include <vector>

namespace recon {

std::vector<std::complex<double>> buildFilter(const FFT& fft, double spacing, ReconFilterType type, double cutoff = 1.0);
std::vector<std::complex<double>> buildRampFilter(const FFT& fft, double spacing, double cutoff = 1.0);
std::vector<std::complex<double>> buildHannRamLakFilter(const FFT& fft, double spacing, double cutoff = 1.0);
std::vector<std::complex<double>> buildCosineRamLakFilter(const FFT& fft, double spacing, double cutoff = 1.0);
std::vector<std::complex<double>> buildHammingRamLakFilter(const FFT& fft, double spacing, double cutoff = 1.0);

inline std::vector<std::complex<double>> buildFilter(const FFT& fft, double spacing, ReconFilterType type, double cutoff) {
    switch (type) {
    case RECON_FILTER_RAMP:
        return buildRampFilter(fft, spacing, cutoff);
    case RECON_FILTER_HANN_RAM_LAK:
    case RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE:
    case RECON_FILTER_HANN_RAM_LAK_LEGACY:
        return buildHannRamLakFilter(fft, spacing, cutoff);
    case RECON_FILTER_COSINE_GEOMETRIC_SCALE:
        return buildCosineRamLakFilter(fft, spacing, cutoff);
    case RECON_FILTER_HAMMING_GEOMETRIC_SCALE:
        return buildHammingRamLakFilter(fft, spacing, cutoff);
    default:
        throw std::invalid_argument("invalid FDK filter type");
    }
}

}
