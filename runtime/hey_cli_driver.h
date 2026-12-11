// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_CLI_DRIVER_H
#define HEY_CLI_DRIVER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

char *hey_driver_resolve_checkout_root(const char *argv0, char **exe_path_out);
char *hey_driver_read_version(const char *root);
int hey_driver_command_main(int argc, char **argv, const char *root, const char *self_path);
int hey_driver_multicall_dispatch(int argc, char **argv, bool *handled_out);

#ifdef __cplusplus
}
#endif

#endif /* HEY_CLI_DRIVER_H */
