// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_WINDOWS_SCHANNEL_H
#define JYT_WINDOWS_SCHANNEL_H

/* Native Windows Schannel TLS client backend implementing Hey's JYT_RUNTIME_PLATFORM_TLS seam.
 * Uses only Win32 secur32.dll / ws2_32.dll / kernel32.dll ABI types (compiles freestanding for
 * x86_64-pc-windows-msvc and x86_64-w64-windows-gnu without requiring external OpenSSL). */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

const char *jyt_runtime_platform_tls_provider_name(void);
void *jyt_runtime_platform_tls_connect(
    const char *host,
    long port,
    const char *sni,
    const char *ca_file,
    const char *ca_der_file,
    char *error,
    size_t error_len);
long jyt_runtime_platform_tls_read(void *ctx, unsigned char *buffer, size_t length);
long jyt_runtime_platform_tls_write(void *ctx, const unsigned char *buffer, size_t length);
int jyt_runtime_platform_tls_pending(void *ctx);
void jyt_runtime_platform_tls_release(void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* JYT_WINDOWS_SCHANNEL_H */
