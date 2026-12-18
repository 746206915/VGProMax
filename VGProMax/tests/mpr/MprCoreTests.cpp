#include "MprCore.h"
#include "../../imaging/ScalarType.h"

#include <array>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

using namespace vg::mpr;

namespace {
#define CHECK(expression) do { if (!(expression)) { std::cerr << __FILE__ << '(' << __LINE__ << "): CHECK failed: " << #expression << std::endl; std::exit(EXIT_FAILURE); } } while (false)
SlicePlane Axial(double z = 0) { return {{0,0,z}, {1,0,0}, {0,1,0}, {0,0,1}}; }

void TestUInt16AndClamp() {
    std::vector<std::uint16_t> voxels(27);
    for (std::size_t z=0; z<3; ++z) for (std::size_t y=0; y<3; ++y) for (std::size_t x=0; x<3; ++x)
        voxels[(z*3+y)*3+x] = static_cast<std::uint16_t>(x+10*y+100*z);
    VolumeView volume{voxels.data(), voxels.size()*sizeof(voxels[0]), 3,3,3, ScalarType::UInt16,1,1,1};
    SliceRequest req; req.plane=Axial(); req.width=req.height=3; req.boundary=BoundaryMode::Clamp;
    SliceResult out; std::string error;
    CHECK(ExtractSlice(volume,req,&out,&error));
    CHECK(out.values[0]==100 && out.values[2]==102 && out.values[4]==111 && out.values[8]==122);
    req.plane.center.x=100;
    CHECK(ExtractSlice(volume,req,&out,&error) && out.values[4]==112);
}

void TestFloatInterpolationEvenDimensions() {
    const float voxels[]={0,2,4,6};
    VolumeView volume{voxels,sizeof(voxels),2,2,1,ScalarType::Float32,1,1,2};
    SliceRequest req; req.plane=Axial(); req.width=req.height=1; req.boundary=BoundaryMode::Clamp;
    SliceResult out; std::string error;
    CHECK(ExtractSlice(volume,req,&out,&error));
    CHECK(std::abs(out.values[0]-3.0f)<1e-6f);
}

void TestFloat16Input() {
    const std::array<std::uint16_t, 4> voxels{0x3c00u, 0x4000u, 0x4200u, 0x4400u};
    VolumeView volume{voxels.data(), sizeof(voxels), 2, 2, 1, ScalarType::Float16, 1, 1, 2};
    SliceRequest request;
    request.plane = Axial();
    request.width = request.height = 1;
    request.boundary = BoundaryMode::Clamp;
    SliceResult output;
    std::string error;
    CHECK(ExtractSlice(volume, request, &output, &error));
    CHECK(std::abs(output.values[0] - 2.5f) < 1e-6f);
    CHECK(vg::imaging::Float16ToFloat(0x0001u) > 0.0f);
    CHECK(vg::imaging::Float16ToFloat(0x7c00u) == std::numeric_limits<float>::infinity());
}

void TestTranslatedRotatedVolume() {
    std::vector<float> voxels(9);
    for (std::size_t y=0; y<3; ++y) for (std::size_t x=0; x<3; ++x)
        voxels[y*3+x] = static_cast<float>(x+10*y);
    VolumeView volume{voxels.data(), voxels.size()*sizeof(voxels[0]), 3,3,1,
                      ScalarType::Float32,1,1,1};
    volume.center = {10,20,30};
    volume.axisX = {0,1,0};
    volume.axisY = {-1,0,0};
    SliceRequest req; req.plane={{10,20,30},{1,0,0},{0,1,0},{0,0,1}};
    req.width=req.height=3; req.boundary=BoundaryMode::Clamp;
    SliceResult out; std::string error;
    CHECK(ExtractSlice(volume,req,&out,&error));
    CHECK(out.values[1*3+1]==11);
    CHECK(out.values[1*3+2]==1);
    CHECK(out.values[1*3+0]==21);
    CHECK(out.values[2*3+1]==12);
    volume.axisZ = {0,0,-1};
    CHECK(!ValidateVolume(volume,&error) && !error.empty());
}

void TestBoundaryAndSlabs() {
    const float voxels[]={1,3,5};
    VolumeView volume{voxels,sizeof(voxels),1,1,3,ScalarType::Float32,1,1,1};
    SliceRequest req; req.plane=Axial(); req.width=req.height=1; req.boundary=BoundaryMode::Constant;
    req.outsideValue=-10; req.projection=SlabProjection::Maximum; req.slabThickness=2; req.slabSamples=3;
    SliceResult out; std::string error;
    CHECK(ExtractSlice(volume,req,&out,&error) && out.values[0]==5);
    req.projection=SlabProjection::Mean;
    CHECK(ExtractSlice(volume,req,&out,&error) && std::abs(out.values[0]-3)<1e-6f);
    req.projection=SlabProjection::Minimum;
    CHECK(ExtractSlice(volume,req,&out,&error) && out.values[0]==1);
    req.plane.center.z=3; req.projection=SlabProjection::Single; req.slabThickness=0; req.slabSamples=1;
    CHECK(ExtractSlice(volume,req,&out,&error) && out.values[0]==-10);
}

template <typename Voxel>
std::array<Voxel, 36> MakeRampVoxels(double bias) {
    std::array<Voxel, 36> voxels{};
    std::size_t index = 0;
    for (int depth = 0; depth < 3; ++depth)
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 4; ++col)
                voxels[index++] = static_cast<Voxel>(bias + 16 * col + 8 * row + 24 * depth);
    return voxels;
}

