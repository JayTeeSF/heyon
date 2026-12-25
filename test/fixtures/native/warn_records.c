#include "warn_native_runtime.c"
#include "warn_native_symbols.h"
extern HeyStr WARN_STRING(HeyStr),WARN_ONCE(void),WARN_FAILURE(HeyStr);
extern HeyValue *WARN_VALUE(HeyValue*);
extern int64_t WARN_BOOL(int64_t);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"warn native: %s\n",why);failed=1;}}
static void finish(void){check(warn_sds_born==warn_sds_dead,"SDS owners balanced");printf("warn native %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",warn_sds_born,warn_sds_dead);if(failed)_Exit(91);}
static char *capture(int which,HeyValue *input,const char *error,size_t *length){
 FILE *file=tmpfile();check(file!=NULL,"capture file");int saved=dup(STDERR_FILENO);check(saved>=0,"capture descriptor");fflush(stderr);dup2(fileno(file),STDERR_FILENO);
 HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=warn_calls;
 if(error)hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
  if(which==0){HeyStr out=WARN_STRING(input->as.str);check(out.length==hey_string_value_length(input)&&!memcmp(hey_str_data(&out),hey_string_value_data(input),out.length),"counted String result alias");hey_str_release(&out);}
  else if(which==1){HeyValue *out=WARN_VALUE(input);check(hey_value_equal_borrowed(*out,*input),"Value result survives borrow");hey_llvm_release_value_ptr(out);}
  else if(which==2){check(WARN_BOOL(input->as.bool_value)==input->as.bool_value,"Bool scalar result");}
  else if(which==3){HeyStr out=WARN_ONCE();check(out.length==4&&!memcmp(hey_str_data(&out),"done",4),"source once return");hey_str_release(&out);}
  else if(which==4){HeyStr out=WARN_FAILURE(input->as.str);hey_str_release(&out);}
  else hey_warn(*input);
  returned=1;
 }
 hey_runtime_recovery_pop(&recovery,returned?0:1);fflush(stderr);dup2(saved,STDERR_FILENO);close(saved);
 if(error){check(!returned&&hey_thread_errors.count==1,"one first warning argument/render error");check(strcmp(hey_runtime_last_error_message(),error)==0,"exact first diagnostic");hey_runtime_error_silence_pop();hey_runtime_clear_error();}else check(returned,"warning returns normally");
 check(hey_thread_errors.frames==before,"warning frame restoration");check(warn_calls==calls+((which==4||which==5)?0:1),"operand once; errors precede warning effect");fseek(file,0,SEEK_END);long n=ftell(file);rewind(file);char *data=malloc((size_t)n+1);check(data!=NULL,"capture bytes");*length=fread(data,1,(size_t)n,file);fclose(file);return data;
}
static void rendered(HeyValue value,int which){HeyValue *input=hey_llvm_box_value(value);HeyValue alias=hey_value_clone(*input);size_t wantn,n;char *want=capture(5,input,NULL,&wantn),*out=capture(which,input,NULL,&n);check(n==wantn&&!memcmp(out,want,n),"original counted stderr rendering and newline");if(input->kind==HEY_STRING)check(n==hey_string_value_length(input)+1&&out[n-1]=='\n'&&!memcmp(out,hey_string_value_data(input),n-1),"String bytes include NUL and newline");hey_llvm_release_value_ptr(input);check(alias.kind==value.kind,"input retirement preserves caller alias");hey_value_release(alias);free(out);free(want);}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);hey_runtime_init();HeyValue prefix=hey_string("caller-owned prefix remains live across warning operand and rendering faults");void *slots[]={&prefix};HeyFrameCleanup frame;hey_frame_cleanup_push(&frame,slots,"V",1);
 rendered(hey_string(""),0);rendered(hey_string("short"),0);rendered(hey_string_from_range("A\0B",3),0);char bytes[4096];memset(bytes,'q',sizeof(bytes));bytes[29]=0;bytes[4092]=(char)0xc3;bytes[4093]=(char)0xa9;rendered(hey_string_from_range(bytes,sizeof(bytes)),0);rendered(hey_string_from_range(bytes,sizeof(bytes)),1);
 rendered(hey_bool(1),2);rendered(hey_bool(0),2);rendered(hey_int(9007199254740993L),1);rendered(hey_float(2.5),1);rendered(hey_nil(),1);rendered(hey_json_empty_array(),1);rendered(hey_json_empty_object(),1);rendered(hey_secret_new_builtin(hey_string("private")),1);
 size_t n;char *out=capture(3,NULL,NULL,&n);check(n==13&&!memcmp(out,"warning once\n",13),"once warning newline");free(out);
 HeyValue *input=hey_llvm_box_value(hey_string("long owned caller input before managed warning argument failure"));for(int i=0;i<16;i++){unsigned long long live=warn_sds_born-warn_sds_dead;out=capture(4,input,"arithmetic: / by zero",&n);check(n==0,"no warning before operand failure");check(warn_sds_born-warn_sds_dead==live,"operand unwind backing balance");free(out);}hey_llvm_release_value_ptr(input);
 HeyValue field=hey_string("compiler view is never promoted merely for warning output");HeyValue node=hey_compiler_node_borrow_handle_create(hey_value_clone(field),&field);HeyCompilerNodeBorrowHandleSlot *borrow=hey_compiler_node_borrow_handle_slot(&node);size_t refs=borrow->refs;unsigned long long promotions=atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed);input=hey_llvm_box_value(hey_value_clone(node));out=capture(1,input,"compiler-node borrow cannot be rendered or serialized; promote it to owned first",&n);check(n==0,"no output on forbidden compiler view");free(out);hey_llvm_release_value_ptr(input);check(borrow->refs==refs,"compiler view caller credit survives");check(atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"compiler view not promoted");hey_value_release(node);hey_value_release(field);
 hey_owned_values_close(&frame);unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),dead=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==dead,"premain box balance");fprintf(stderr,"WARN_PREMAIN_BOXES %llu %llu\n",made,dead);
}
