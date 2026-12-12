// SPDX-License-Identifier: Apache-2.0
/* Minimal C11 fast-version & execve trampoline to the compiled pure-Hey driver (`hey-driver`). */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#else
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#endif

#include "driver_common.h"

#ifndef HEY_VERSION
#define HEY_VERSION "0.0.0"
#endif

static bool hey_tramp_looks_like_root(const char *cand) {
  if (cand == NULL || cand[0] == '\0') return false;
  static const char *const markers[] = {
    "stdlib/Version.jyt", "stdlib/Version.hey", "libexec/hey/hey-driver", "libexec/hey/hey-driver.exe",
    "build/hey-driver", "build/hey-driver.exe", "libexec/hey/hey-selfc-pipeline",
    "build/hey-selfc-pipeline", "runtime/hey_runtime_bundle.c"
  };
  for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) {
    char *m = hey_os_join(cand, markers[i]);
    bool ok = (m != NULL && hey_os_is_file(m));
    free(m);
    if (ok) return true;
  }
  return false;
}

char *hey_driver_resolve_checkout_root(const char *argv0, char **exe_path_out) {
  char *exe = hey_os_executable_path(argv0);
  if (exe_path_out != NULL) *exe_path_out = hey_os_strdup(exe != NULL ? exe : "");
  const char *explicit_root = getenv("JAYOTEE_ROOT");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("JYT_ROOT");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("JAYOTEE_HOME");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("JYT_HOME");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("HEY_ROOT");
  if (explicit_root != NULL && explicit_root[0] != '\0' && hey_os_is_dir(explicit_root)) {
    free(exe);
    return hey_os_realpath_or_copy(explicit_root);
  }
  if (exe != NULL) {
    char *dir1 = hey_os_parent(exe);
    free(exe);
    if (dir1 != NULL) {
      char *cand1 = hey_os_parent(dir1);
      free(dir1);
      if (cand1 != NULL) {
        if (hey_tramp_looks_like_root(cand1)) return cand1;
        char *cand2 = hey_os_parent(cand1);
        if (cand2 != NULL) {
          if (hey_tramp_looks_like_root(cand2)) { free(cand1); return cand2; }
          free(cand2);
        }
        return cand1;
      }
    }
  }
  return hey_os_getcwd();
}

char *hey_driver_read_version(const char *root) {
  (void)root;
  return hey_os_strdup((strcmp(HEY_VERSION, "unknown") != 0 && HEY_VERSION[0] != '\0') ? HEY_VERSION : "0.0.0");
}

static char *hey_tramp_find_driver(const char *root, const char *exe_path) {
  if (exe_path != NULL && exe_path[0] != '\0') {
    char *dir = hey_os_parent(exe_path);
    if (dir != NULL) {
      char *sib = hey_os_join(dir, "hey-driver");
      free(dir);
      char *r = hey_os_resolve_exec_candidate(sib);
      free(sib);
      if (r != NULL) return r;
    }
  }
  static const char *const cands[] = { "libexec/hey/hey-driver", "build/hey-driver" };
  for (size_t i = 0; i < 2U; i++) {
    char *p = hey_os_join(root, cands[i]);
    char *r = hey_os_resolve_exec_candidate(p);
    free(p);
    if (r != NULL) return r;
  }
  return NULL;
}

static int hey_tramp_exec_driver(const char *root, const char *prog, const char *self_path, int argc, char **argv) {
  char *ver_jyt = hey_os_join(root, "stdlib/Version.jyt");
  char *ver_hey = hey_os_join(root, "stdlib/Version.hey");
  bool has_ver = (ver_jyt != NULL && hey_os_is_file(ver_jyt)) || (ver_hey != NULL && hey_os_is_file(ver_hey));
  free(ver_jyt);
  free(ver_hey);
  if (has_ver) {
    hey_os_setenv("HEY_ROOT", root);
    char *s = hey_os_join(root, "stdlib");
    if (s != NULL) { hey_os_setenv_if_unset("HEY_STDLIB_PATH", s); free(s); }
    char *b = hey_os_join(root, "build");
    if (b != NULL) { hey_os_setenv_if_unset("HEY_COMPILER_BUILD_DIR", b); free(b); }
  }
  char *driver = hey_tramp_find_driver(root, self_path);
  if (driver == NULL) {
    fprintf(stderr, "hey: compiled Hey driver (build/hey-driver) is missing under %s; run make build/hey-driver\n", root);
    return 70;
  }
  size_t n = (size_t)(argc > 0 ? argc - 1 : 0) + 5U;
  char **fwd = (char **)calloc(n + 1U, sizeof(char *));
  if (fwd == NULL) { free(driver); return 70; }
  size_t k = 0;
  fwd[k++] = driver;
  fwd[k++] = (char *)"--hey-driver-prog";
  fwd[k++] = (char *)(prog != NULL ? prog : "hey");
  fwd[k++] = (char *)"--hey-driver-self";
  fwd[k++] = (char *)(self_path != NULL ? self_path : "");
  for (int i = 1; i < argc; i++) fwd[k++] = argv[i];
  fwd[k] = NULL;
  (void)hey_os_exec_replace(driver, fwd);
  fprintf(stderr, "hey: could not execute driver %s: %s\n", driver, strerror(errno));
  free(fwd);
  free(driver);
  return 70;
}

int hey_driver_command_main(int argc, char **argv, const char *root, const char *self_path) {
  if (argc == 2 && argv[1] != NULL &&
      (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0 || strcmp(argv[1], "-v") == 0)) {
    char *v = hey_driver_read_version(root);
    printf("%s\n", v);
    free(v);
    return 0;
  }
  return hey_tramp_exec_driver(root, "hey", self_path, argc, argv);
}

static bool hey_tramp_eq_ci(const char *a, const char *b) {
  while (*a != '\0' && *b != '\0') {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
    if (ca != cb) return false;
    a++; b++;
  }
  return *a == '\0' && *b == '\0';
}

int hey_driver_multicall_dispatch(int argc, char **argv, bool *handled_out) {
  if (handled_out != NULL) *handled_out = false;
  const char *argv0 = (argc >= 1 && argv[0] != NULL) ? argv[0] : "hey";
  const char *base = hey_os_basename(argv0);
  char prog[64];
  size_t len = strlen(base);
  if (len >= 4U && hey_tramp_eq_ci(base + len - 4U, ".exe")) len -= 4U;
  if (len >= sizeof(prog)) len = sizeof(prog) - 1U;
  memcpy(prog, base, len);
  prog[len] = '\0';

  static const char *const names[] = {
    "hey-compile", "hey-phase", "hey-selfc", "hey-native",
    "hey-openssl-flags", "hey-toolchain", "hey-help", "hey-command",
    "jayotee-compile", "jayotee-phase", "jayotee-selfc", "jayotee-native",
    "jayotee-openssl-flags", "jayotee-toolchain", "jayotee-help", "jayotee-command"
  };
  bool matched = false;
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (hey_tramp_eq_ci(prog, names[i])) { matched = true; break; }
  }
  if (!matched) return 0;
  if (handled_out != NULL) *handled_out = true;

  char *exe_path = NULL;
  char *root = hey_driver_resolve_checkout_root(argv0, &exe_path);
  char *self_path = (argv0[0] != '\0' && hey_os_is_file(argv0))
      ? hey_os_abs_path(argv0)
      : hey_os_strdup(exe_path != NULL ? exe_path : argv0);
  int rc = hey_tramp_exec_driver(root, prog, self_path, argc, argv);
  free(self_path);
  free(exe_path);
  free(root);
  return rc;
}
