#include "../../../runtime/jyt_runtime_bundle.c"
static int checks;
static char *observer;
static JytValue siblings[2];
static char *credits[2];
static void require(int okay,const char *why) { checks++;if(!okay){fprintf(stderr,"FAIL cstr lease: %s\n",why);exit(3);} }
static void leave_by_failure(void) {
  JytValue value=jyt_string_from_range("long owned lease bytes",22);
  observer=jyt_sds_from_value(&value);
  JytCstrLease lease;
  const char *text=jyt_cstr_lease_open(&lease,&value,"lease failure");
  require(text && !strcmp(text,"long owned lease bytes"),"opened owned String");
  jyt_value_release(value);
  require(jyt_sds_refs(observer)==2,"observer plus lease remain");
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,"first lease failure");
}
static void prepare_siblings(int nul) {
  const char bad[]="source\0owned String long";
  siblings[0]=nul?jyt_string_from_range(bad,sizeof(bad)-1):jyt_string("source owned String long");
  siblings[1]=jyt_string("second owned String long");
  credits[0]=jyt_sds_from_value(&siblings[0]);credits[1]=jyt_sds_from_value(&siblings[1]);
}
static void sibling_failure(int nul) {
  JytFrameCleanup frame;void *slots[]={&siblings[0],&siblings[1]};
  jyt_frame_cleanup_push(&frame,slots,"VV",2);
  JytCstrLease lease;
  const char *text=jyt_cstr_lease_take(&lease,&siblings[0],"taken NUL source");
  require(!nul && text && siblings[0].kind==JYT_NIL,"take clears original before further work");
  require(jyt_sds_refs(credits[0])==2,"only observer and owned loan remain");
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,"first taken failure");
}
static void take_controls(void) {
  const char data[]="abcdefghijklm";const size_t lengths[]={0,1,12,13};
  for(size_t i=0;i<4;i++) {
    JytValue source=jyt_string_from_range(data,lengths[i]);JytCstrLease lease;
    const char *text=jyt_cstr_lease_take(&lease,&source,"take bytes");
    require(text && source.kind==JYT_NIL && strlen(text)==lengths[i] && !memcmp(text,data,lengths[i]),"take0/1/12/13 moves original");
    jyt_cstr_lease_close(&lease);
  }
  for(int nul=0;nul<2;nul++) {
    prepare_siblings(nul);JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
    if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) {sibling_failure(nul);require(0,"taken failure returned");}
    else {jyt_runtime_recovery_pop(&recovery,1);}
    require(siblings[0].kind==JYT_NIL && siblings[1].kind==JYT_NIL,"V unwind clears both source slots");
    require(jyt_sds_refs(credits[0])==1 && jyt_sds_refs(credits[1])==1,"original loan and sibling credits all discharged once");
    require(nul?strstr(jyt_runtime_last_error_message(),"taken NUL source")!=NULL:strstr(jyt_runtime_last_error_message(),"first taken failure")!=NULL,"first taken reason survives cleanup");
    jyt_sds_release(credits[0]);jyt_sds_release(credits[1]);
  }
  /* A returning probe closes the loan; its caller still owns the sibling and
   * explicitly drops/nils that slot before the enclosing V frame is popped. */
  prepare_siblings(1);JytFrameCleanup frame;void *slots[]={&siblings[0],&siblings[1]};jyt_frame_cleanup_push(&frame,slots,"VV",2);
  JytCstrLease lease;int before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  const char *no=jyt_cstr_lease_take(&lease,&siblings[0],"returning taken NUL");
  jyt_runtime_error_silence_pop();int failed=hey_runtime_error_probe_end(before);
  require(!no && failed && siblings[0].kind==JYT_NIL && jyt_thread_errors.frames==&frame,"returning take consumes source and closes loan");
  jyt_value_release(siblings[1]);siblings[1]=jyt_nil();jyt_frame_cleanup_pop(&frame);
  require(jyt_sds_refs(credits[0])==1 && jyt_sds_refs(credits[1])==1,"normal drop nil pop does not double discharge");
  jyt_sds_release(credits[0]);jyt_sds_release(credits[1]);
  /* Invalid-kind failure must consume its original generic Value credit too. */
  JytValue source=jyt_json_empty_object(),kept=jyt_value_clone(source);before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  no=jyt_cstr_lease_take(&lease,&source,"invalid kind");jyt_runtime_error_silence_pop();failed=hey_runtime_error_probe_end(before);
  require(!no && failed && source.kind==JYT_NIL && kept.as.json_value->refs==1,"invalid kind consumes generic original credit");jyt_value_release(kept);
}
int main(void) {
  jyt_runtime_init();
  const char bytes[]="abcdefghijklm";const size_t sizes[]={0,1,12,13};
  for(size_t i=0;i<4;i++) {
    JytValue value=jyt_string_from_range(bytes,sizes[i]);
    JytCstrLease lease;
    const char *text=jyt_cstr_lease_open(&lease,&value,"lease bytes");
    require(text && strlen(text)==sizes[i] && !memcmp(text,bytes,sizes[i]),"lease0/1/12/13 bytes");
    jyt_value_release(value);
    require(strlen(text)==sizes[i] && !memcmp(text,bytes,sizes[i]),"lease outlives source owner");
    jyt_cstr_lease_close(&lease);
  }
  JytValue a=jyt_string("outer"),b=jyt_string("inner");JytCstrLease outer,inner;
  const char *one=jyt_cstr_lease_open(&outer,&a,"outer"),*two=jyt_cstr_lease_open(&inner,&b,"inner");
  require(one && two && !strcmp(one,"outer") && !strcmp(two,"inner"),"nested independent loans");
  jyt_cstr_lease_close(&inner);require(!strcmp(one,"outer"),"inner close preserves outer");jyt_cstr_lease_close(&outer);
  jyt_value_release(a);jyt_value_release(b);
  JytFrameCleanup *before_frame=jyt_thread_errors.frames;
  const char nul[]={'a',0,'b'};a=jyt_string_from_range(nul,sizeof(nul));JytCstrLease rejected;
  int before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  const char *no=jyt_cstr_lease_open(&rejected,&a,"NUL lease");
  jyt_runtime_error_silence_pop();int failed=hey_runtime_error_probe_end(before);
  require(!no && failed && jyt_thread_errors.frames==before_frame,"returning NUL refusal closes empty frame");jyt_value_release(a);
  JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) {leave_by_failure();require(0,"failure returned");}
  else {jyt_runtime_recovery_pop(&recovery,1);}
  require(jyt_sds_refs(observer)==1,"unwind releases lease exactly once");
  require(strstr(jyt_runtime_last_error_message(),"first lease failure")!=NULL,"original reason preserved");
  jyt_sds_release(observer);take_controls();jyt_runtime_shutdown();printf("cstr lease PASS checks=%d\n",checks);return 0;
}
