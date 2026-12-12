// SPDX-License-Identifier: Apache-2.0
/* Minimal C11 fast-version & execve trampoline to the compiled pure-Hey driver (`jyt-driver`). */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#else
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#endif

#include "driver_common.h"

#ifndef JYT_VERSION
#define JYT_VERSION "0.0.0"
#endif

static bool jyt_tramp_looks_like_root(const char *cand) {
  if (cand == NULL || cand[0] == '\0') return false;
  static const char *const markers[] = {
    "stdlib/Version.jyt", "stdlib/Version.hey", "libexec/jyt/jyt-driver", "libexec/jyt/jyt-driver.exe",
    "build/jyt-driver", "build/jyt-driver.exe", "libexec/jyt/jyt-selfc-pipeline",
    "build/jyt-selfc-pipeline", "runtime/jyt_runtime_bundle.c"
  };
  for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) {
    char *m = jyt_os_join(cand, markers[i]);
    bool ok = (m != NULL && jyt_os_is_file(m));
    free(m);
    if (ok) return true;
  }
  return false;
}

char *jyt_driver_resolve_checkout_root(const char *argv0, char **exe_path_out) {
  char *exe = jyt_os_executable_path(argv0);
  if (exe_path_out != NULL) *exe_path_out = jyt_os_strdup(exe != NULL ? exe : "");
  const char *explicit_root = getenv("JAYOTEE_ROOT");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("JYT_ROOT");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("JAYOTEE_HOME");
  if (explicit_root == NULL || explicit_root[0] == '\0') explicit_root = getenv("JYT_HOME");
  if (explicit_root != NULL && explicit_root[0] != '\0' && jyt_os_is_dir(explicit_root)) {
    free(exe);
    return jyt_os_realpath_or_copy(explicit_root);
  }
  if (exe != NULL) {
    char *dir1 = jyt_os_parent(exe);
    free(exe);
    if (dir1 != NULL) {
      char *cand1 = jyt_os_parent(dir1);
      free(dir1);
      if (cand1 != NULL) {
        if (jyt_tramp_looks_like_root(cand1)) return cand1;
        char *cand2 = jyt_os_parent(cand1);
        if (cand2 != NULL) {
          if (jyt_tramp_looks_like_root(cand2)) { free(cand1); return cand2; }
          free(cand2);
        }
        return cand1;
      }
    }
  }
  return jyt_os_getcwd();
}

char *jyt_driver_read_version(const char *root) {
  (void)root;
  return jyt_os_strdup((strcmp(JYT_VERSION, "unknown") != 0 && JYT_VERSION[0] != '\0') ? JYT_VERSION : "0.0.0");
}

static char *jyt_tramp_find_driver(const char *root, const char *exe_path) {
  if (exe_path != NULL && exe_path[0] != '\0') {
    char *dir = jyt_os_parent(exe_path);
    if (dir != NULL) {
      char *sib = jyt_os_join(dir, "jyt-driver");
      free(dir);
      char *r = jyt_os_resolve_exec_candidate(sib);
      free(sib);
      if (r != NULL) return r;
    }
  }
  static const char *const cands[] = { "libexec/jyt/jyt-driver", "build/jyt-driver" };
  for (size_t i = 0; i < 2U; i++) {
    char *p = jyt_os_join(root, cands[i]);
    char *r = jyt_os_resolve_exec_candidate(p);
    free(p);
    if (r != NULL) return r;
  }
  return NULL;
}

