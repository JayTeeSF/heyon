#include "../../../runtime/hey_runtime_bundle.c"
static int checks;
static char *observer;
static HeyValue siblings[2];
static char *credits[2];
static void require(int okay,const char *why) { checks++;if(!okay){fprintf(stderr,"FAIL cstr lease: %s\n",why);exit(3);} }
static void leave_by_failure(void) {
  HeyValue value=hey_string_from_range("long owned lease bytes",22);
  observer=hey_sds_from_value(&value);
  HeyCstrLease lease;
  const char *text=hey_cstr_lease_open(&lease,&value,"lease failure");
  require(text && !strcmp(text,"long owned lease bytes"),"opened owned String");
  hey_value_release(value);
  require(hey_sds_refs(observer)==2,"observer plus lease remain");
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"first lease failure");
}
static void prepare_siblings(int nul) {
  const char bad[]="source\0owned String long";
  siblings[0]=nul?hey_string_from_range(bad,sizeof(bad)-1):hey_string("source owned String long");
  siblings[1]=hey_string("second owned String long");
  credits[0]=hey_sds_from_value(&siblings[0]);credits[1]=hey_sds_from_value(&siblings[1]);
}
static void sibling_failure(int nul) {
  HeyFrameCleanup frame;void *slots[]={&siblings[0],&siblings[1]};
  hey_frame_cleanup_push(&frame,slots,"VV",2);
  HeyCstrLease lease;
  const char *text=hey_cstr_lease_take(&lease,&siblings[0],"taken NUL source");
  require(!nul && text && siblings[0].kind==HEY_NIL,"take clears original before further work");
  require(hey_sds_refs(credits[0])==2,"only observer and owned loan remain");
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"first taken failure");
}
static void take_controls(void) {
  const char data[]="abcdefghijklm";const size_t lengths[]={0,1,12,13};
  for(size_t i=0;i<4;i++) {
    HeyValue source=hey_string_from_range(data,lengths[i]);HeyCstrLease lease;
    const char *text=hey_cstr_lease_take(&lease,&source,"take bytes");
    require(text && source.kind==HEY_NIL && strlen(text)==lengths[i] && !memcmp(text,data,lengths[i]),"take0/1/12/13 moves original");
    hey_cstr_lease_close(&lease);
  }
  for(int nul=0;nul<2;nul++) {
    prepare_siblings(nul);HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
    if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {sibling_failure(nul);require(0,"taken failure returned");}
    else {hey_runtime_recovery_pop(&recovery,1);}
    require(siblings[0].kind==HEY_NIL && siblings[1].kind==HEY_NIL,"V unwind clears both source slots");
    require(hey_sds_refs(credits[0])==1 && hey_sds_refs(credits[1])==1,"original loan and sibling credits all discharged once");
    require(nul?strstr(hey_runtime_last_error_message(),"taken NUL source")!=NULL:strstr(hey_runtime_last_error_message(),"first taken failure")!=NULL,"first taken reason survives cleanup");
    hey_sds_release(credits[0]);hey_sds_release(credits[1]);
  }
  /* A returning probe closes the loan; its caller still owns the sibling and
   * explicitly drops/nils that slot before the enclosing V frame is popped. */
  prepare_siblings(1);HeyFrameCleanup frame;void *slots[]={&siblings[0],&siblings[1]};hey_frame_cleanup_push(&frame,slots,"VV",2);
  HeyCstrLease lease;int before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
  const char *no=hey_cstr_lease_take(&lease,&siblings[0],"returning taken NUL");
  hey_runtime_error_silence_pop();int failed=hey_runtime_error_probe_end(before);
  require(!no && failed && siblings[0].kind==HEY_NIL && hey_thread_errors.frames==&frame,"returning take consumes source and closes loan");
  hey_value_release(siblings[1]);siblings[1]=hey_nil();hey_frame_cleanup_pop(&frame);
  require(hey_sds_refs(credits[0])==1 && hey_sds_refs(credits[1])==1,"normal drop nil pop does not double discharge");
  hey_sds_release(credits[0]);hey_sds_release(credits[1]);
  /* Invalid-kind failure must consume its original generic Value credit too. */
  HeyValue source=hey_json_empty_object(),kept=hey_value_clone(source);before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
  no=hey_cstr_lease_take(&lease,&source,"invalid kind");hey_runtime_error_silence_pop();failed=hey_runtime_error_probe_end(before);
  require(!no && failed && source.kind==HEY_NIL && kept.as.json_value->refs==1,"invalid kind consumes generic original credit");hey_value_release(kept);
}
int main(void) {
  hey_runtime_init();
  const char bytes[]="abcdefghijklm";const size_t sizes[]={0,1,12,13};
  for(size_t i=0;i<4;i++) {
    HeyValue value=hey_string_from_range(bytes,sizes[i]);
    HeyCstrLease lease;
    const char *text=hey_cstr_lease_open(&lease,&value,"lease bytes");
    require(text && strlen(text)==sizes[i] && !memcmp(text,bytes,sizes[i]),"lease0/1/12/13 bytes");
    hey_value_release(value);
    require(strlen(text)==sizes[i] && !memcmp(text,bytes,sizes[i]),"lease outlives source owner");
    hey_cstr_lease_close(&lease);
  }
  HeyValue a=hey_string("outer"),b=hey_string("inner");HeyCstrLease outer,inner;
  const char *one=hey_cstr_lease_open(&outer,&a,"outer"),*two=hey_cstr_lease_open(&inner,&b,"inner");
  require(one && two && !strcmp(one,"outer") && !strcmp(two,"inner"),"nested independent loans");
  hey_cstr_lease_close(&inner);require(!strcmp(one,"outer"),"inner close preserves outer");hey_cstr_lease_close(&outer);
  hey_value_release(a);hey_value_release(b);
  HeyFrameCleanup *before_frame=hey_thread_errors.frames;
  const char nul[]={'a',0,'b'};a=hey_string_from_range(nul,sizeof(nul));HeyCstrLease rejected;
  int before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
  const char *no=hey_cstr_lease_open(&rejected,&a,"NUL lease");
  hey_runtime_error_silence_pop();int failed=hey_runtime_error_probe_end(before);
  require(!no && failed && hey_thread_errors.frames==before_frame,"returning NUL refusal closes empty frame");hey_value_release(a);
  HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {leave_by_failure();require(0,"failure returned");}
  else {hey_runtime_recovery_pop(&recovery,1);}
  require(hey_sds_refs(observer)==1,"unwind releases lease exactly once");
  require(strstr(hey_runtime_last_error_message(),"first lease failure")!=NULL,"original reason preserved");
  hey_sds_release(observer);take_controls();hey_runtime_shutdown();printf("cstr lease PASS checks=%d\n",checks);return 0;
}
