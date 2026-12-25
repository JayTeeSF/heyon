/* Actual kernel, observed backing credits, and real work-unit recovery. */
#include "path_remove_owner_runtime.c"
static int failed, injected;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"remove owner: %s\n",why);failed=1;}}
static size_t refs(HeyValue v){return v.kind==HEY_STRING&&hey_str_class(&v.as.str)==HEY_STR_OWNED?hey_sds_refs(hey_string_value_data(&v)):0;}
static void remove_owner_fault(int stage){if(remove_fault_stage==stage){injected++;hey_runtime_error("remove owner injected failure");}}
static void failure(HeyValue path,const char *diagnostic){
 size_t before=refs(path);HeyValue prefix=hey_string("caller prefix survives consuming remove failure");void *slots[]={&prefix};HeyFrameCleanup outer;hey_frame_cleanup_push(&outer,slots,"V",1);
 HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue result=hey_path_remove_tree_builtin(hey_value_clone(path));hey_value_release(result);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned,"expected managed failure");check(hey_thread_errors.count==1,"one first failure");check(strstr(hey_runtime_last_error_message(),diagnostic)!=NULL,"original first diagnostic");check(hey_thread_errors.frames==frame,"frame chain restored");check(refs(path)==before,"transferred path credit retired and caller retained");check(prefix.kind==HEY_STRING&&refs(prefix)==1,"outer owner survives");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_owned_values_close(&outer);
}
static void normal(HeyValue path,int ok,const char *code){
 size_t before=refs(path);HeyFrameCleanup *frame=hey_thread_errors.frames;HeyValue result=hey_path_remove_tree_builtin(hey_value_clone(path));
 check(hey_thread_errors.frames==frame,"normal frame chain restored");check(result.kind==HEY_JSON&&result.as.json_value->count==5,"canonical Result");
 if(result.kind==HEY_JSON&&result.as.json_value->count==5){HeyValue *fields=hey_json_shaped_values(result.as.json_value);check(fields[1].kind==HEY_BOOL&&fields[1].as.bool_value==ok,"Result ok");check(fields[4].kind==HEY_STRING&&hey_string_value_compare_cstr(&fields[4],code)==0,"Result code");if(ok)check(fields[2].kind==HEY_STRING&&hey_string_length(&fields[2])==hey_string_length(&path)&&!memcmp(hey_string_value_data(&fields[2]),hey_string_value_data(&path),hey_string_length(&path)),"owned result path bytes");}
 hey_value_release(result);check(refs(path)==before,"normal caller credit retained");
}
int main(int argc,char **argv){
 hey_runtime_init();const char *mode=argc>1?argv[1]:"nul";const char *name=!strcmp(mode,"short")?"s":"owned-long-remove-directory";
 int fs_error=!strcmp(mode,"filesystem-error");char dotted[128];snprintf(dotted,sizeof(dotted),"%s/.",name);
 HeyValue path=hey_string(fs_error?dotted:name);const char bad[]="owned-long-remove-path\0remaining-counted-bytes";
 if(strstr(mode,"nul")){hey_value_release(path);path=hey_string_from_range(bad,sizeof(bad)-1);}
 if(!strcmp(mode,"invalid")||!strcmp(mode,"after-error-result")){hey_value_release(path);path=hey_int(7);}
 if(!strcmp(mode,"after-lease"))remove_fault_stage=1;
 if(!strcmp(mode,"after-result")||!strcmp(mode,"after-error-result"))remove_fault_stage=2;
 if(!strcmp(mode,"after-lease-close"))remove_fault_stage=3;
 int creates=!strcmp(mode,"normal")||!strcmp(mode,"short")||!strcmp(mode,"retire-inputs");
 for(int n=0;n<20;n++){
  if(creates||fs_error){check((fs_error&&n>0)||mkdir(name,0700)==0,"create owned directory");char file[256];snprintf(file,sizeof(file),"%s/content",name);FILE *f=fopen(file,"wb");check(f!=NULL,"create owned child");if(f){fwrite("payload\0bytes",1,13,f);fclose(f);}}
  if(strstr(mode,"nul"))failure(path,"embedded NUL");else if(!strcmp(mode,"permission"))failure(path,"browser capability profile denies filesystem access");else if(remove_fault_stage)failure(path,"remove owner injected failure");else normal(path,!fs_error&&strcmp(mode,"invalid")!=0,fs_error?"files_remove_failed":!strcmp(mode,"invalid")?"files_invalid_remove":"ok");
  if(creates)check(access(name,F_OK)!=0,"only owned directory removed");
  if(fs_error)check(access(name,F_OK)==0,"dot-path rmdir failure preserves owned directory");
 }
 if(remove_fault_stage)check(injected==20,"each real acquisition fault reached");
 if(!strcmp(mode,"retire-inputs")){HeyValue result=hey_path_remove_tree_builtin(hey_value_clone(path));hey_value_release(path);path=hey_nil();check(result.kind==HEY_JSON&&result.as.json_value->count==5,"Result survives input retirement");if(result.kind==HEY_JSON&&result.as.json_value->count==5)check(hey_string_value_compare_cstr(&hey_json_shaped_values(result.as.json_value)[2],name)==0,"owned result survives caller");hey_value_release(result);}
 hey_value_release(path);hey_runtime_clear_error();check(remove_sds_born==remove_sds_dead,"all String backings retired");unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),retired=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==retired,"all boxes retired");printf("remove owner %s %s SDS=%llu/%llu boxes=%llu/%llu\n",mode,failed?"FAIL":"PASS",remove_sds_born,remove_sds_dead,made,retired);hey_runtime_shutdown();return failed?91:0;
}
