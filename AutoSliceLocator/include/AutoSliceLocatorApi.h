#ifndef AUTOSLICELOCATOR_API_H
#define AUTOSLICELOCATOR_API_H

#include <stdint.h>

#if defined(_WIN32)
#  if defined(AUTOSLICELOCATOR_EXPORTS)
#    define AUTOSLICELOCATOR_API __declspec(dllexport)
#  else
#    define AUTOSLICELOCATOR_API __declspec(dllimport)
#  endif
#  define AUTOSLICELOCATOR_CALL __cdecl
#else
#  define AUTOSLICELOCATOR_API
#  define AUTOSLICELOCATOR_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t AutoSliceLocatorStatus;
enum {
    AUTO_SLICE_LOCATOR_STATUS_OK = 0,
    AUTO_SLICE_LOCATOR_STATUS_INVALID_ARGUMENT = 1,
    AUTO_SLICE_LOCATOR_STATUS_NOT_IMPLEMENTED = 2,
    AUTO_SLICE_LOCATOR_STATUS_INTERNAL_ERROR = 3
};

/* Returns the API version as major << 16 | minor. */
AUTOSLICELOCATOR_API uint32_t AUTOSLICELOCATOR_CALL AutoSliceLocator_GetApiVersion(void);

/* Returns static text that remains valid for the lifetime of the process. */
AUTOSLICELOCATOR_API const char* AUTOSLICELOCATOR_CALL AutoSliceLocator_StatusString(
    AutoSliceLocatorStatus status);

#ifdef __cplusplus
}
#endif

#endif
