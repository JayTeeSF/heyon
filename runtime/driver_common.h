// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_DRIVER_COMMON_H
#define JYT_DRIVER_COMMON_H

#include "jyt_driver_platform.h"
#include "jyt_cli_driver.h"
#include "jyt_sha256.h"

#if defined(__GNUC__) || defined(__clang__)
#define JYT_DRIVER_COMMON_FN static inline __attribute__((unused))
#else
#define JYT_DRIVER_COMMON_FN static inline
#endif

#endif /* JYT_DRIVER_COMMON_H */