template <typename Voxel>
VolumeView RotatedRampView(const std::array<Voxel, 36>& voxels, ScalarType type) {
    return {voxels.data(), voxels.size() * sizeof(Voxel), 4, 3, 3, type, 2, 4, 1,
            {8, -4, 16}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};
}

SliceRequest ObliqueRampRequest() {
    SliceRequest request;
    request.plane = {{8, -3.5, 17}, {-0.8, 0.6, 0}, {0, 0, 1}, {0.6, 0.8, 0}};
    request.width = request.height = 2;
    request.spacingU = 1.25;
    request.spacingV = 2;
    request.outsideValue = -9;
    return request;
}

template <typename Pixel, std::size_t count>
std::array<Pixel, count> ExtractPixels(const VolumeView& volume, const SliceRequest& request,
                                       ScalarType outputType) {
    SliceBuffer buffer;
    CHECK(ExtractSlice(volume, request, outputType, &buffer));
    CHECK(buffer.width() == request.width && buffer.height() == request.height);
    CHECK(buffer.scalarType() == outputType && buffer.byteSize() == count * sizeof(Pixel));
    CHECK(buffer.stride() == request.width * sizeof(Pixel));
    std::array<Pixel, count> pixels{};
    std::memcpy(pixels.data(), buffer.data(), buffer.byteSize());
    return pixels;
}

void CheckRampSlice(const VolumeView& volume, const SliceRequest& request,
                    const std::array<float, 4>& expectedFloat,
                    const std::array<std::uint16_t, 4>& expectedUInt16) {
    const auto actualFloat = ExtractPixels<float, 4>(volume, request, ScalarType::Float32);
    for (std::size_t index = 0; index < actualFloat.size(); ++index) {
        const bool matches = std::abs(actualFloat[index] - expectedFloat[index]) <= 1e-5f;
        if (!matches)
            std::cerr << "Ramp pixel " << index << ": expected " << expectedFloat[index]
                      << ", got " << actualFloat[index] << '\n';
        CHECK(matches);
    }
    const auto actualUInt16 = ExtractPixels<std::uint16_t, 4>(volume, request, ScalarType::UInt16);
    CHECK(actualUInt16 == expectedUInt16);
}

