#include "hey_str.h"
#include "hey_runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int64_t hey_runtime_run_entry(int64_t (*entry)(void));
static HeyStr owner;
static HeyValue *box;
static const char *observer;
static int continued, successes;
static void require(int ok,const char *message) {
  if(!ok){fprintf(stderr,"FAIL HeyStr entry: %s\n",message);exit(3);}
}
static int64_t successful_entry(void) {
  HeyStr empty=hey_str_empty();
  require(hey_str_length(&empty)==0,"empty String is not valid success");
  successes++;
  return 17;
}
static int64_t failed_entry(void) {
  HeyFrameCleanup frame;void *slots[]={&owner,&box};
  hey_frame_cleanup_push(&frame,slots,"Sv",2);
  owner=hey_str_from_bytes("owned before entry failure",26);
  observer=hey_str_data(&owner);hey_sds_retain(observer);
  box=hey_llvm_bool_value(1);
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"entry failure");
  continued++;
  hey_frame_cleanup_pop(&frame);
  return 55;
}
static int64_t nested_entry(void) {
  HeyStr parent=hey_str_from_bytes("parent survives nested unit",27);
  const char *parent_observer=hey_str_data(&parent);hey_sds_retain(parent_observer);
  HeyFrameCleanup frame;void *slots[]={&parent};
  hey_frame_cleanup_push(&frame,slots,"S",1);
  int64_t status=hey_runtime_run_entry(failed_entry);
  require(status==70 && hey_sds_refs(parent_observer)==2,"child unit consumed parent's owner");
  hey_str_release(&parent);parent=hey_str_empty();
  hey_sds_release(parent_observer);
  hey_frame_cleanup_pop(&frame);
  return status;
}
int main(void) {
  hey_runtime_init();hey_runtime_error_silence_push();
  require(hey_runtime_run_entry(successful_entry)==17 && successes==1,"normal entry status changed");
  require(hey_runtime_run_entry(nested_entry)==70,"failed unit did not return failure status");
  require(!continued && !box && hey_str_length(&owner)==0,"failure continued or left owners");
  require(hey_sds_refs(observer)==1,"unit failed to release exactly its owner credit");hey_sds_release(observer);
  require(hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC && !strcmp(hey_runtime_last_error_message(),"arithmetic: entry failure"),"unit replaced first failure");
  require(hey_runtime_run_entry(successful_entry)==17 && successes==2,"later independent unit did not run");
  int before=hey_runtime_error_probe_begin();
  require(hey_runtime_run_entry(successful_entry)==70 && successes==2,"ordinary entry executed inside count-return probe");
  require(!hey_runtime_error_probe_end(before),"rejected probe entry published another failure");
  require(hey_runtime_run_entry(NULL)==70,"missing entry target was invoked");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_runtime_shutdown();
  puts("HeyStr entry PASS: active callback recovery, nested owners, first failure, empty success, probe rejection");
  return 0;
}
