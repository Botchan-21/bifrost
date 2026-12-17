#ifndef VK_PLATFORM_H_
#define VK_PLATFORM_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VKAPI_ATTR
#define VKAPI_CALL
#define VKAPI_PTR

#if defined(__GNUC__)
#define BIFROST_EXPORT __attribute__((visibility("default")))
#else
#define BIFROST_EXPORT
#endif

#ifdef __cplusplus
}
#endif

#endif /* VK_PLATFORM_H_ */