void TestAnisotropicRotatedObliqueAndSlabs() {
    const auto voxels = MakeRampVoxels<std::uint16_t>(0);
    const auto volume = RotatedRampView(voxels, ScalarType::UInt16);
    auto request = ObliqueRampRequest();
    CheckRampSlice(volume, request, {69, 51, 73, 55}, {69, 51, 73, 55});

    request.slabThickness = 2.5;
    request.slabSamples = 3;
    request.projection = SlabProjection::Minimum;
    CheckRampSlice(volume, request, {-9, -9, -9, -9}, {0, 0, 0, 0});
    request.projection = SlabProjection::Maximum;
    CheckRampSlice(volume, request, {69, 77, 73, 81}, {69, 77, 73, 81});
    request.projection = SlabProjection::Mean;
    CheckRampSlice(volume, request, {103.f / 3, 119.f / 3, 37, 127.f / 3}, {34, 40, 37, 42});

    request.boundary = BoundaryMode::Clamp;
    CheckRampSlice(volume, request, {67, 53, 71, 57}, {67, 53, 71, 57});
    request.projection = SlabProjection::Minimum;
    CheckRampSlice(volume, request, {43, 31, 47, 35}, {43, 31, 47, 35});
    request.projection = SlabProjection::Maximum;
    CheckRampSlice(volume, request, {89, 77, 93, 81}, {89, 77, 93, 81});

    request.slabSamples = 1;
    CheckRampSlice(volume, request, {69, 51, 73, 55}, {69, 51, 73, 55});
}

template <typename Voxel>
void CheckObliqueScalarInput(ScalarType type, float bias,
                             const std::array<std::uint16_t, 4>& expectedUInt16) {
    const auto voxels = MakeRampVoxels<Voxel>(bias);
    const auto volume = RotatedRampView(voxels, type);
    CheckRampSlice(volume, ObliqueRampRequest(), {bias + 69, bias + 51, bias + 73, bias + 55},
                   expectedUInt16);
}

void TestObliqueScalarInputs() {
    CheckObliqueScalarInput<std::uint8_t>(ScalarType::UInt8, 128, {197, 179, 201, 183});
    CheckObliqueScalarInput<std::int8_t>(ScalarType::Int8, -64, {5, 0, 9, 0});
    CheckObliqueScalarInput<std::uint16_t>(ScalarType::UInt16, 32768, {32837, 32819, 32841, 32823});
    CheckObliqueScalarInput<std::int16_t>(ScalarType::Int16, -32000, {0, 0, 0, 0});
    CheckObliqueScalarInput<std::uint32_t>(ScalarType::UInt32, 1000000, {65535, 65535, 65535, 65535});
    CheckObliqueScalarInput<std::int32_t>(ScalarType::Int32, -1000000, {0, 0, 0, 0});
    CheckObliqueScalarInput<float>(ScalarType::Float32, 0.5f, {70, 52, 74, 56});
}

void TestVoxelCenterExtent() {
    const float voxels[] = {6, 14};
    const VolumeView volume{voxels, sizeof(voxels), 2, 1, 1, ScalarType::Float32, 2, 1, 1};
    SliceRequest request;
    request.plane = Axial();
    request.width = 5;
    request.height = 1;
    request.outsideValue = -9;
    const std::array<float, 5> expectedConstant{-9, 6, 10, 14, -9};
    CHECK((ExtractPixels<float, 5>(volume, request, ScalarType::Float32) == expectedConstant));
    request.boundary = BoundaryMode::Clamp;
    const std::array<float, 5> expectedClamp{6, 6, 10, 14, 14};
    CHECK((ExtractPixels<float, 5>(volume, request, ScalarType::Float32) == expectedClamp));
}

void TestValidation() {
    const float voxel=0;
    VolumeView volume{&voxel,sizeof(voxel),1,1,1,ScalarType::Float32,0,1,1};
    std::string error;
    CHECK(!ValidateVolume(volume,&error) && !error.empty());
}

