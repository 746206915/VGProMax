#include "SliceApi.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
    const uint16_t volume[2][2][3] = {{{11, 17, 23}, {31, 47, 59}},
                                     {{101, 103, 107}, {109, 113, 127}}};
    uint16_t pixels[2][4] = {{0, 0, 0, 999}, {0, 0, 0, 999}};

    const SliceCreateInfo info = {
        .scalarType = SLICE_SCALAR_UINT16,
        .source = {.host = {volume, sizeof(volume)}}, .sizeX = 3, .sizeY = 2, .sizeZ = 2,
        .spacing = {2.0f, 2.0f, 1.0f}, .center = {10.0f, 20.0f, 30.0f}
    };
    const SliceRequest request = {
        .plane = SLICE_PLANE_XY, .width = 3, .height = 2,
        .spacing = 2.0f, .centerOffsetZ = 0.5f,
        .projection = SLICE_SLAB_MEAN, .slabPixels = 2
    };
    const SliceHostOutput output = {
        .scalarType = SLICE_SCALAR_UINT16,
        .data = pixels, .capacityBytes = sizeof(pixels), .rowPitchBytes = sizeof(pixels[0])
    };

    SliceHandle* handle = NULL;
    SliceStatus status = Slice_Create(SLICE_BACKEND_CPU, &info, &handle);
    if (status == SLICE_STATUS_OK) status = Slice_ExtractToHost(handle, &request, &output);
    Slice_Destroy(handle);
    if (status != SLICE_STATUS_OK) {
        fprintf(stderr, "Slice failed: %s\n", Slice_StatusString(status));
        return 1;
    }
    const uint16_t expected[2][4] = {{6, 9, 12, 999}, {16, 24, 30, 999}};
    if (memcmp(pixels, expected, sizeof(pixels)) != 0) {
        fputs("Unexpected slice pixels or row padding.\n", stderr);
        return 1;
    }
    printf("%d %d %d / %d %d %d\n", pixels[0][0], pixels[0][1], pixels[0][2],
           pixels[1][0], pixels[1][1], pixels[1][2]);
    return 0;
}
