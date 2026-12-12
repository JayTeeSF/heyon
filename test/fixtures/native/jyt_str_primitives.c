#include "jyt_str.h"
#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Independent C signatures, checked against the implementation by the linker.
 * Runtime declarations join these during the migration; no compiler lane is
 * exercised or qualified by this direct primitive test. */
extern JytStr jyt_llvm_string_concat(const JytStr *, const JytStr *);
extern void jyt_llvm_string_retain(const JytStr *);
extern void jyt_llvm_string_release(const JytStr *);
extern JytValue *jyt_llvm_string_box(const JytStr *);
extern JytStr jyt_llvm_string_unbox(const JytValue *);

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr,"FAIL JytStr primitive: %s\n",message); exit(3); }
}
static JytStr failure_owner;
static JytValue *failure_box;
static const char *failure_observer;
static int continued;

static void fail_conversion(void) {
  JytFrameCleanup frame;
  void *slots[]={&failure_owner,&failure_box};
  jyt_frame_cleanup_push(&frame,slots,"Sv",2);
  failure_owner=jyt_str_from_bytes("owned before conversion",23);
  failure_observer=jyt_str_data(&failure_owner);jyt_sds_retain(failure_observer);
  failure_box=jyt_llvm_bool_value(1);
  (void)jyt_llvm_string_unbox(failure_box);
  continued++;
  jyt_frame_cleanup_pop(&frame);
}

int main(void) {
  static const size_t lengths[]={0,1,12,13,96};
  char bytes[96];memset(bytes,'q',sizeof bytes);bytes[0]=0;bytes[8]=0;
  jyt_runtime_init();
  for(size_t n=0;n<sizeof lengths/sizeof lengths[0];n++) {
    size_t length=lengths[n];
    JytStr input=jyt_str_from_bytes(bytes,length);
    jyt_llvm_string_retain(&input);JytStr alias=input;
    jyt_llvm_string_release(&input);
    require(jyt_str_length(&alias)==length && !memcmp(jyt_str_data(&alias),bytes,length),"retain/release changed counted bytes");
    if(length>12) require(jyt_sds_refs(jyt_str_data(&alias))==1,"release did not discharge exactly one credit");
    JytValue *box=jyt_llvm_string_box(&alias);
    jyt_llvm_string_release(&alias);
    JytStr result=jyt_llvm_string_unbox(box);
    jyt_llvm_release_value_ptr(box);
    require(jyt_str_length(&result)==length && !memcmp(jyt_str_data(&result),bytes,length),"box/unbox lost owned counted data");
    JytStr suffix=jyt_str_from_bytes("end",3);
    JytStr joined=jyt_llvm_string_concat(&result,&suffix);
    jyt_llvm_string_release(&result);jyt_llvm_string_release(&suffix);
    require(jyt_str_length(&joined)==length+3 && !memcmp(jyt_str_data(&joined),bytes,length) && !memcmp(jyt_str_data(&joined)+length,"end",3),"concat result did not own its bytes");
    require((length+3<=12)==jyt_str_is_short(&joined),"concat did not preserve inline boundary");
    jyt_llvm_string_release(&joined);
  }
  JytStr parent=jyt_str_from_bytes(bytes,sizeof bytes);
  JytStr view=jyt_str_slice(&parent,3,40);
  JytValue *escaped=jyt_llvm_string_box(&view);
  jyt_llvm_string_release(&parent);
  JytStr kept=jyt_llvm_string_unbox(escaped);jyt_llvm_release_value_ptr(escaped);
  require(jyt_str_length(&kept)==40 && !memcmp(jyt_str_data(&kept),bytes+3,40),"boxing borrowed view did not own its escape");
  jyt_llvm_string_release(&kept);
  jyt_runtime_error_silence_push();
  JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) { fail_conversion();require(0,"invalid unbox returned normally"); }
  else jyt_runtime_recovery_pop(&recovery,1);
  require(!continued && failure_box==NULL && jyt_str_length(&failure_owner)==0,"failure continued or left live owners");
  require(jyt_sds_refs(failure_observer)==1,"failure owner was not released exactly once");jyt_sds_release(failure_observer);
  require(jyt_runtime_last_failure_kind()==JYT_FAILURE_CONVERSION,"conversion published another failure kind");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_runtime_shutdown();
  puts("JytStr primitives PASS: counted bytes, 12/13 boundary, alias ownership, borrowed escape, failure cleanup");
  return 0;
}
