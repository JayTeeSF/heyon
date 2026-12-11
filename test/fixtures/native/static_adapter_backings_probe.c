/* Linked only into this gate's successful source application. Hooks observe
 * actual SDS factories and final retirement in a private runtime snapshot. */
#include <stdio.h>

static unsigned long long created, retired;

void hey_static_adapter_backing_created(const void *backing) {
  (void)backing;
  created++;
}

void hey_static_adapter_backing_retired(const void *backing) {
  (void)backing;
  retired++;
}

/* The generated application has already called runtime_shutdown. No failure
 * or recovery-lifetime claim is made from an unrecovered process exit. */
__attribute__((destructor)) static void report_backings(void) {
  fprintf(stderr, "STATIC_ADAPTER_SDS created=%llu retired=%llu live=%lld\n",
          created, retired, (long long)created - (long long)retired);
}