void TestOwnedSliceBufferAndOutputConversion() {
    const float voxels[] = {-1.25f, 1.5f, 65534.6f, 70000.0f};
    VolumeView volume{voxels, sizeof(voxels), 4, 1, 1, ScalarType::Float32, 1, 1, 1};
    SliceRequest req; req.plane=Axial(); req.width=4; req.height=1; req.boundary=BoundaryMode::Clamp;
    std::string error;

    vg::imaging::SliceBuffer u16;
    CHECK(ExtractSlice(volume, req, ScalarType::UInt16, &u16, &error));
    CHECK(u16.width() == 4 && u16.height() == 1 && u16.rowBytes() == 8);
    CHECK(u16.byteSize() == 8 && u16.scalarType() == ScalarType::UInt16);
    std::uint16_t pixels[4];
    std::memcpy(pixels, u16.data(), sizeof(pixels));
    CHECK(pixels[0] == 0 && pixels[1] == 2 && pixels[2] == 65535 && pixels[3] == 65535);

    vg::imaging::SliceBuffer moved = std::move(u16);
    CHECK(u16.empty() && u16.width() == 0 && u16.height() == 0 && moved.byteSize() == 8);
    vg::imaging::SliceBuffer f32;
    CHECK(ExtractSlice(volume, req, ScalarType::Float32, &f32, &error));
    CHECK(f32.rowBytes() == 4 * sizeof(float));
    float values[4];
    std::memcpy(values, f32.data(), sizeof(values));
    CHECK(values[0] == -1.25f && values[1] == 1.5f && values[2] == 65534.6f && values[3] == 70000.0f);

    CHECK(!ExtractSlice(volume, req, ScalarType::UInt8, &f32, &error));
    CHECK(!error.empty());
}

void TestUInt16HalfThreshold() {
    const std::array<float, 3> voxels{std::nextafter(0.5f, 0.f), 0.5f, std::nextafter(0.5f, 1.f)};
    const VolumeView volume{voxels.data(), voxels.size() * sizeof(float), 3, 1, 1, ScalarType::Float32};
    SliceRequest request;
    request.plane = Axial();
    request.width = voxels.size();
    request.height = 1;
    CHECK((ExtractPixels<float, 3>(volume, request, ScalarType::Float32) == voxels));
    const auto pixels = ExtractPixels<std::uint16_t, 3>(volume, request, ScalarType::UInt16);
    if (pixels.front() != 0)
        std::cerr << "UInt16 just below 0.5: expected 0, got " << pixels.front() << '\n';
    const std::array<std::uint16_t, 3> expected{0, 1, 1};
    CHECK(pixels == expected);
}

void TestScalarTypeContractAndSliceBufferLayout() {
    using vg::imaging::IsSliceBufferScalarType;
    using vg::imaging::IsValidScalarType;
    using vg::imaging::ScalarTypeSize;
    using vg::imaging::SliceBuffer;

    CHECK(ScalarTypeSize(ScalarType::UInt8) == sizeof(std::uint8_t));
    CHECK(ScalarTypeSize(ScalarType::Int8) == sizeof(std::int8_t));
    CHECK(ScalarTypeSize(ScalarType::UInt16) == sizeof(std::uint16_t));
    CHECK(ScalarTypeSize(ScalarType::Int16) == sizeof(std::int16_t));
    CHECK(ScalarTypeSize(ScalarType::UInt32) == sizeof(std::uint32_t));
    CHECK(ScalarTypeSize(ScalarType::Int32) == sizeof(std::int32_t));
    CHECK(ScalarTypeSize(ScalarType::Float32) == sizeof(float));
    CHECK(ScalarTypeSize(ScalarType::Float16) == sizeof(std::uint16_t));
    CHECK(IsValidScalarType(ScalarType::Float32));
    CHECK(!IsValidScalarType(static_cast<ScalarType>(99)));
    CHECK(!IsSliceBufferScalarType(ScalarType::UInt8));
    CHECK(IsSliceBufferScalarType(ScalarType::UInt16));
    CHECK(IsSliceBufferScalarType(ScalarType::Float32));
    CHECK(!IsSliceBufferScalarType(ScalarType::Float16));

    SliceBuffer buffer;
    CHECK(buffer.Reset(2, 2, ScalarType::UInt16));
    CHECK(buffer.width() == 2 && buffer.height() == 2);
    CHECK(buffer.rowBytes() == 4 && buffer.stride() == 4 && buffer.byteSize() == 8);
    const std::uint16_t u16[] = {0x1234, 0xabcd, 0x0001, 0xffff};
    std::memcpy(buffer.data(), u16, sizeof(u16));
    CHECK(std::memcmp(buffer.data(), u16, sizeof(u16)) == 0);
    std::uint16_t decoded[4]{};
    std::memcpy(decoded, buffer.data(), sizeof(decoded));
    for (std::size_t i = 0; i < 4; ++i) CHECK(decoded[i] == u16[i]);

    CHECK(buffer.Reset(2, 1, ScalarType::Float32));
    CHECK(buffer.rowBytes() == 2 * sizeof(float) && buffer.byteSize() == 2 * sizeof(float));
    const float f32[] = {1.25f, -2.5f};
    std::memcpy(buffer.data(), f32, sizeof(f32));
    CHECK(std::memcmp(buffer.data(), f32, sizeof(f32)) == 0);
    float decodedFloat[2]{};
    std::memcpy(decodedFloat, buffer.data(), sizeof(decodedFloat));
    CHECK(decodedFloat[0] == f32[0] && decodedFloat[1] == f32[1]);

    const auto* previousData = buffer.data();
    const auto previousSize = buffer.byteSize();
    CHECK(!buffer.Reset(2, 1, ScalarType::UInt32));
    CHECK(buffer.data() == previousData && buffer.byteSize() == previousSize);
    CHECK(buffer.scalarType() == ScalarType::Float32);
}

