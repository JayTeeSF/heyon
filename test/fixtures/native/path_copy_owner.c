#include "path_copy_owner_runtime.c"
static int failed, injected;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"copy owner: %s\n",why);failed=1;}}
static void copy_owner_fault(int stage){if(copy_fault_stage==stage){injected++;jyt_runtime_error("copy owner injected failure");}}
static size_t refs(JytValue v){return v.kind==JYT_STRING&&jyt_str_class(&v.as.str)==JYT_STR_OWNED?jyt_sds_refs(jyt_string_value_data(&v)):0;}
static void fault(JytValue source,JytValue dest,const char *diagnostic){
 size_t a=refs(source),b=refs(dest);JytValue prefix=jyt_string("caller prefix stays owned across the consuming copy kernel failure");void *slots[]={&prefix};JytFrameCleanup outer;jyt_frame_cleanup_push(&outer,slots,"V",1);
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue result=hey_path_copy_tree_builtin(jyt_value_clone(source),jyt_value_clone(dest));jyt_value_release(result);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned,"expected managed failure");check(jyt_thread_errors.count==1,"one first failure");check(strstr(jyt_runtime_last_error_message(),diagnostic)!=NULL,"original first diagnostic");check(jyt_thread_errors.frames==before,"frame chain restored");check(refs(source)==a&&refs(dest)==b,"both transferred credits retired and caller aliases retained");check(prefix.kind==JYT_STRING&&refs(prefix)==1,"outer owner survives recovery");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_owned_values_close(&outer);
}
static void normal(JytValue source,JytValue dest,int ok,const char *code){
 size_t a=refs(source),b=refs(dest);JytFrameCleanup *before=jyt_thread_errors.frames;
 JytValue *result=jyt_llvm_box_value(hey_path_copy_tree_builtin(jyt_value_clone(source),jyt_value_clone(dest)));
 check(jyt_thread_errors.frames==before,"normal frame chain restored");
 check(result&&result->kind==JYT_JSON&&result->as.json_value->count==5,"canonical Result record");
 if(result&&result->kind==JYT_JSON&&result->as.json_value->count==5){
  JytValue *fields=jyt_json_shaped_values(result->as.json_value);check(fields[1].kind==JYT_BOOL&&fields[1].as.bool_value==ok,"Result ok field");check(fields[4].kind==JYT_STRING&&jyt_string_value_compare_cstr(&fields[4],code)==0,"Result code");
  if(ok){check(fields[2].kind==JYT_STRING&&jyt_string_value_length(&fields[2])==jyt_string_value_length(&dest)&&!memcmp(jyt_string_value_data(&fields[2]),jyt_string_value_data(&dest),jyt_string_value_length(&dest)),"owned result path bytes");}
 }
 jyt_llvm_release_value_ptr(result);
 check(refs(source)==a&&refs(dest)==b,"normal caller aliases unchanged after result retirement");
}
int main(int argc,char **argv){
 jyt_runtime_init();const char *mode=argc>1?argv[1]:"success";int short_path=!strcmp(mode,"short"),success=!strcmp(mode,"success")||short_path||!strcmp(mode,"retire-inputs");
 const char *src=short_path?"s":"a-long-source-directory-name",*dst=short_path?"d":"a-long-destination-directory-name";
 check(mkdir(src,0700)==0,"owned source directory");char file[512];snprintf(file,sizeof(file),"%s/content",src);FILE *f=fopen(file,"wb");check(f!=NULL,"source file");if(f){check(fwrite("copy\0all bytes",1,14,f)==14,"counted file content");fclose(f);}
 JytValue source=jyt_string(src),dest=jyt_string(dst);const char bad[]="a-long-path\0counted-tail";
 if(!strcmp(mode,"source-nul")||!strcmp(mode,"permission-nul")||!strcmp(mode,"alias-nul")){jyt_value_release(source);source=jyt_string_from_range(bad,sizeof(bad)-1);}
 if(!strcmp(mode,"destination-nul")){jyt_value_release(dest);dest=jyt_string_from_range(bad,sizeof(bad)-1);}
 if(!strcmp(mode,"alias-nul")){jyt_value_release(dest);dest=jyt_value_clone(source);}
 if(!strcmp(mode,"missing")){jyt_value_release(source);source=jyt_string("a-long-source-path-that-does-not-exist");}
 if(!strcmp(mode,"invalid-source")){jyt_value_release(source);source=jyt_int(7);}
 if(!strcmp(mode,"invalid-destination")){jyt_value_release(dest);dest=jyt_bool(1);}
 if(!strcmp(mode,"after-source"))copy_fault_stage=1;
 if(!strcmp(mode,"after-destination"))copy_fault_stage=2;
 if(!strcmp(mode,"after-result")||!strcmp(mode,"after-error-result")){copy_fault_stage=3;if(!strcmp(mode,"after-error-result")){jyt_value_release(source);source=jyt_string("a-long-missing-source-path-for-result-failure");}}
 if(!strcmp(mode,"after-lease-close"))copy_fault_stage=4;
 for(int n=0;n<20;n++){
  if(strstr(mode,"nul"))fault(source,dest,"embedded NUL");
  else if(!strcmp(mode,"permission"))fault(source,dest,"browser capability profile denies filesystem access");
  else if(copy_fault_stage)fault(source,dest,"copy owner injected failure");
  else normal(source,dest,success,!strcmp(mode,"missing")?"files_copy_failed":strstr(mode,"invalid")?"files_invalid_copy":"ok");
 }
 if(copy_fault_stage)check(injected==20,"each real acquisition fault reached once");
 if(success){snprintf(file,sizeof(file),"%s/content",dst);f=fopen(file,"rb");check(f!=NULL,"copied file exists");if(f){char content[16]={0};check(fread(content,1,sizeof(content),f)==14&&!memcmp(content,"copy\0all bytes",14),"copy preserves file bytes");fclose(f);}}
 if(!strcmp(mode,"retire-inputs")){
  JytValue result=hey_path_copy_tree_builtin(jyt_value_clone(source),jyt_value_clone(dest));jyt_value_release(source);source=jyt_nil();jyt_value_release(dest);dest=jyt_nil();
  check(result.kind==JYT_JSON&&result.as.json_value->count==5,"Result survives caller input retirement");if(result.kind==JYT_JSON&&result.as.json_value->count==5){JytValue value=jyt_json_shaped_values(result.as.json_value)[2];check(value.kind==JYT_STRING&&jyt_string_value_compare_cstr(&value,dst)==0,"owned path survives both input retirements");}jyt_value_release(result);
 }
 jyt_value_release(source);jyt_value_release(dest);jyt_runtime_clear_error();
 check(copy_sds_born==copy_sds_dead,"all String backing credits balanced");unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==retired,"all native boxes retired");
 printf("copy owner %s %s SDS=%llu/%llu boxes=%llu/%llu\n",mode,failed?"FAIL":"PASS",copy_sds_born,copy_sds_dead,made,retired);jyt_runtime_shutdown();return failed?91:0;
}
