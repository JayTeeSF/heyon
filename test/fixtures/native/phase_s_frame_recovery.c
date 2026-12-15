#include "hey_str.h"
#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Observable state is external to the functions containing setjmp. The frame
 * descriptors themselves are real automatic records in the abandoned callees. */
static struct {
  int typed, child_caught, parent_caught, after_child_fail, after_rethrow, bad_clear, returned_error;
  char *parent_observer, *child_observer, *early_observer;
  char *parent_raw, *child_raw, *early_raw;
  HeyStr parent_value, child_value, early_value;
  HeyValue *box_slot, *box_observer;
} state;
static const char payload[] = "counted\0payload-longer-than-twelve";

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr,"FAIL phase_s_frame_recovery: %s\n",message); exit(3); }
}
static char *observed_sds(void) {
  char *p=hey_sds_new(payload,sizeof(payload)-1);
  hey_sds_retain(p);hey_sds_retain(p); /* two observer credits, one frame credit */
  return p;
}
static void initialize(char **raw, HeyStr *value, char **observer) {
  char *p=observed_sds();*observer=p;
  if (state.typed) *value=hey_str_adopt_sds(p); else *raw=p;
}
static void release_and_clear(char **raw, HeyStr *value, int clear) {
  if (state.typed) { hey_str_release(value);if(clear)*value=hey_str_empty(); }
  else { hey_llvm_release_string_ptr(*raw);if(clear)*raw=NULL; }
}
static int discharged(char *p) {
  return hey_sds_refs(p)==2 && hey_sds_length(p)==sizeof(payload)-1 && !memcmp(p,payload,sizeof(payload)-1);
}
static void release_observers(char *p) {
  size_t refs=hey_sds_refs(p);for(size_t i=0;i<refs;i++)hey_sds_release(p);
}
static void child_work(int clear) {
  HeyFrameCleanup frame;
  void *slots[]={state.typed?(void *)&state.child_value:(void *)&state.child_raw,
                 state.typed?(void *)&state.early_value:(void *)&state.early_raw,
                 &state.box_slot};
  hey_frame_cleanup_push(&frame,slots,state.typed?"SSv":"ssv",3);
  initialize(&state.child_raw,&state.child_value,&state.child_observer);
  initialize(&state.early_raw,&state.early_value,&state.early_observer);
  state.box_slot=hey_llvm_string_range_value(payload,sizeof(payload)-1);
  hey_llvm_box_retain(state.box_slot);hey_llvm_box_retain(state.box_slot);
  state.box_observer=state.box_slot;
  release_and_clear(&state.early_raw,&state.early_value,clear);
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"first failure");
  state.after_child_fail++;
  hey_frame_cleanup_pop(&frame);
}
static void parent_work(int clear) {
  HeyFrameCleanup frame;
  void *slots[]={state.typed?(void *)&state.parent_value:(void *)&state.parent_raw};
  hey_frame_cleanup_push(&frame,slots,state.typed?"S":"s",1);
  initialize(&state.parent_raw,&state.parent_value,&state.parent_observer);
  HeyRuntimeRecovery child;
  hey_runtime_recovery_push(&child);
  if(HEY_RUNTIME_RECOVERY_MARK(&child)==0) {
    child_work(clear);require(0,"failed child returned");
  } else {
    hey_runtime_recovery_pop(&child,1);state.child_caught++;
    require(discharged(state.child_observer),"child owner not discharged exactly once");
    state.bad_clear=!discharged(state.early_observer);
    require(state.box_slot==NULL && state.box_observer->box_refs==1,"boxed frame owner not discharged exactly once");
    require(hey_sds_refs(state.parent_observer)==3,"child unwind consumed parent pre-mark owner");
    require(hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC && !strcmp(hey_runtime_last_error_message(),"arithmetic: first failure"),"child failure reason changed");
    if(state.typed)require(hey_str_length(&state.child_value)==0 && hey_str_length(&state.early_value)==0,"typed cleanup did not reset shadow to empty");
    else require(state.child_raw==NULL && state.early_raw==NULL,"raw cleanup did not clear shadow");
    hey_runtime_recovery_resume_outer();
    state.after_rethrow++;
  }
  hey_frame_cleanup_pop(&frame);
}
static HeyStr empty_success(void) {
  HeyStr result=hey_str_empty();
  return result;
}
static HeyStr returning_error(void) {
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"boundary failure");
  state.returned_error++;
  return hey_str_empty();
}
/* These deliberately returning runtime modes disprove any claim that a String
 * value alone identifies failure, or that every call necessarily unwinds. */