void TestUInt32AndInt32PrecisionBoundary() {
    const std::uint32_t unsignedVoxels[] = {
        0u, 1u, 16777215u, 16777216u, 16777217u, std::numeric_limits<std::uint32_t>::max()
    };
    VolumeView unsignedVolume{unsignedVoxels, sizeof(unsignedVoxels), 6, 1, 1, ScalarType::UInt32, 1, 1, 1};
    SliceRequest req; req.plane=Axial(); req.width=6; req.height=1; req.boundary=BoundaryMode::Clamp;
    SliceResult out; std::string error;
    CHECK(ExtractSlice(unsignedVolume, req, &out, &error));
    CHECK(out.values[0] == 0.0f && out.values[1] == 1.0f);
    CHECK(out.values[2] == 16777215.0f && out.values[3] == 16777216.0f);
    CHECK(out.values[4] == 16777216.0f);
    CHECK(out.values[5] == 4294967296.0f);
    CHECK(unsignedVoxels[4] == 16777217u && unsignedVoxels[5] == std::numeric_limits<std::uint32_t>::max());

    const std::int32_t signedVoxels[] = {
        std::numeric_limits<std::int32_t>::min(), -16777217, -16777216, -16777215,
        -1, 0, 1, 16777215, 16777216, 16777217, std::numeric_limits<std::int32_t>::max()
    };
    VolumeView signedVolume{signedVoxels, sizeof(signedVoxels), 11, 1, 1, ScalarType::Int32, 1, 1, 1};
    req.width = 11;
    CHECK(ExtractSlice(signedVolume, req, &out, &error));
    CHECK(out.values[0] == -2147483648.0f);
    CHECK(out.values[1] == -16777216.0f && out.values[2] == -16777216.0f);
    CHECK(out.values[3] == -16777215.0f && out.values[4] == -1.0f && out.values[5] == 0.0f);
    CHECK(out.values[6] == 1.0f && out.values[7] == 16777215.0f);
    CHECK(out.values[8] == 16777216.0f && out.values[9] == 16777216.0f);
    CHECK(out.values[10] == 2147483648.0f);
    CHECK(signedVoxels[1] == -16777217 && signedVoxels[9] == 16777217);
}
}

int main() {
    TestUInt16AndClamp();
    TestFloatInterpolationEvenDimensions();
    TestFloat16Input();
    TestTranslatedRotatedVolume();
    TestBoundaryAndSlabs();
    TestAnisotropicRotatedObliqueAndSlabs();
    TestObliqueScalarInputs();
    TestVoxelCenterExtent();
    TestValidation();
    TestOwnedSliceBufferAndOutputConversion();
    TestUInt16HalfThreshold();
    TestScalarTypeContractAndSliceBufferLayout();
    TestUInt32AndInt32PrecisionBoundary();
    std::cout << "MprCore tests passed\n";
}
