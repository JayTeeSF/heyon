// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_CLI_DRIVER_H
#define JYT_CLI_DRIVER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

char *jyt_driver_resolve_checkout_root(const char *argv0, char **exe_path_out);
char *jyt_driver_read_version(const char *root);
int jyt_driver_command_main(int argc, char **argv, const char *root, const char *self_path);
int jyt_driver_multicall_dispatch(int argc, char **argv, bool *handled_out);

#ifdef __cplusplus
}
#endif

#endif /* JYT_CLI_DRIVER_H */
