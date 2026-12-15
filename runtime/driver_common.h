// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_DRIVER_COMMON_H
#define HEY_DRIVER_COMMON_H

#include "hey_driver_platform.h"
#include "hey_cli_driver.h"
#include "hey_sha256.h"

#if defined(__GNUC__) || defined(__clang__)
#define HEY_DRIVER_COMMON_FN static inline __attribute__((unused))
#else
#define HEY_DRIVER_COMMON_FN static inline
#endif

#endif /* HEY_DRIVER_COMMON_H */
