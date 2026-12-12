// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_COMPILER_INPUT_DIRECTORY_H
#define JYT_COMPILER_INPUT_DIRECTORY_H
/* Filesystem membership only. Import syntax and provider resolution remain in
 * the existing loader. The fast reader uses this same content projection. */
#ifndef _WIN32
#include <dirent.h>
#include <unistd.h>
#endif
#if !defined(JYT_DRIVER_WIN32_NOSDK) || !JYT_DRIVER_WIN32_NOSDK
#include <sys/stat.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#endif
#include "jyt_sha256.h"

static int jyt_input_name_compare(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}
static int jyt_input_digest_field(JytSha256State *ctx, const void *bytes, size_t length) {
  unsigned char size[8];
  for (unsigned i = 0; i < 8; i++) size[i] = (unsigned char)((uint64_t)length >> (56 - i * 8));
  jyt_sha256_state_update(ctx, size, sizeof size);
  jyt_sha256_state_update(ctx, bytes, length);
  return 1;
}
static inline int jyt_input_directory_digest(const char *path, char hex[65], char ***names_out, size_t *count_out) {
#ifdef _WIN32
  (void)path; (void)hex; (void)names_out; (void)count_out;
  (void)jyt_input_name_compare; (void)jyt_input_digest_field;
  return 0;
#else
  DIR *dir = opendir(path);
  if (!dir) return 0;
  char **names = NULL; size_t count = 0, capacity = 0;
  int okay = 1; struct dirent *entry;
  for (;;) {
    errno = 0;
    entry = readdir(dir);
    if (!entry) { if (errno) okay = 0; break; }
    if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    if (count == capacity) {
      size_t next = capacity ? capacity * 2 : 16;
      if (next < capacity || next > SIZE_MAX / sizeof *names) { okay = 0; break; }
      char **grown = realloc(names, next * sizeof *names);
      if (!grown) { okay = 0; break; }
      names = grown; capacity = next;
    }
    names[count] = strdup(entry->d_name);
    if (!names[count]) { okay = 0; break; }
    count++;
  }
  if (closedir(dir)) okay = 0;
  if (count > 1) qsort(names, count, sizeof *names, jyt_input_name_compare);
  JytSha256State ctx;
  jyt_sha256_state_init(&ctx);
  okay = okay && jyt_input_digest_field(&ctx, "hey-provider-directory-v1", 25);
  for (size_t i = 0; okay && i < count; i++) {
    size_t size = strlen(path) + strlen(names[i]) + 2;
    char *child = malloc(size);
    if (!child) { okay = 0; break; }
    snprintf(child, size, "%s/%s", path, names[i]);
    struct stat st;
    okay = lstat(child, &st) == 0;
    char kind = !okay ? '?' : S_ISLNK(st.st_mode) ? 'l' : S_ISDIR(st.st_mode) ? 'd' : S_ISREG(st.st_mode) ? 'f' : 'o';
    okay = okay && jyt_input_digest_field(&ctx, names[i], strlen(names[i])) && jyt_input_digest_field(&ctx, &kind, 1);
    if (okay && kind == 'l') {
      size_t length = 128; char *target = NULL;
      for (;;) {
        char *grown = realloc(target, length);
        if (!grown) { okay = 0; break; }
        target = grown; ssize_t got = readlink(child, target, length);
        if (got < 0) { okay = 0; break; }
        if ((size_t)got < length) { okay = jyt_input_digest_field(&ctx, target, (size_t)got); break; }
        if (length > SIZE_MAX / 2) { okay = 0; break; }
        length *= 2;
      }
      free(target);
    }
    free(child);
  }
  unsigned char digest[32];
  jyt_sha256_state_final(&ctx, digest);
  if (okay) jyt_sha256_digest_to_hex(digest, hex);
  if (okay && names_out) { *names_out = names; *count_out = count; }
  else { for (size_t i = 0; i < count; i++) free(names[i]); free(names); }
  return okay;
#endif
}
#endif
