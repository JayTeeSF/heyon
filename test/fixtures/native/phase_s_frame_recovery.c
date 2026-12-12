#include "jyt_str.h"
#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Observable state is external to the functions containing setjmp. The frame
 * descriptors themselves are real automatic records in the abandoned callees. */
static struct {
  int typed, child_caught, parent_caught, after_child_fail, after_rethrow, bad_clear, returned_error;
  char *parent_observer, *child_observer, *early_observer;
  char *parent_raw, *child_raw, *early_raw;
  JytStr parent_value, child_value, early_value;
  JytValue *box_slot, *box_observer;
} state;
static const char payload[] = "counted\0payload-longer-than-twelve";

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr,"FAIL phase_s_frame_recovery: %s\n",message); exit(3); }
}
static char *observed_sds(void) {
  char *p=jyt_sds_new(payload,sizeof(payload)-1);
  jyt_sds_retain(p);jyt_sds_retain(p); /* two observer credits, one frame credit */
  return p;
}
static void initialize(char **raw, JytStr *value, char **observer) {
  char *p=observed_sds();*observer=p;
  if (state.typed) *value=jyt_str_adopt_sds(p); else *raw=p;
}
static void release_and_clear(char **raw, JytStr *value, int clear) {
  if (state.typed) { jyt_str_release(value);if(clear)*value=jyt_str_empty(); }
  else { jyt_llvm_release_string_ptr(*raw);if(clear)*raw=NULL; }
}
static int discharged(char *p) {
  return jyt_sds_refs(p)==2 && jyt_sds_length(p)==sizeof(payload)-1 && !memcmp(p,payload,sizeof(payload)-1);
}
static void release_observers(char *p) {
  size_t refs=jyt_sds_refs(p);for(size_t i=0;i<refs;i++)jyt_sds_release(p);
}
static void child_work(int clear) {
  JytFrameCleanup frame;
  void *slots[]={state.typed?(void *)&state.child_value:(void *)&state.child_raw,
                 state.typed?(void *)&state.early_value:(void *)&state.early_raw,
                 &state.box_slot};
  jyt_frame_cleanup_push(&frame,slots,state.typed?"SSv":"ssv",3);
  initialize(&state.child_raw,&state.child_value,&state.child_observer);
  initialize(&state.early_raw,&state.early_value,&state.early_observer);
  state.box_slot=jyt_llvm_string_range_value(payload,sizeof(payload)-1);
  jyt_llvm_box_retain(state.box_slot);jyt_llvm_box_retain(state.box_slot);
  state.box_observer=state.box_slot;
  release_and_clear(&state.early_raw,&state.early_value,clear);
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,"first failure");
  state.after_child_fail++;
  jyt_frame_cleanup_pop(&frame);
}
static void parent_work(int clear) {
  JytFrameCleanup frame;
  void *slots[]={state.typed?(void *)&state.parent_value:(void *)&state.parent_raw};
  jyt_frame_cleanup_push(&frame,slots,state.typed?"S":"s",1);
  initialize(&state.parent_raw,&state.parent_value,&state.parent_observer);
  JytRuntimeRecovery child;
  jyt_runtime_recovery_push(&child);
  if(JYT_RUNTIME_RECOVERY_MARK(&child)==0) {
    child_work(clear);require(0,"failed child returned");
  } else {
    jyt_runtime_recovery_pop(&child,1);state.child_caught++;
    require(discharged(state.child_observer),"child owner not discharged exactly once");
    state.bad_clear=!discharged(state.early_observer);
    require(state.box_slot==NULL && state.box_observer->box_refs==1,"boxed frame owner not discharged exactly once");
    require(jyt_sds_refs(state.parent_observer)==3,"child unwind consumed parent pre-mark owner");
    require(jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC && !strcmp(jyt_runtime_last_error_message(),"arithmetic: first failure"),"child failure reason changed");
    if(state.typed)require(jyt_str_length(&state.child_value)==0 && jyt_str_length(&state.early_value)==0,"typed cleanup did not reset shadow to empty");
    else require(state.child_raw==NULL && state.early_raw==NULL,"raw cleanup did not clear shadow");
    jyt_runtime_recovery_resume_outer();
    state.after_rethrow++;
  }
  jyt_frame_cleanup_pop(&frame);
}
static JytStr empty_success(void) {
  JytStr result=jyt_str_empty();
  return result;
}
static JytStr returning_error(void) {
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,"boundary failure");
  state.returned_error++;
  return jyt_str_empty();
}
/* These deliberately returning runtime modes disprove any claim that a String
 * value alone identifies failure, or that every call necessarily unwinds. */