static int returning_boundary(int probe) {
  hey_runtime_init();hey_runtime_error_silence_push();
  if(probe) {
    int before=hey_runtime_error_probe_begin();
    HeyStr result=returning_error();
    require(hey_runtime_error_probe_end(before)==1,"probe failed to observe failure");
    require(hey_str_length(&result)==0 && state.returned_error==1,"probe did not return its ordinary empty fallback");
    hey_str_release(&result);
  } else {
    HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
    if(HEY_RUNTIME_RECOVERY_MARK(&recovery)!=0)require(0,"designated count-return unit unexpectedly unwound");
    hey_runtime_set_count_errors(1);
    HeyStr result=returning_error();
    hey_runtime_set_count_errors(0);
    hey_runtime_recovery_pop(&recovery,0);
    require(hey_str_length(&result)==0 && state.returned_error==1,"count-return did not preserve explicit returning contract");
    hey_str_release(&result);
  }
  require(hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC,"returning mode lost original reason");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_runtime_shutdown();
  printf("PASS %s: returning fallback equals valid empty; selected boundary matters\n",probe?"probe":"count-return");
  return 0;
}
static void borrowed_escape(void) {
  HeyStr parent=hey_str_from_bytes(payload,sizeof(payload)-1);
  HeyStr borrowed=hey_str_slice(&parent,1,sizeof(payload)-2);
  require(hey_str_class(&borrowed)==HEY_STR_BORROWED,"long slice is not borrowed");
  HeyStr escaped=hey_str_to_owned(&borrowed);
  require(hey_str_class(&escaped)==HEY_STR_OWNED,"borrowed escape was not promoted");
  hey_str_release(&parent);
  require(hey_str_length(&escaped)==sizeof(payload)-2 && !memcmp(hey_str_data(&escaped),payload+1,sizeof(payload)-2),"promoted slice did not preserve counted bytes");
  hey_str_release(&escaped);
}
int main(int argc,char **argv) {
  if(argc>1 && !strcmp(argv[1],"probe"))return returning_boundary(1);
  if(argc>1 && !strcmp(argv[1],"count"))return returning_boundary(0);
  state.typed=argc>1 && !strcmp(argv[1],"typed");
  int clear=argc<3 || strcmp(argv[2],"omit-clear");
  hey_runtime_init();hey_runtime_error_silence_push();
  HeyStr empty=empty_success();require(hey_str_length(&empty)==0,"empty return is not valid success");hey_str_release(&empty);
  borrowed_escape();
  HeyRuntimeRecovery outer;
  hey_runtime_recovery_push(&outer);
  if(HEY_RUNTIME_RECOVERY_MARK(&outer)==0) { parent_work(clear);require(0,"failed parent returned"); }
  else { hey_runtime_recovery_pop(&outer,1);state.parent_caught++; }
  require(state.child_caught==1 && state.parent_caught==1 && state.after_child_fail==0 && state.after_rethrow==0,"failure continued or recovery count changed");
  require(discharged(state.parent_observer) && discharged(state.child_observer),"nested owner discharge mismatch");
  int clear_ok=!state.bad_clear && discharged(state.early_observer);
  require(hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC && !strcmp(hey_runtime_last_error_message(),"arithmetic: first failure"),"outer rethrow replaced original failure");
  if(state.typed)require(hey_str_length(&state.parent_value)==0,"parent typed owner was not cleared");else require(state.parent_raw==NULL,"parent raw owner was not cleared");
  release_observers(state.parent_observer);release_observers(state.child_observer);release_observers(state.early_observer);
  hey_llvm_release_value_ptr(state.box_observer);hey_llvm_release_value_ptr(state.box_observer);
  hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_runtime_shutdown();
  require(clear_ok,"early owner not cleared after normal discharge");
  printf("PASS %s: nested unwind/first reason/empty/NUL/alias/promotion/clear\n",state.typed?"HeyStr16":"legacy-SDS");return 0;
}
