/* Independent C ABI oracle for the physical MIR projection. The actual runtime
 * header owns HeyStr layout; no compiler schema synthesizes this prototype. */
#include "hey_str.h"
#include "hey_runtime.h"
_Static_assert(_Generic(&hey_runtime_run_entry, int64_t (*)(int64_t (*)(void)): 1, default: 0), "entry callback contract");
_Static_assert(_Generic(&hey_frame_cleanup_push, void (*)(HeyFrameCleanup *, void *const *, const char *, long): 1, default: 0), "frame registration contract");
_Static_assert(_Generic(&hey_llvm_string_concat, HeyStr (*)(const HeyStr *, const HeyStr *): 1, default: 0), "concat value contract");
_Static_assert(_Generic(&hey_llvm_string_box, HeyValue *(*)(const HeyStr *): 1, default: 0), "box address contract");
_Static_assert(_Generic(&hey_llvm_string_unbox, HeyStr (*)(const HeyValue *): 1, default: 0), "unbox value contract");
HeyStr hey_str_projection_echo(HeyStr s) { return s; }
HeyStr hey_str_projection_five(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, HeyStr s) {
  (void)a; (void)b; (void)c; (void)d; (void)e; return s;
}
HeyStr hey_str_projection_six(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, HeyStr s) {
  (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return s;
}
/* Models the declared const-HeyStr-pointer runtime API, NOT a by-value ABI. */
uint32_t hey_str_projection_borrow(const HeyStr *s) { return s->length; }
HeyStr hey_str_projection_interleaved(void *address, HeyStr first, double weight, long count, HeyStr second, HeyStr third) {
  (void)address; (void)first; (void)weight; (void)count; (void)second; return third;
}
void hey_str_projection_frame(HeyFrameCleanup *frame, void *const *slots, const char *kinds, long count) {
  hey_frame_cleanup_push(frame, slots, kinds, count);
}
int64_t hey_str_projection_entry(int64_t (*entry)(void)) { return hey_runtime_run_entry(entry); }
uint64_t hey_str_projection_frame_size(void) { return sizeof(HeyFrameCleanup); }
uint64_t hey_str_projection_count_offset(void) { return offsetof(HeyFrameCleanup,count); }
uint64_t hey_str_projection_frame_alignment(void) { return _Alignof(HeyFrameCleanup); }
