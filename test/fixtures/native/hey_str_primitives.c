#include "hey_str.h"
#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Independent C signatures, checked against the implementation by the linker.
 * Runtime declarations join these during the migration; no compiler lane is
 * exercised or qualified by this direct primitive test. */
extern HeyStr hey_llvm_string_concat(const HeyStr *, const HeyStr *);
extern void hey_llvm_string_retain(const HeyStr *);
extern void hey_llvm_string_release(const HeyStr *);
extern HeyValue *hey_llvm_string_box(const HeyStr *);
extern HeyStr hey_llvm_string_unbox(const HeyValue *);

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr,"FAIL HeyStr primitive: %s\n",message); exit(3); }
}
static HeyStr failure_owner;
static HeyValue *failure_box;
static const char *failure_observer;
static int continued;

static void fail_conversion(void) {
  HeyFrameCleanup frame;
  void *slots[]={&failure_owner,&failure_box};
  hey_frame_cleanup_push(&frame,slots,"Sv",2);
  failure_owner=hey_str_from_bytes("owned before conversion",23);
  failure_observer=hey_str_data(&failure_owner);hey_sds_retain(failure_observer);
  failure_box=hey_llvm_bool_value(1);
  (void)hey_llvm_string_unbox(failure_box);
  continued++;
  hey_frame_cleanup_pop(&frame);
}

int main(void) {
  static const size_t lengths[]={0,1,12,13,96};
  char bytes[96];memset(bytes,'q',sizeof bytes);bytes[0]=0;bytes[8]=0;
  hey_runtime_init();
  for(size_t n=0;n<sizeof lengths/sizeof lengths[0];n++) {
    size_t length=lengths[n];
    HeyStr input=hey_str_from_bytes(bytes,length);
    hey_llvm_string_retain(&input);HeyStr alias=input;
    hey_llvm_string_release(&input);
    require(hey_str_length(&alias)==length && !memcmp(hey_str_data(&alias),bytes,length),"retain/release changed counted bytes");
    if(length>12) require(hey_sds_refs(hey_str_data(&alias))==1,"release did not discharge exactly one credit");
    HeyValue *box=hey_llvm_string_box(&alias);
    hey_llvm_string_release(&alias);
    HeyStr result=hey_llvm_string_unbox(box);
    hey_llvm_release_value_ptr(box);
    require(hey_str_length(&result)==length && !memcmp(hey_str_data(&result),bytes,length),"box/unbox lost owned counted data");
    HeyStr suffix=hey_str_from_bytes("end",3);
    HeyStr joined=hey_llvm_string_concat(&result,&suffix);
    hey_llvm_string_release(&result);hey_llvm_string_release(&suffix);
    require(hey_str_length(&joined)==length+3 && !memcmp(hey_str_data(&joined),bytes,length) && !memcmp(hey_str_data(&joined)+length,"end",3),"concat result did not own its bytes");
    require((length+3<=12)==hey_str_is_short(&joined),"concat did not preserve inline boundary");
    hey_llvm_string_release(&joined);
  }
  HeyStr parent=hey_str_from_bytes(bytes,sizeof bytes);
  HeyStr view=hey_str_slice(&parent,3,40);
  HeyValue *escaped=hey_llvm_string_box(&view);
  hey_llvm_string_release(&parent);
  HeyStr kept=hey_llvm_string_unbox(escaped);hey_llvm_release_value_ptr(escaped);
  require(hey_str_length(&kept)==40 && !memcmp(hey_str_data(&kept),bytes+3,40),"boxing borrowed view did not own its escape");
  hey_llvm_string_release(&kept);
  hey_runtime_error_silence_push();
  HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) { fail_conversion();require(0,"invalid unbox returned normally"); }
  else hey_runtime_recovery_pop(&recovery,1);
  require(!continued && failure_box==NULL && hey_str_length(&failure_owner)==0,"failure continued or left live owners");
  require(hey_sds_refs(failure_observer)==1,"failure owner was not released exactly once");hey_sds_release(failure_observer);
  require(hey_runtime_last_failure_kind()==HEY_FAILURE_CONVERSION,"conversion published another failure kind");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_runtime_shutdown();
  puts("HeyStr primitives PASS: counted bytes, 12/13 boundary, alias ownership, borrowed escape, failure cleanup");
  return 0;
}
