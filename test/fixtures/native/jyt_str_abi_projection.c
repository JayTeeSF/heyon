/* Independent C ABI oracle for the physical MIR projection. The actual runtime
 * header owns JytStr layout; no compiler schema synthesizes this prototype. */
#include "jyt_str.h"
#include "jyt_runtime.h"
_Static_assert(_Generic(&jyt_runtime_run_entry, int64_t (*)(int64_t (*)(void)): 1, default: 0), "entry callback contract");
_Static_assert(_Generic(&jyt_frame_cleanup_push, void (*)(JytFrameCleanup *, void *const *, const char *, long): 1, default: 0), "frame registration contract");
_Static_assert(_Generic(&jyt_llvm_string_concat, JytStr (*)(const JytStr *, const JytStr *): 1, default: 0), "concat value contract");
_Static_assert(_Generic(&jyt_llvm_string_box, JytValue *(*)(const JytStr *): 1, default: 0), "box address contract");
_Static_assert(_Generic(&jyt_llvm_string_unbox, JytStr (*)(const JytValue *): 1, default: 0), "unbox value contract");
JytStr hey_str_projection_echo(JytStr s) { return s; }
JytStr hey_str_projection_five(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, JytStr s) {
  (void)a; (void)b; (void)c; (void)d; (void)e; return s;
}
JytStr hey_str_projection_six(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, JytStr s) {
  (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return s;
}
/* Models the declared const-JytStr-pointer runtime API, NOT a by-value ABI. */
uint32_t hey_str_projection_borrow(const JytStr *s) { return s->length; }
JytStr hey_str_projection_interleaved(void *address, JytStr first, double weight, long count, JytStr second, JytStr third) {
  (void)address; (void)first; (void)weight; (void)count; (void)second; return third;
}
void hey_str_projection_frame(JytFrameCleanup *frame, void *const *slots, const char *kinds, long count) {
  jyt_frame_cleanup_push(frame, slots, kinds, count);
}
int64_t hey_str_projection_entry(int64_t (*entry)(void)) { return jyt_runtime_run_entry(entry); }
uint64_t hey_str_projection_frame_size(void) { return sizeof(JytFrameCleanup); }
uint64_t hey_str_projection_count_offset(void) { return offsetof(JytFrameCleanup,count); }
uint64_t hey_str_projection_frame_alignment(void) { return _Alignof(JytFrameCleanup); }
