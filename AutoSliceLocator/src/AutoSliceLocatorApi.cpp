#include "AutoSliceLocatorApi.h"

namespace {

constexpr uint32_t kApiVersion = (1U << 16U);

} // namespace

AUTOSLICELOCATOR_API uint32_t AUTOSLICELOCATOR_CALL AutoSliceLocator_GetApiVersion(void) {
    return kApiVersion;
}

AUTOSLICELOCATOR_API const char* AUTOSLICELOCATOR_CALL AutoSliceLocator_StatusString(
    AutoSliceLocatorStatus status) {
    switch (status) {
    case AUTO_SLICE_LOCATOR_STATUS_OK:
        return "Success";
    case AUTO_SLICE_LOCATOR_STATUS_INVALID_ARGUMENT:
        return "Invalid argument";
    case AUTO_SLICE_LOCATOR_STATUS_NOT_IMPLEMENTED:
        return "Automatic slice location is not implemented";
    case AUTO_SLICE_LOCATOR_STATUS_INTERNAL_ERROR:
        return "Internal error";
    default:
        return "Unknown AutoSliceLocator status";
    }
}