static int returning_boundary(int probe) {
  jyt_runtime_init();jyt_runtime_error_silence_push();
  if(probe) {
    int before=hey_runtime_error_probe_begin();
    JytStr result=returning_error();
    require(hey_runtime_error_probe_end(before)==1,"probe failed to observe failure");
    require(jyt_str_length(&result)==0 && state.returned_error==1,"probe did not return its ordinary empty fallback");
    jyt_str_release(&result);
  } else {
    JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
    if(JYT_RUNTIME_RECOVERY_MARK(&recovery)!=0)require(0,"designated count-return unit unexpectedly unwound");
    hey_runtime_set_count_errors(1);
    JytStr result=returning_error();
    hey_runtime_set_count_errors(0);
    jyt_runtime_recovery_pop(&recovery,0);
    require(jyt_str_length(&result)==0 && state.returned_error==1,"count-return did not preserve explicit returning contract");
    jyt_str_release(&result);
  }
  require(jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC,"returning mode lost original reason");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_runtime_shutdown();
  printf("PASS %s: returning fallback equals valid empty; selected boundary matters\n",probe?"probe":"count-return");
  return 0;
}
static void borrowed_escape(void) {
  JytStr parent=jyt_str_from_bytes(payload,sizeof(payload)-1);
  JytStr borrowed=jyt_str_slice(&parent,1,sizeof(payload)-2);
  require(jyt_str_class(&borrowed)==JYT_STR_BORROWED,"long slice is not borrowed");
  JytStr escaped=jyt_str_to_owned(&borrowed);
  require(jyt_str_class(&escaped)==JYT_STR_OWNED,"borrowed escape was not promoted");
  jyt_str_release(&parent);
  require(jyt_str_length(&escaped)==sizeof(payload)-2 && !memcmp(jyt_str_data(&escaped),payload+1,sizeof(payload)-2),"promoted slice did not preserve counted bytes");
  jyt_str_release(&escaped);
}
int main(int argc,char **argv) {
  if(argc>1 && !strcmp(argv[1],"probe"))return returning_boundary(1);
  if(argc>1 && !strcmp(argv[1],"count"))return returning_boundary(0);
  state.typed=argc>1 && !strcmp(argv[1],"typed");
  int clear=argc<3 || strcmp(argv[2],"omit-clear");
  jyt_runtime_init();jyt_runtime_error_silence_push();
  JytStr empty=empty_success();require(jyt_str_length(&empty)==0,"empty return is not valid success");jyt_str_release(&empty);
  borrowed_escape();
  JytRuntimeRecovery outer;
  jyt_runtime_recovery_push(&outer);
  if(JYT_RUNTIME_RECOVERY_MARK(&outer)==0) { parent_work(clear);require(0,"failed parent returned"); }
  else { jyt_runtime_recovery_pop(&outer,1);state.parent_caught++; }
  require(state.child_caught==1 && state.parent_caught==1 && state.after_child_fail==0 && state.after_rethrow==0,"failure continued or recovery count changed");
  require(discharged(state.parent_observer) && discharged(state.child_observer),"nested owner discharge mismatch");
  int clear_ok=!state.bad_clear && discharged(state.early_observer);
  require(jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC && !strcmp(jyt_runtime_last_error_message(),"arithmetic: first failure"),"outer rethrow replaced original failure");
  if(state.typed)require(jyt_str_length(&state.parent_value)==0,"parent typed owner was not cleared");else require(state.parent_raw==NULL,"parent raw owner was not cleared");
  release_observers(state.parent_observer);release_observers(state.child_observer);release_observers(state.early_observer);
  jyt_llvm_release_value_ptr(state.box_observer);jyt_llvm_release_value_ptr(state.box_observer);
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_runtime_shutdown();
  require(clear_ok,"early owner not cleared after normal discharge");
  printf("PASS %s: nested unwind/first reason/empty/NUL/alias/promotion/clear\n",state.typed?"JytStr16":"legacy-SDS");return 0;
}
