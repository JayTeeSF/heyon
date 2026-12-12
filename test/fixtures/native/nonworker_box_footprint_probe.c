#include "jyt_runtime.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>

extern JytValue *jyt_llvm_int_value(long value);
extern void jyt_llvm_release_value_ptr(JytValue *value);

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  errno = 0;
  char *end = NULL;
  unsigned long n = strtoul(argv[1], &end, 10);
  if (errno || !end || *end || n < 1000 || n > 2000000) return 2;
  if (sizeof(JytValue) != 32) {
    fprintf(stderr, "the ABI is no longer a 32-byte boxed cell\n");
    return 3;
  }
  jyt_runtime_init();
  JytValue **live = (JytValue **)calloc((size_t)n, sizeof(*live));
  if (!live) return 4;
  for (unsigned long i = 0; i < n; ++i) {
    live[i] = jyt_llvm_int_value((long)i);
    if (!live[i]) return 5;
  }
  unsigned long long checksum = 0;
  for (unsigned long i = 0; i < n; ++i) {
    if (live[i]->kind != JYT_INT) return 6;
    checksum += (unsigned long long)live[i]->as.int_value;
  }
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) != 0) return 7;
#if defined(__APPLE__)
  unsigned long long peak_bytes = (unsigned long long)usage.ru_maxrss;
#else
  unsigned long long peak_bytes = (unsigned long long)usage.ru_maxrss * 1024ULL;
#endif
  printf("boxes=%lu\nchecksum=%llu\npeak_rss_bytes=%llu\n",
         n, checksum, peak_bytes);
  for (unsigned long i = 0; i < n; ++i) jyt_llvm_release_value_ptr(live[i]);
  free(live);
  jyt_runtime_shutdown();
  return 0;
}
