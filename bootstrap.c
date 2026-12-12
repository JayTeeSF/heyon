// SPDX-License-Identifier: MPL-2.0
/* Pure C11 Bootstrap Driver (`[000.88]`)
 * Build & run with ZERO Ruby/Python/Make/shell/xz/tar dependencies:
 *   cc -O2 -std=c11 bootstrap.c -o bootstrap && ./bootstrap
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif

#include "runtime/hey_driver_platform.h"
#include "runtime/hey_sha256.h"
#include "runtime/hey_xz_boot.h"

#if !defined(_WIN32)
#include <sys/resource.h>
#include <sys/time.h>
#include <time.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif
extern char **environ;
#endif

typedef struct {
  char **items;
  size_t count;
  size_t cap;
} BootArgv;

static void boot_argv_init(BootArgv *a) {
  a->items = NULL;
  a->count = 0U;
  a->cap = 0U;
}

static void boot_argv_push(BootArgv *a, const char *s) {
  if (a->count + 2U > a->cap) {
    size_t ncap = a->cap ? a->cap * 2U : 16U;
    char **ni = (char **)realloc(a->items, ncap * sizeof(char *));
    if (!ni) abort();
    a->items = ni;
    a->cap = ncap;
  }
  a->items[a->count++] = hey_os_strdup(s ? s : "");
  a->items[a->count] = NULL;
}

static void boot_argv_free(BootArgv *a) {
  for (size_t i = 0; i < a->count; i++) free(a->items[i]);
  free(a->items);
  a->items = NULL;
  a->count = a->cap = 0U;
}

static void boot_unsetenv_str(const char *name) {
#if defined(_WIN32)
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}

static void boot_raise_stack(void) {
#if !defined(_WIN32)
  struct rlimit rl;
  if (getrlimit(RLIMIT_STACK, &rl) == 0) {
    rlim_t want = (rlim_t)(65520ULL * 1024ULL);
    if (rl.rlim_max != RLIM_INFINITY && want > rl.rlim_max) want = rl.rlim_max;
    if (rl.rlim_cur < want) {
      rl.rlim_cur = want;
      (void)setrlimit(RLIMIT_STACK, &rl);
    }
  }
#endif
}

static char *boot_find_root(const char *argv0) {
  char *self = hey_os_executable_path(argv0);
  char *cur = self ? hey_os_parent(self) : hey_os_getcwd();
  free(self);
  for (int i = 0; i < 4 && cur != NULL; i++) {
    char *m = hey_os_join(cur, "seed/manifest.json");
    char *r = hey_os_join(cur, "runtime/hey_runtime_bundle.c");
    bool ok = m && r && hey_os_is_file(m) && hey_os_is_file(r);
    free(m);
    free(r);
    if (ok) return cur;
    char *p = hey_os_parent(cur);
    if (!p || strcmp(p, cur) == 0) { free(p); break; }
    free(cur);
    cur = p;
  }
  free(cur);
  cur = hey_os_getcwd();
  char *m = cur ? hey_os_join(cur, "seed/manifest.json") : NULL;
  if (m && hey_os_is_file(m)) {
    free(m);
    return cur;
  }
  free(m);
  free(cur);
  return NULL;
}

static bool boot_path_within(const char *p, const char *root) {
  char *abs = hey_os_abs_path(p);
  if (!abs) return false;
  size_t rlen = strlen(root);
  bool ok = (strcmp(abs, root) == 0) ||
            (strncmp(abs, root, rlen) == 0 && (abs[rlen] == '/' || abs[rlen] == '\\'));
  free(abs);
  return ok;
}

static bool boot_setup_checkout_env(const char *root, bool strict_check) {
  const char *allow = getenv("HEY_ALLOW_FOREIGN_ENV");
  if (strict_check && (!allow || strcmp(allow, "1") != 0)) {
    static const char *const sens[] = {
      "HEY_ROOT", "HEY_STDLIB_PATH", "HEY_COMPILER_BUILD_DIR"
    };
    for (size_t i = 0; i < sizeof(sens) / sizeof(sens[0]); i++) {
      const char *v = getenv(sens[i]);
      if (v && v[0] != '\0' && !boot_path_within(v, root)) {
        fprintf(stderr, "bootstrap: foreign %s=%s points outside %s (unset it or set HEY_ALLOW_FOREIGN_ENV=1)\n", sens[i], v, root);
        return false;
      }
    }
  }
#if !defined(_WIN32)
  bool scrub_all = !strict_check;
  for (bool again = true; again;) {
    again = false;
    for (char **ep = environ; ep && *ep; ep++) {
      const char *eq = strchr(*ep, '=');
      if (!eq) continue;
      size_t kl = (size_t)(eq - *ep);
      if ((kl > 4 && strncmp(*ep, "HEY_", 4) == 0) || (kl > 5 && strncmp(*ep, "HTGZ_", 5) == 0)) {
        char key[128];
        if (kl >= sizeof(key)) continue;
        memcpy(key, *ep, kl);
        key[kl] = '\0';
        if (!scrub_all &&
            (strcmp(key, "HEY_BUILD_CACHE") == 0 || strcmp(key, "HEY_BUILD_SCRATCH") == 0 ||
             strcmp(key, "HEY_BUILD_VERIFY_FIXPOINT") == 0 || strcmp(key, "HEY_BUILD_JOBS") == 0 ||
             strcmp(key, "HEY_LLVM_CC") == 0 || strcmp(key, "HEY_OPENSSL_PREFIX") == 0 ||
             strcmp(key, "HEY_ALLOW_FOREIGN_ENV") == 0)) {
          continue;
        }
        boot_unsetenv_str(key);
        again = true;
        break;
      }
    }
  }
#endif
  char *stdlib_dir = hey_os_join(root, "stdlib");
  char *build_dir = hey_os_join(root, "build");
  hey_os_setenv("HEY_ROOT", root);
  hey_os_setenv("HEY_STDLIB_PATH", stdlib_dir);
  hey_os_setenv("HEY_COMPILER_BUILD_DIR", build_dir);
  free(stdlib_dir);
  free(build_dir);

  const char *xdg = getenv("XDG_CACHE_HOME");
  const char *home = getenv("HOME");
  const char *leaf = hey_os_basename(root);
  if (!leaf || !leaf[0]) leaf = "hey";
  char cache_home[4096];
  if (xdg && xdg[0] != '\0') {
    snprintf(cache_home, sizeof(cache_home), "%s/Hey/%s", xdg, leaf);
  } else if (hey_os_host_is_darwin() && home && home[0] != '\0') {
    snprintf(cache_home, sizeof(cache_home), "%s/Library/Caches/Hey/%s", home, leaf);
  } else {
    snprintf(cache_home, sizeof(cache_home), "%s/.cache/hey/%s", (home && home[0]) ? home : "/tmp", leaf);
  }
  hey_os_setenv("HEY_CACHE_HOME", cache_home);
  char sub[4200];
  snprintf(sub, sizeof(sub), "%s/parser", cache_home); hey_os_setenv("HEY_PARSER_CACHE_DIR", sub);
  snprintf(sub, sizeof(sub), "%s/run", cache_home); hey_os_setenv("HEY_RUN_CACHE_DIR", sub);
  snprintf(sub, sizeof(sub), "%s/source-index", cache_home); hey_os_setenv("HEY_SOURCE_INDEX_CACHE_DIR", sub);
  snprintf(sub, sizeof(sub), "%s/runtime-objects", cache_home); hey_os_setenv("HEY_RUNTIME_OBJECT_CACHE_DIR", sub);
  return true;
}

static char *boot_select_cc(void) {
  const char *e = getenv("CLANG");
  if (!e || !e[0]) e = getenv("HEY_LLVM_CC");
  if (!e || !e[0]) e = getenv("CC");
  if (e && e[0]) {
    char *r = hey_os_resolve_exec_candidate(e);
    if (r) return r;
    char *w = hey_os_which(e);
    if (w) return w;
  }
  char *c = hey_os_which("clang");
  if (c) return c;
  return hey_os_which("cc");
}

static void boot_openssl_flags(char **out_inc, char **out_lib) {
  *out_inc = NULL;
  *out_lib = NULL;
  const char *env_p = getenv("HEY_OPENSSL_PREFIX");
  static const char *const cands[] = {
    "/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3", "/opt/local", "/usr"
  };
  for (size_t i = 0; i < 5U; i++) {
    const char *pfx = (i == 0) ? env_p : cands[i - 1];
    if (!pfx || !pfx[0]) continue;
    char hdr[1024], lib[1024];
    snprintf(hdr, sizeof(hdr), "%s/include/openssl/ssl.h", pfx);
    if (hey_os_is_file(hdr)) {
      if (strcmp(pfx, "/usr") != 0) {
        char inc_f[1024];
        snprintf(inc_f, sizeof(inc_f), "-I%s/include", pfx);
        *out_inc = hey_os_strdup(inc_f);
        snprintf(lib, sizeof(lib), "%s/lib", pfx);
        *out_lib = hey_os_strdup(lib);
      }
      return;
    }
  }
}

static bool boot_sha256_file(const char *path, char hex[65]) {
  size_t len = 0;
  char *data = hey_os_read_file(path, &len);
  if (!data) return false;
  hey_sha256_data_hex(data, len, hex);
  free(data);
  return true;
}

static bool boot_write_seed_receipt(
    const char *bin_path, const char *unit_name,
    const char *man_path, const char *manifest_sha,
    const char *sums_path, const char *sums_sha,
    const char *xz_path, const char *unit_c_sha,
    const char *rt_path, const char *rt_obj_sha) {
  char prod_sha[65];
  if (!boot_sha256_file(bin_path, prod_sha)) return false;
  char json[4096];
  int n = snprintf(json, sizeof(json),
    "{\n"
    "  \"schema\": \"hey-native-build-inputs-v1\",\n"
    "  \"execution_kind\": \"self-contained-native\",\n"
    "  \"builder\": \"seed\",\n"
    "  \"name\": \"%s\",\n"
    "  \"product_sha256\": \"%s\",\n"
    "  \"seed_manifest_sha256\": \"%s\",\n"
    "  \"seed_sha256sums_sha256\": \"%s\",\n"
    "  \"unit_sha256\": \"%s\",\n"
    "  \"runtime_object_sha256\": \"%s\",\n"
    "  \"execution_inputs\": {\n"
    "    \"schema\": \"hey-compiler-execution-inputs-v1\",\n"
    "    \"kind\": \"seed-native-build\",\n"
    "    \"complete\": true,\n"
    "    \"construction_complete\": true,\n"
    "    \"inputs\": [\n"
    "      {\"role\": \"seed-manifest\", \"path\": \"%s\", \"sha256\": \"%s\"},\n"
    "      {\"role\": \"seed-sha256sums\", \"path\": \"%s\", \"sha256\": \"%s\"},\n"
    "      {\"role\": \"seed-c-unit\", \"name\": \"%s\", \"path\": \"%s\", \"sha256\": \"%s\"},\n"
    "      {\"role\": \"runtime-object\", \"path\": \"%s\", \"sha256\": \"%s\"}\n"
    "    ]\n"
    "  }\n"
    "}\n",
    unit_name, prod_sha, manifest_sha, sums_sha, unit_c_sha, rt_obj_sha,
    man_path, manifest_sha, sums_path, sums_sha, unit_name, xz_path, unit_c_sha, rt_path, rt_obj_sha);
  if (n <= 0 || (size_t)n >= sizeof(json)) return false;
  char rec_path[4096];
  snprintf(rec_path, sizeof(rec_path), "%s.build-cache.json", bin_path);
  return hey_os_write_file_atomic(rec_path, json, (size_t)n, false);
}

typedef struct {
  char name[128];
  char file[160];
  char file_sha[65];
  char c_path[4096];
  char c_sha[65];
} BootSeedUnit;

static size_t boot_parse_sha256sums(const char *sums_path, BootSeedUnit *units, size_t max_units) {
  size_t len = 0;
  char *txt = hey_os_read_file(sums_path, &len);
  if (!txt) return 0;
  size_t count = 0;
  char *p = txt;
  while (*p && count < max_units) {
    while (*p == '\r' || *p == '\n') p++;
    if (!*p) break;
    char *line = p;
    while (*p && *p != '\r' && *p != '\n') p++;
    if (*p) *p++ = '\0';
    if (strlen(line) < 68 || line[64] != ' ' || line[65] != ' ') continue;
    memcpy(units[count].file_sha, line, 64);
    units[count].file_sha[64] = '\0';
    const char *fn = line + 66;
    snprintf(units[count].file, sizeof(units[count].file), "%s", fn);
    size_t fl = strlen(fn);
    size_t stem = (fl > 9 && strcmp(fn + fl - 9, ".c.tar.xz") == 0) ? (fl - 9) : fl;
    if (stem >= sizeof(units[count].name)) stem = sizeof(units[count].name) - 1;
    memcpy(units[count].name, fn, stem);
    units[count].name[stem] = '\0';
    count++;
  }
  free(txt);
  return count;
}

static void boot_push_link_flags(BootArgv *a, const char *root, const char *ossl_lib) {
  boot_argv_push(a, "-pthread");
  if (hey_os_host_is_darwin()) {
    char oso[4200];
    snprintf(oso, sizeof(oso), "-Wl,-oso_prefix,%s/", root);
    boot_argv_push(a, oso);
    boot_argv_push(a, "-Wl,-stack_size,0x4000000");
    boot_argv_push(a, "-Wl,-dead_strip_dylibs");
    if (ossl_lib) {
      char lf[1024], rf[1024];
      snprintf(lf, sizeof(lf), "-L%s", ossl_lib);
      snprintf(rf, sizeof(rf), "-Wl,-rpath,%s", ossl_lib);
      boot_argv_push(a, lf);
      boot_argv_push(a, rf);
      boot_argv_push(a, "-lssl");
      boot_argv_push(a, "-lcrypto");
    }
    boot_argv_push(a, "-framework");
    boot_argv_push(a, "Network");
    boot_argv_push(a, "-framework");
    boot_argv_push(a, "Security");
    boot_argv_push(a, "-framework");
    boot_argv_push(a, "CoreFoundation");
    boot_argv_push(a, "-lm");
  } else {
    boot_argv_push(a, "-Wl,-z,stack-size=67092480");
    boot_argv_push(a, "-Wl,--as-needed");
    if (ossl_lib) {
      char lf[1024];
      snprintf(lf, sizeof(lf), "-L%s", ossl_lib);
      boot_argv_push(a, lf);
    }
    boot_argv_push(a, "-lssl");
    boot_argv_push(a, "-lcrypto");
    boot_argv_push(a, "-lm");
    boot_argv_push(a, "-ldl");
  }
}

static void boot_resolve_source(const char *root, const char *rel_jyt, const char *rel_hey, char *out, size_t cap) {
  snprintf(out, cap, "%s/%s", root, rel_jyt);
  if (hey_os_is_file(out)) return;
  snprintf(out, cap, "%s/%s", root, rel_hey);
}

static void boot_read_version(const char *root, char out[64]) {
  snprintf(out, 64, "0.0.0");
  char ver_path[4096];
  boot_resolve_source(root, "stdlib/Version.jyt", "stdlib/Version.hey", ver_path, sizeof(ver_path));
  size_t len = 0;
  char *txt = hey_os_read_file(ver_path, &len);
  if (!txt) return;
  const char *fn_pos = strstr(txt, "fn current()");
  const char *scan = fn_pos ? fn_pos : txt;
  const char *ret = strstr(scan, "return '");
  if (ret) {
    ret += 8;
    const char *endq = strchr(ret, '\'');
    if (endq && endq > ret) {
      size_t vlen = (size_t)(endq - ret);
      if (vlen < 64U) {
        memcpy(out, ret, vlen);
        out[vlen] = '\0';
      }
    }
  }
  free(txt);
}

static bool boot_has_runtime_source_ext(const char *name) {
  if (!name || name[0] == '.') return false;
  const char *dot = strrchr(name, '.');
  if (!dot) return false;
  return strcmp(dot, ".c") == 0 || strcmp(dot, ".h") == 0 || strcmp(dot, ".inc") == 0;
}

static bool boot_runtime_tree_newer_than(const char *root, const char *target_path) {
  char ver_path[4096], rt_dir[4096];
  boot_resolve_source(root, "stdlib/Version.jyt", "stdlib/Version.hey", ver_path, sizeof(ver_path));
  if (hey_os_is_newer(ver_path, target_path)) return true;
  snprintf(rt_dir, sizeof(rt_dir), "%s/runtime", root);
#if defined(_WIN32)
  char pat[4112];
  snprintf(pat, sizeof(pat), "%s/*", rt_dir);
  HEY_WCHAR *wpat = hey_os_utf8_to_wide(pat);
  if (!wpat) return true;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(wpat, &fd);
  free(wpat);
  if (h == INVALID_HANDLE_VALUE) return true;
  bool newer = false;
  do {
    char *name = hey_os_wide_to_utf8(fd.cFileName);
    if (name && boot_has_runtime_source_ext(name)) {
      char fp[4200];
      snprintf(fp, sizeof(fp), "%s/%s", rt_dir, name);
      if (hey_os_is_newer(fp, target_path)) newer = true;
    }
    free(name);
  } while (!newer && FindNextFileW(h, &fd));
  FindClose(h);
  return newer;
#else
  DIR *d = opendir(rt_dir);
  if (!d) return true;
  bool newer = false;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (!boot_has_runtime_source_ext(ent->d_name)) continue;
    char fp[4200];
    snprintf(fp, sizeof(fp), "%s/%s", rt_dir, ent->d_name);
    if (hey_os_is_newer(fp, target_path)) {
      newer = true;
      break;
    }
  }
  closedir(d);
  return newer;
#endif
}

static bool boot_compile_runtime_obj(const char *cc, const char *root, const char *ossl_inc, const char *out_obj, bool test_hooks) {
  BootArgv a;
  boot_argv_init(&a);
  char rt_src[4096], inc_rt[4096], pmap[4200], ver[64], ver_def[96];
  boot_read_version(root, ver);
  snprintf(ver_def, sizeof(ver_def), "-DHEY_VERSION=\"%s\"", ver);
  snprintf(rt_src, sizeof(rt_src), "%s/runtime/hey_runtime_bundle.c", root);
  snprintf(inc_rt, sizeof(inc_rt), "-I%s/runtime", root);
  snprintf(pmap, sizeof(pmap), "-ffile-prefix-map=%s=.", root);
  boot_argv_push(&a, cc);
  boot_argv_push(&a, "-std=c11");
  boot_argv_push(&a, "-O2");
  boot_argv_push(&a, "-fno-omit-frame-pointer");
  boot_argv_push(&a, "-ffunction-sections");
  boot_argv_push(&a, "-fdata-sections");
  boot_argv_push(&a, "-pthread");
  boot_argv_push(&a, pmap);
  boot_argv_push(&a, ver_def);
  if (test_hooks) boot_argv_push(&a, "-DHEY_RUNTIME_TEST_HOOKS=1");
  boot_argv_push(&a, inc_rt);
  if (ossl_inc) boot_argv_push(&a, ossl_inc);
  boot_argv_push(&a, "-c");
  boot_argv_push(&a, rt_src);
  boot_argv_push(&a, "-o");
  boot_argv_push(&a, out_obj);
  int rc = 1;
  bool ok = hey_os_run_process(cc, a.items, NULL, NULL, false, &rc) && rc == 0;
  boot_argv_free(&a);
  return ok;
}

static int boot_cmd_from_seed(const char *root, int argc, char **argv) {
  const char *only_unit = NULL;
  int idx = 2;
  if (idx + 1 < argc && strcmp(argv[idx], "--unit") == 0) {
    only_unit = argv[idx + 1];
    idx += 2;
  }
  if (idx + 1 >= argc) {
    fprintf(stderr, "usage: bootstrap --from-seed [--unit <name>] <seed dir> <output binary> [extra.c|.o ...]\n");
    return 2;
  }
  const char *seed_dir = argv[idx++];
  const char *out_bin = argv[idx++];
  char sums_path[4096], man_path[4096], sums_sha[65], man_sha[65];
  snprintf(sums_path, sizeof(sums_path), "%s/SHA256SUMS", seed_dir);
  snprintf(man_path, sizeof(man_path), "%s/manifest.json", seed_dir);
  if (!boot_sha256_file(sums_path, sums_sha) || !boot_sha256_file(man_path, man_sha)) {
    fprintf(stderr, "bootstrap --from-seed: missing SHA256SUMS or manifest.json in %s\n", seed_dir);
    return 1;
  }
  BootSeedUnit units[16];
  size_t n_units = boot_parse_sha256sums(sums_path, units, 16);
  if (n_units == 0) {
    fprintf(stderr, "bootstrap --from-seed: empty SHA256SUMS in %s\n", seed_dir);
    return 1;
  }
  char *tmp_base = hey_os_select_writable_tmpdir(root);
  char *work = hey_os_mkdtemp(tmp_base, "hey-from-seed");
  free(tmp_base);
  if (!work) return 1;

  char *cc = boot_select_cc();
  char *ossl_inc = NULL, *ossl_lib = NULL;
  boot_openssl_flags(&ossl_inc, &ossl_lib);
  char rt_obj[4096], rt_sha[65];
  snprintf(rt_obj, sizeof(rt_obj), "%s/hey_runtime.o", work);
  int rc = 1;
  if (!cc || !boot_compile_runtime_obj(cc, root, ossl_inc, rt_obj, false) || !boot_sha256_file(rt_obj, rt_sha)) {
    fprintf(stderr, "bootstrap --from-seed: failed compiling runtime object\n");
    goto done;
  }

  BootArgv link_a;
  boot_argv_init(&link_a);
  char inc_rt[4096];
  snprintf(inc_rt, sizeof(inc_rt), "-I%s/runtime", root);
  boot_argv_push(&link_a, cc);
  boot_argv_push(&link_a, "-std=c11");
  boot_argv_push(&link_a, "-O2");
  boot_argv_push(&link_a, "-fomit-frame-pointer");
  boot_argv_push(&link_a, "-fno-stack-protector");
  boot_argv_push(&link_a, inc_rt);
  if (ossl_inc) boot_argv_push(&link_a, ossl_inc);

  size_t matched = 0;
  const BootSeedUnit *single = NULL;
  for (size_t i = 0; i < n_units; i++) {
    if (only_unit && strcmp(units[i].name, only_unit) != 0) continue;
    char xz_p[4096], err[192], got_xz_sha[65];
    snprintf(xz_p, sizeof(xz_p), "%s/%s", seed_dir, units[i].file);
    snprintf(units[i].c_path, sizeof(units[i].c_path), "%s/%s.c", work, units[i].name);
    if (!hey_xz_untar_to_file(xz_p, units[i].c_path, got_xz_sha, units[i].c_sha, NULL, err, sizeof(err))) {
      fprintf(stderr, "bootstrap --from-seed: %s: %s\n", units[i].file, err);
      boot_argv_free(&link_a);
      goto done;
    }
    if (strcmp(got_xz_sha, units[i].file_sha) != 0) {
      fprintf(stderr, "bootstrap --from-seed: SHA256 mismatch for %s\n", units[i].file);
      boot_argv_free(&link_a);
      goto done;
    }
    boot_argv_push(&link_a, units[i].c_path);
    single = &units[i];
    matched++;
  }
  if (matched == 0) {
    fprintf(stderr, "bootstrap --from-seed: unit not in seed: %s\n", only_unit ? only_unit : "(none)");
    boot_argv_free(&link_a);
    goto done;
  }
  boot_argv_push(&link_a, rt_obj);
  for (int e = idx; e < argc; e++) boot_argv_push(&link_a, argv[e]);
  boot_push_link_flags(&link_a, root, ossl_lib);
  char *out_parent = hey_os_parent(out_bin);
  if (out_parent) { hey_os_mkdir_p(out_parent); free(out_parent); }
  boot_argv_push(&link_a, "-o");
  boot_argv_push(&link_a, out_bin);

  int lrc = 1;
  bool lok = hey_os_run_process(cc, link_a.items, NULL, NULL, false, &lrc) && lrc == 0;
  boot_argv_free(&link_a);
  if (!lok) goto done;
  if (matched == 1 && single) {
    char single_xz[4096];
    snprintf(single_xz, sizeof(single_xz), "%s/%s", seed_dir, single->file);
    if (!boot_write_seed_receipt(out_bin, single->name, man_path, man_sha, sums_path, sums_sha, single_xz, single->c_sha, rt_obj, rt_sha)) goto done;
  }
  rc = 0;

done:
  hey_os_rm_rf(work);
  free(work);
  free(cc);
  free(ossl_inc);
  free(ossl_lib);
  return rc;
}

#if !defined(_WIN32)
static void boot_iso8601_now(char buf[40]) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  struct tm g;
  gmtime_r(&ts.tv_sec, &g);
  snprintf(buf, 40, "%04d-%02d-%02dT%02d:%02d:%02d.%06ldZ",
           g.tm_year + 1900, g.tm_mon + 1, g.tm_mday,
           g.tm_hour, g.tm_min, g.tm_sec, ts.tv_nsec / 1000L);
}

static int boot_cmd_rusage(const char *root, int argc, char **argv) {
  const char *out_f = NULL, *err_f = NULL, *rec_f = NULL;
  const char *unit = "unit", *phase = "phase", *src = "", *src_sha = "", *pipe_p = "", *pipe_sha = "";
  bool print_rss = false, clean_env = false;
  int i = 2;
  for (; i < argc && strcmp(argv[i], "--") != 0; i++) {
    if (strcmp(argv[i], "--stdout") == 0 && i + 1 < argc) out_f = argv[++i];
    else if (strcmp(argv[i], "--stderr") == 0 && i + 1 < argc) err_f = argv[++i];
    else if (strcmp(argv[i], "--receipt") == 0 && i + 1 < argc) rec_f = argv[++i];
    else if (strcmp(argv[i], "--unit") == 0 && i + 1 < argc) unit = argv[++i];
    else if (strcmp(argv[i], "--phase") == 0 && i + 1 < argc) phase = argv[++i];
    else if (strcmp(argv[i], "--source") == 0 && i + 1 < argc) src = argv[++i];
    else if (strcmp(argv[i], "--source-sha") == 0 && i + 1 < argc) src_sha = argv[++i];
    else if (strcmp(argv[i], "--pipeline") == 0 && i + 1 < argc) pipe_p = argv[++i];
    else if (strcmp(argv[i], "--pipeline-sha") == 0 && i + 1 < argc) pipe_sha = argv[++i];
    else if (strcmp(argv[i], "--print-rss") == 0) print_rss = true;
    else if (strcmp(argv[i], "--clean-seed-env") == 0) clean_env = true;
  }
  if (i >= argc || i + 1 >= argc) {
    fprintf(stderr, "usage: bootstrap --rusage [options] -- <cmd> [args...]\n");
    return 2;
  }
  char **cmd_argv = &argv[i + 1];
  if (clean_env) (void)boot_setup_checkout_env(root, false);

  char started_iso[40], finished_iso[40];
  boot_iso8601_now(started_iso);
  if (rec_f) {
    char rj[2048];
    int rn = snprintf(rj, sizeof(rj),
      "{\"schema\":\"hey-bootstrap-phase-v1\",\"unit\":\"%s\",\"phase\":\"%s\","
      "\"source\":\"%s\",\"source_sha256\":\"%s\",\"pipeline\":\"%s\",\"pipeline_sha256\":\"%s\","
      "\"started_at\":\"%s\",\"state\":\"running\"}\n",
      unit, phase, src, src_sha, pipe_p, pipe_sha, started_iso);
    if (rn > 0 && (size_t)rn < sizeof(rj)) hey_os_write_file_atomic(rec_f, rj, (size_t)rn, false);
  }

  int fd_out = -1, fd_err = -1;
  if (out_f) fd_out = open(out_f, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (err_f) fd_err = open(err_f, O_WRONLY | O_CREAT | O_TRUNC, 0600);

  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  pid_t pid = fork();
  if (pid < 0) return 70;
  if (pid == 0) {
    boot_raise_stack();
    if (fd_out >= 0) { dup2(fd_out, STDOUT_FILENO); close(fd_out); }
    if (fd_err >= 0) { dup2(fd_err, STDERR_FILENO); close(fd_err); }
    execvp(cmd_argv[0], cmd_argv);
    _exit(127);
  }
  if (fd_out >= 0) close(fd_out);

  uint64_t phys_fp = 0, instr = 0, cycles = 0;
  bool have_hw = false;
#if defined(__APPLE__)
  siginfo_t sinfo;
  memset(&sinfo, 0, sizeof(sinfo));
  if (waitid(P_PID, (id_t)pid, &sinfo, WEXITED | WNOWAIT) == 0) {
    struct rusage_info_v4 ri;
    memset(&ri, 0, sizeof(ri));
    if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0) {
      phys_fp = ri.ri_phys_footprint;
      instr = ri.ri_instructions;
      cycles = ri.ri_cycles;
      have_hw = true;
    }
  }
#endif
  int status = 0;
  struct rusage ru;
  memset(&ru, 0, sizeof(ru));
  (void)wait4(pid, &status, 0, &ru);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  boot_iso8601_now(finished_iso);

  double elapsed = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
  if (elapsed <= 0.0) elapsed = 1e-6;
  double user_s = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec * 1e-6;
  double sys_s = (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec * 1e-6;
#if defined(__APPLE__)
  uint64_t rss_bytes = (uint64_t)ru.ru_maxrss;
#else
  uint64_t rss_bytes = (uint64_t)ru.ru_maxrss * 1024ULL;
#endif
  if (rss_bytes == 0ULL) rss_bytes = 4096ULL;

  int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? (128 + WTERMSIG(status)) : 70);
  int term_sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;

  if (fd_err >= 0) {
    char summary[512];
#if defined(__APPLE__)
    int slen = snprintf(summary, sizeof(summary),
      "%12.2f real %12.2f user %12.2f sys\n"
      "%20llu  maximum resident set size\n"
      "%20llu  peak memory footprint\n"
      "%20llu  instructions retired\n"
      "%20llu  cycles elapsed\n",
      elapsed, user_s, sys_s,
      (unsigned long long)rss_bytes, (unsigned long long)(phys_fp ? phys_fp : rss_bytes),
      (unsigned long long)instr, (unsigned long long)cycles);
#else
    int slen = snprintf(summary, sizeof(summary),
      "\tUser time (seconds): %.2f\n"
      "\tSystem time (seconds): %.2f\n"
      "\tMaximum resident set size (kbytes): %llu\n",
      user_s, sys_s, (unsigned long long)(rss_bytes / 1024ULL));
#endif
    if (slen > 0) (void)write(fd_err, summary, (size_t)slen);
    close(fd_err);
  }

  if (rec_f) {
    char rj[4096];
    char sig_buf[32], hw_buf[256];
    if (term_sig != 0) snprintf(sig_buf, sizeof(sig_buf), "%d", term_sig);
    else snprintf(sig_buf, sizeof(sig_buf), "null");
    if (have_hw) {
      snprintf(hw_buf, sizeof(hw_buf),
               "\"peak_footprint_bytes\": %llu,\n  \"instructions\": %llu,\n  \"cycles\": %llu",
               (unsigned long long)phys_fp, (unsigned long long)instr, (unsigned long long)cycles);
    } else {
      snprintf(hw_buf, sizeof(hw_buf),
               "\"peak_footprint_bytes\": null,\n  \"instructions\": null,\n  \"cycles\": null");
    }
    int rn = snprintf(rj, sizeof(rj),
      "{\n"
      "  \"schema\": \"hey-bootstrap-phase-v1\",\n"
      "  \"unit\": \"%s\",\n"
      "  \"phase\": \"%s\",\n"
      "  \"pid\": %d,\n"
      "  \"source\": \"%s\",\n"
      "  \"source_sha256\": \"%s\",\n"
      "  \"pipeline\": \"%s\",\n"
      "  \"pipeline_sha256\": \"%s\",\n"
      "  \"started_at\": \"%s\",\n"
      "  \"finished_at\": \"%s\",\n"
      "  \"elapsed_seconds\": %.6f,\n"
      "  \"user_seconds\": %.6f,\n"
      "  \"system_seconds\": %.6f,\n"
      "  \"max_rss_bytes\": %llu,\n"
      "  \"state\": \"%s\",\n"
      "  \"exit\": %d,\n"
      "  \"command_signal\": %s,\n"
      "  %s\n"
      "}\n",
      unit, phase, (int)pid, src, src_sha, pipe_p, pipe_sha,
      started_iso, finished_iso, elapsed, user_s, sys_s,
      (unsigned long long)rss_bytes, (exit_code == 0 && term_sig == 0) ? "passed" : "failed",
      exit_code, sig_buf, hw_buf);
    if (rn > 0 && (size_t)rn < sizeof(rj)) hey_os_write_file_atomic(rec_f, rj, (size_t)rn, false);
  }
  if (print_rss && exit_code == 0 && term_sig == 0) {
    printf("%llu\n", (unsigned long long)rss_bytes);
  }
  return exit_code;
}
#endif

static bool boot_compile_driver_binary(const char *cc, const char *root, const char *out_bin) {
  BootArgv a;
  boot_argv_init(&a);
  char rf[4096], cd[4096], inc_rt[4096], pmap[4200], ver[64], ver_def[96], tmp_bin[4160];
  boot_read_version(root, ver);
  snprintf(ver_def, sizeof(ver_def), "-DHEY_VERSION=\"%s\"", ver);
  snprintf(rf, sizeof(rf), "%s/runtime/hey_run_fast.c", root);
  snprintf(cd, sizeof(cd), "%s/runtime/hey_cli_driver.c", root);
  snprintf(inc_rt, sizeof(inc_rt), "-I%s/runtime", root);
  snprintf(pmap, sizeof(pmap), "-ffile-prefix-map=%s=.", root);
  snprintf(tmp_bin, sizeof(tmp_bin), "%s.tmp.%ld", out_bin, hey_os_pid());
  boot_argv_push(&a, cc);
  boot_argv_push(&a, "-std=c11");
  boot_argv_push(&a, "-O2");
  boot_argv_push(&a, "-pthread");
  boot_argv_push(&a, pmap);
  boot_argv_push(&a, ver_def);
  boot_argv_push(&a, "-DHEY_RUNTIME_TEST_HOOKS=1");
  boot_argv_push(&a, inc_rt);
  if (hey_os_host_is_darwin()) {
    char oso[4200];
    snprintf(oso, sizeof(oso), "-Wl,-oso_prefix,%s/", root);
    boot_argv_push(&a, oso);
    boot_argv_push(&a, "-Wl,-dead_strip");
  }
  boot_argv_push(&a, rf);
  boot_argv_push(&a, cd);
  boot_argv_push(&a, "-o");
  boot_argv_push(&a, tmp_bin);
  int rc = 1;
  bool ok = hey_os_run_process(cc, a.items, NULL, NULL, false, &rc) && rc == 0;
  boot_argv_free(&a);
  if (!ok) {
    remove(tmp_bin);
    return false;
  }
  hey_os_chmod_exec(tmp_bin);
  if (!hey_os_rename_atomic(tmp_bin, out_bin)) {
    remove(tmp_bin);
    return false;
  }
  return true;
}

static int boot_find_subcmd_index(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (!a) continue;
    if ((strcmp(a, "--jobs") == 0 || strcmp(a, "-j") == 0) && i + 1 < argc) {
      i++;
      continue;
    }
    if (strncmp(a, "--jobs=", 7) == 0 || (strncmp(a, "-j", 2) == 0 && a[2] != '\0')) {
      continue;
    }
    return i;
  }
  return -1;
}

static bool boot_compile_hey_with_seed(
    const char *cc, const char *root, const char *pipe_seed,
    const char *rt_obj, const char *ossl_lib,
    const char *hey_src, const char *out_bin) {
  char ll_tmp[4160], bin_tmp[4160];
  snprintf(ll_tmp, sizeof(ll_tmp), "%s.boot.%ld.ll", out_bin, hey_os_pid());
  snprintf(bin_tmp, sizeof(bin_tmp), "%s.boot.%ld", out_bin, hey_os_pid());
  char *p_argv[] = { (char *)pipe_seed, (char *)"compile-llvm", (char *)hey_src, ll_tmp, NULL };
  int prc = 1;
  if (!hey_os_run_process(pipe_seed, p_argv, NULL, NULL, false, &prc) || prc != 0 || !hey_os_is_file(ll_tmp)) {
    remove(ll_tmp);
    return false;
  }
  BootArgv ca;
  boot_argv_init(&ca);
  boot_argv_push(&ca, cc);
  boot_argv_push(&ca, "-O2");
  boot_argv_push(&ca, "-Wno-override-module");
  boot_argv_push(&ca, "-x");
  boot_argv_push(&ca, "ir");
  boot_argv_push(&ca, ll_tmp);
  boot_argv_push(&ca, "-x");
  boot_argv_push(&ca, "none");
  boot_argv_push(&ca, rt_obj);
  boot_push_link_flags(&ca, root, ossl_lib);
  boot_argv_push(&ca, "-o");
  boot_argv_push(&ca, bin_tmp);
  int crc = 1;
  bool ok = hey_os_run_process(cc, ca.items, NULL, NULL, false, &crc) && crc == 0;
  boot_argv_free(&ca);
  remove(ll_tmp);
  if (!ok) { remove(bin_tmp); return false; }
  hey_os_chmod_exec(bin_tmp);
  if (!hey_os_rename_atomic(bin_tmp, out_bin)) { remove(bin_tmp); return false; }
  return true;
}

int main(int argc, char **argv) {
  boot_raise_stack();
  char *root = boot_find_root(argc > 0 ? argv[0] : NULL);
  if (!root) {
    fprintf(stderr, "bootstrap: could not locate Hey checkout root (seed/manifest.json)\n");
    return 1;
  }

  if (argc >= 2 && strcmp(argv[1], "--from-seed") == 0) {
    int rc = boot_cmd_from_seed(root, argc, argv);
    free(root);
    return rc;
  }
#if !defined(_WIN32)
  if (argc >= 2 && strcmp(argv[1], "--rusage") == 0) {
    int rc = boot_cmd_rusage(root, argc, argv);
    free(root);
    return rc;
  }
  if (argc >= 3 && strcmp(argv[1], "--clean-env-exec") == 0 && strcmp(argv[2], "--") == 0 && argc >= 4) {
    (void)boot_setup_checkout_env(root, false);
    execvp(argv[3], &argv[3]);
    perror("execvp");
    return 127;
  }
#endif

  int sub_idx = boot_find_subcmd_index(argc, argv);
  const char *sub_cmd = (sub_idx > 0) ? argv[sub_idx] : "all";
  bool seed_only = (strcmp(sub_cmd, "--seed-only") == 0);
  bool is_rebuild = (strcmp(sub_cmd, "rebuild") == 0);
  if (strcmp(sub_cmd, "clean") == 0 || strcmp(sub_cmd, "distclean") == 0) {
    char bdir[4096];
    snprintf(bdir, sizeof(bdir), "%s/build", root);
    hey_os_rm_rf(bdir);
    if (strcmp(sub_cmd, "distclean") == 0) {
      snprintf(bdir, sizeof(bdir), "%s/release", root); hey_os_rm_rf(bdir);
      snprintf(bdir, sizeof(bdir), "%s/dist", root); hey_os_rm_rf(bdir);
      snprintf(bdir, sizeof(bdir), "%s/.hey", root); hey_os_rm_rf(bdir);
    }
    free(root);
    return 0;
  }
  if (is_rebuild) {
    char bdir[4096];
    snprintf(bdir, sizeof(bdir), "%s/build", root);
    fprintf(stderr, "[bootstrap] cleaning build/\n");
    hey_os_rm_rf(bdir);
  }

  if (!boot_setup_checkout_env(root, true)) {
    free(root);
    return 1;
  }
  hey_os_setenv("ZERO_AR_DATE", "1");

  char seed_work[4096], sums_path[4096], man_path[4096], sums_sha[65], man_sha[65];
  snprintf(seed_work, sizeof(seed_work), "%s/build/seed", root);
  snprintf(sums_path, sizeof(sums_path), "%s/seed/SHA256SUMS", root);
  snprintf(man_path, sizeof(man_path), "%s/seed/manifest.json", root);
  hey_os_mkdir_p(seed_work);
  if (!boot_sha256_file(sums_path, sums_sha) || !boot_sha256_file(man_path, man_sha)) {
    fprintf(stderr, "bootstrap: missing seed/SHA256SUMS or seed/manifest.json\n");
    free(root);
    return 1;
  }

  BootSeedUnit units[8];
  size_t n_units = boot_parse_sha256sums(sums_path, units, 8);
  if (n_units < 2) {
    fprintf(stderr, "bootstrap: expected hey_selfc_pipeline and hey_resolve in seed/SHA256SUMS\n");
    free(root);
    return 1;
  }

  char *cc = boot_select_cc();
  if (!cc) {
    fprintf(stderr, "bootstrap: no C11 compiler (clang/cc) found in PATH\n");
    free(root);
    return 1;
  }
  char *ossl_inc = NULL, *ossl_lib = NULL;
  boot_openssl_flags(&ossl_inc, &ossl_lib);

  char rt_obj[4096], rt_sha[65], hey_compile_bin[4096];
  snprintf(rt_obj, sizeof(rt_obj), "%s/build/hey_runtime.o", root);
  snprintf(hey_compile_bin, sizeof(hey_compile_bin), "%s/build/hey-compile", root);

  if (!hey_os_is_file(rt_obj) || boot_runtime_tree_newer_than(root, rt_obj) || !boot_sha256_file(rt_obj, rt_sha)) {
    fprintf(stderr, "[bootstrap] compiling runtime/hey_runtime_bundle.c -> build/hey_runtime.o\n");
    if (!boot_compile_runtime_obj(cc, root, ossl_inc, rt_obj, true) || !boot_sha256_file(rt_obj, rt_sha)) {
      fprintf(stderr, "bootstrap: failed compiling runtime/hey_runtime_bundle.c\n");
      return 1;
    }
  }
  if (!hey_os_is_executable(hey_compile_bin) || boot_runtime_tree_newer_than(root, hey_compile_bin)) {
    fprintf(stderr, "[bootstrap] compiling native C driver -> build/hey-compile\n");
    if (!boot_compile_driver_binary(cc, root, hey_compile_bin)) {
      fprintf(stderr, "bootstrap: failed compiling build/hey-compile\n");
      return 1;
    }
  }

  char out_bins[8][4096];
  bool need_build[8] = {false};
#if !defined(_WIN32)
  pid_t pids[8];
#endif
  for (size_t i = 0; i < n_units; i++) {
    const char *bin_leaf = (strcmp(units[i].name, "hey_selfc_pipeline") == 0) ? "hey-selfc-pipeline-seed"
                         : (strcmp(units[i].name, "hey_resolve") == 0) ? "hey-resolve-seed" : units[i].name;
    snprintf(out_bins[i], sizeof(out_bins[i]), "%s/build/%s", root, bin_leaf);
    char rec_p[4200];
    snprintf(rec_p, sizeof(rec_p), "%s.build-cache.json", out_bins[i]);
    if (hey_os_is_executable(out_bins[i]) && hey_os_is_file(rec_p)) {
      size_t rl = 0;
      char *rt = hey_os_read_file(rec_p, &rl);
      bool hit = rt && strstr(rt, sums_sha) != NULL && strstr(rt, rt_sha) != NULL;
      free(rt);
      if (hit) continue;
    }

    char xz_p[4096], err[192], got_xz_sha[65];
    snprintf(xz_p, sizeof(xz_p), "%s/seed/%s", root, units[i].file);
    snprintf(units[i].c_path, sizeof(units[i].c_path), "%s/%s.c", seed_work, units[i].name);
    fprintf(stderr, "[bootstrap] decompressing seed/%s -> build/seed/%s.c\n", units[i].file, units[i].name);
    if (!hey_xz_untar_to_file(xz_p, units[i].c_path, got_xz_sha, units[i].c_sha, NULL, err, sizeof(err))) {
      fprintf(stderr, "bootstrap: failed decompressing %s: %s\n", xz_p, err);
      return 1;
    }
    if (strcmp(got_xz_sha, units[i].file_sha) != 0) {
      fprintf(stderr, "bootstrap: seed/SHA256SUMS mismatch for %s\n", units[i].file);
      return 1;
    }

    BootArgv ca;
    boot_argv_init(&ca);
    char inc_rt[4096], pmap[4200];
    snprintf(inc_rt, sizeof(inc_rt), "-I%s/runtime", root);
    snprintf(pmap, sizeof(pmap), "-ffile-prefix-map=%s=.", root);
    boot_argv_push(&ca, cc);
    boot_argv_push(&ca, "-std=c11");
    boot_argv_push(&ca, "-O2");
    boot_argv_push(&ca, "-fomit-frame-pointer");
    boot_argv_push(&ca, "-fno-stack-protector");
    boot_argv_push(&ca, pmap);
    boot_argv_push(&ca, inc_rt);
    if (ossl_inc) boot_argv_push(&ca, ossl_inc);
    boot_argv_push(&ca, units[i].c_path);
    boot_argv_push(&ca, rt_obj);
    boot_push_link_flags(&ca, root, ossl_lib);
    boot_argv_push(&ca, "-o");
    boot_argv_push(&ca, out_bins[i]);
    fprintf(stderr, "[bootstrap] compiling build/seed/%s.c -> build/%s\n", units[i].name, bin_leaf);
#if !defined(_WIN32)
    pids[i] = fork();
    if (pids[i] < 0) return 1;
    if (pids[i] == 0) {
      execvp(cc, ca.items);
      _exit(127);
    }
    need_build[i] = true;
#else
    int crc = 1;
    if (!hey_os_run_process(cc, ca.items, NULL, NULL, false, &crc) || crc != 0) return 1;
    need_build[i] = true;
#endif
    boot_argv_free(&ca);
  }

  for (size_t i = 0; i < n_units; i++) {
    if (!need_build[i]) continue;
#if !defined(_WIN32)
    int st = 0;
    if (waitpid(pids[i], &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
      fprintf(stderr, "bootstrap: seed compilation failed for %s\n", units[i].name);
      return 1;
    }
#endif
    char unit_xz[4096];
    snprintf(unit_xz, sizeof(unit_xz), "%s/seed/%s", root, units[i].file);
    if (!boot_write_seed_receipt(out_bins[i], units[i].name, man_path, man_sha, sums_path, sums_sha, unit_xz, units[i].c_sha, rt_obj, rt_sha)) {
      fprintf(stderr, "bootstrap: failed writing constructor receipt for %s\n", out_bins[i]);
      return 1;
    }
    remove(units[i].c_path);
  }

  char drv_hey_src[4096], drv_hey_bin[4096], drv_cli[4096], drv_pipe[4096], drv_rt[4096], drv_tgt[4096];
  char boot_hey_src[4096], boot_hey_bin[4096], pipe_seed[4096], s2[4096], s3[4096];
  boot_resolve_source(root, "tools/jyt_driver.jyt", "tools/jyt_driver.jyt", drv_hey_src, sizeof(drv_hey_src));
  snprintf(drv_hey_bin, sizeof(drv_hey_bin), "%s/build/hey-driver", root);
  boot_resolve_source(root, "tools/jyt_driver_cli.jyt", "tools/jyt_driver_cli.jyt", drv_cli, sizeof(drv_cli));
  boot_resolve_source(root, "tools/jyt_driver_pipeline.jyt", "tools/jyt_driver_pipeline.jyt", drv_pipe, sizeof(drv_pipe));
  boot_resolve_source(root, "tools/jyt_driver_runtime_cache.jyt", "tools/jyt_driver_runtime_cache.jyt", drv_rt, sizeof(drv_rt));
  boot_resolve_source(root, "tools/jyt_driver_targets.jyt", "tools/jyt_driver_targets.jyt", drv_tgt, sizeof(drv_tgt));
  boot_resolve_source(root, "tools/jyt_bootstrap.jyt", "tools/jyt_bootstrap.jyt", boot_hey_src, sizeof(boot_hey_src));
  snprintf(boot_hey_bin, sizeof(boot_hey_bin), "%s/build/hey-bootstrap", root);
  snprintf(pipe_seed, sizeof(pipe_seed), "%s/build/hey-selfc-pipeline-seed", root);
  boot_resolve_source(root, "tools/jyt_bootstrap_seed.jyt", "tools/jyt_bootstrap_seed.jyt", s2, sizeof(s2));
  boot_resolve_source(root, "tools/jyt_bootstrap_cache.jyt", "tools/jyt_bootstrap_cache.jyt", s3, sizeof(s3));

  bool drv_stale = !hey_os_is_executable(drv_hey_bin) ||
                   hey_os_is_newer(drv_hey_src, drv_hey_bin) ||
                   hey_os_is_newer(drv_cli, drv_hey_bin) ||
                   hey_os_is_newer(drv_pipe, drv_hey_bin) ||
                   hey_os_is_newer(drv_rt, drv_hey_bin) ||
                   hey_os_is_newer(drv_tgt, drv_hey_bin) ||
                   hey_os_is_newer(pipe_seed, drv_hey_bin);
  if (drv_stale) {
    fprintf(stderr, "[bootstrap] compiling tools/jyt_driver.jyt -> build/hey-driver\n");
    if (!boot_compile_hey_with_seed(cc, root, pipe_seed, rt_obj, ossl_lib, drv_hey_src, drv_hey_bin)) {
      fprintf(stderr, "bootstrap: failed compiling tools/jyt_driver.jyt\n");
      return 1;
    }
  }

  bool boot_stale = !hey_os_is_executable(boot_hey_bin) ||
                    hey_os_is_newer(boot_hey_src, boot_hey_bin) ||
                    hey_os_is_newer(s2, boot_hey_bin) ||
                    hey_os_is_newer(s3, boot_hey_bin) ||
                    hey_os_is_newer(pipe_seed, boot_hey_bin);
  if (boot_stale) {
    fprintf(stderr, "[bootstrap] compiling tools/jyt_bootstrap.jyt -> build/hey-bootstrap\n");
    if (!boot_compile_hey_with_seed(cc, root, pipe_seed, rt_obj, ossl_lib, boot_hey_src, boot_hey_bin)) {
      fprintf(stderr, "bootstrap: failed compiling tools/jyt_bootstrap.jyt\n");
      return 1;
    }
  }

  free(cc);
  free(ossl_inc);
  free(ossl_lib);
  if (seed_only) {
    free(root);
    return 0;
  }

  BootArgv fwd;
  boot_argv_init(&fwd);
  boot_argv_push(&fwd, boot_hey_bin);
  for (int a = 1; a < argc; a++) {
    boot_argv_push(&fwd, (is_rebuild && a == sub_idx) ? "all" : argv[a]);
  }
  (void)hey_os_exec_replace(boot_hey_bin, fwd.items);
  fprintf(stderr, "bootstrap: failed to exec %s\n", boot_hey_bin);
  return 70;
}