static int jyt_tramp_exec_driver(const char *root, const char *prog, const char *self_path, int argc, char **argv) {
  char *ver_jyt = jyt_os_join(root, "stdlib/Version.jyt");
  char *ver_hey = jyt_os_join(root, "stdlib/Version.hey");
  bool has_ver = (ver_jyt != NULL && jyt_os_is_file(ver_jyt)) || (ver_hey != NULL && jyt_os_is_file(ver_hey));
  free(ver_jyt);
  free(ver_hey);
  if (has_ver) {
    jyt_os_setenv("JYT_ROOT", root);
    char *s = jyt_os_join(root, "stdlib");
    if (s != NULL) { jyt_os_setenv_if_unset("JYT_STDLIB_PATH", s); free(s); }
    char *b = jyt_os_join(root, "build");
    if (b != NULL) { jyt_os_setenv_if_unset("JYT_COMPILER_BUILD_DIR", b); free(b); }
  }
  char *driver = jyt_tramp_find_driver(root, self_path);
  if (driver == NULL) {
    fprintf(stderr, "hey: compiled Hey driver (build/jyt-driver) is missing under %s; run make build/jyt-driver\n", root);
    return 70;
  }
  size_t n = (size_t)(argc > 0 ? argc - 1 : 0) + 5U;
  char **fwd = (char **)calloc(n + 1U, sizeof(char *));
  if (fwd == NULL) { free(driver); return 70; }
  size_t k = 0;
  fwd[k++] = driver;
  fwd[k++] = (char *)"--jyt-driver-prog";
  fwd[k++] = (char *)(prog != NULL ? prog : "hey");
  fwd[k++] = (char *)"--jyt-driver-self";
  fwd[k++] = (char *)(self_path != NULL ? self_path : "");
  for (int i = 1; i < argc; i++) fwd[k++] = argv[i];
  fwd[k] = NULL;
  (void)jyt_os_exec_replace(driver, fwd);
  fprintf(stderr, "hey: could not execute driver %s: %s\n", driver, strerror(errno));
  free(fwd);
  free(driver);
  return 70;
}

int jyt_driver_command_main(int argc, char **argv, const char *root, const char *self_path) {
  if (argc == 2 && argv[1] != NULL &&
      (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0 || strcmp(argv[1], "-v") == 0)) {
    char *v = jyt_driver_read_version(root);
    printf("%s\n", v);
    free(v);
    return 0;
  }
  return jyt_tramp_exec_driver(root, "hey", self_path, argc, argv);
}

static bool jyt_tramp_eq_ci(const char *a, const char *b) {
  while (*a != '\0' && *b != '\0') {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
    if (ca != cb) return false;
    a++; b++;
  }
  return *a == '\0' && *b == '\0';
}

int jyt_driver_multicall_dispatch(int argc, char **argv, bool *handled_out) {
  if (handled_out != NULL) *handled_out = false;
  const char *argv0 = (argc >= 1 && argv[0] != NULL) ? argv[0] : "hey";
  const char *base = jyt_os_basename(argv0);
  char prog[64];
  size_t len = strlen(base);
  if (len >= 4U && jyt_tramp_eq_ci(base + len - 4U, ".exe")) len -= 4U;
  if (len >= sizeof(prog)) len = sizeof(prog) - 1U;
  memcpy(prog, base, len);
  prog[len] = '\0';

  static const char *const names[] = {
    "jyt-compile", "jyt-phase", "jyt-selfc", "jyt-native",
    "jyt-openssl-flags", "jyt-toolchain", "jyt-help", "jyt-command",
    "jayotee-compile", "jayotee-phase", "jayotee-selfc", "jayotee-native",
    "jayotee-openssl-flags", "jayotee-toolchain", "jayotee-help", "jayotee-command"
  };
  bool matched = false;
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (jyt_tramp_eq_ci(prog, names[i])) { matched = true; break; }
  }
  if (!matched) return 0;
  if (handled_out != NULL) *handled_out = true;

  char *exe_path = NULL;
  char *root = jyt_driver_resolve_checkout_root(argv0, &exe_path);
  char *self_path = (argv0[0] != '\0' && jyt_os_is_file(argv0))
      ? jyt_os_abs_path(argv0)
      : jyt_os_strdup(exe_path != NULL ? exe_path : argv0);
  int rc = jyt_tramp_exec_driver(root, prog, self_path, argc, argv);
  free(self_path);
  free(exe_path);
  free(root);
  return rc;
}
