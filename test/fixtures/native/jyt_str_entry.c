#include "jyt_str.h"
#include "jyt_runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int64_t jyt_runtime_run_entry(int64_t (*entry)(void));
static JytStr owner;
static JytValue *box;
static const char *observer;
static int continued, successes;
static void require(int ok,const char *message) {
  if(!ok){fprintf(stderr,"FAIL JytStr entry: %s\n",message);exit(3);}
}
static int64_t successful_entry(void) {
  JytStr empty=jyt_str_empty();
  require(jyt_str_length(&empty)==0,"empty String is not valid success");
  successes++;
  return 17;
}
static int64_t failed_entry(void) {
  JytFrameCleanup frame;void *slots[]={&owner,&box};
  jyt_frame_cleanup_push(&frame,slots,"Sv",2);
  owner=jyt_str_from_bytes("owned before entry failure",26);
  observer=jyt_str_data(&owner);jyt_sds_retain(observer);
  box=jyt_llvm_bool_value(1);
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,"entry failure");
  continued++;
  jyt_frame_cleanup_pop(&frame);
  return 55;
}
static int64_t nested_entry(void) {
  JytStr parent=jyt_str_from_bytes("parent survives nested unit",27);
  const char *parent_observer=jyt_str_data(&parent);jyt_sds_retain(parent_observer);
  JytFrameCleanup frame;void *slots[]={&parent};
  jyt_frame_cleanup_push(&frame,slots,"S",1);
  int64_t status=jyt_runtime_run_entry(failed_entry);
  require(status==70 && jyt_sds_refs(parent_observer)==2,"child unit consumed parent's owner");
  jyt_str_release(&parent);parent=jyt_str_empty();
  jyt_sds_release(parent_observer);
  jyt_frame_cleanup_pop(&frame);
  return status;
}
int main(void) {
  jyt_runtime_init();jyt_runtime_error_silence_push();
  require(jyt_runtime_run_entry(successful_entry)==17 && successes==1,"normal entry status changed");
  require(jyt_runtime_run_entry(nested_entry)==70,"failed unit did not return failure status");
  require(!continued && !box && jyt_str_length(&owner)==0,"failure continued or left owners");
  require(jyt_sds_refs(observer)==1,"unit failed to release exactly its owner credit");jyt_sds_release(observer);
  require(jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC && !strcmp(jyt_runtime_last_error_message(),"arithmetic: entry failure"),"unit replaced first failure");
  require(jyt_runtime_run_entry(successful_entry)==17 && successes==2,"later independent unit did not run");
  int before=hey_runtime_error_probe_begin();
  require(jyt_runtime_run_entry(successful_entry)==70 && successes==2,"ordinary entry executed inside count-return probe");
  require(!hey_runtime_error_probe_end(before),"rejected probe entry published another failure");
  require(jyt_runtime_run_entry(NULL)==70,"missing entry target was invoked");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_runtime_shutdown();
  puts("JytStr entry PASS: active callback recovery, nested owners, first failure, empty success, probe rejection");
  return 0;
}
