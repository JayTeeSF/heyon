#include "from_hex_runtime.c"
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"from_hex: %s\n",why);exit(91);}}
#ifdef HEX_SOURCE
extern HeyValue *hey_fn_decode(HeyValue *);
extern HeyValue *hey_fn_decode_once(HeyValue *);
#define DECODE hey_fn_decode
#else
#define DECODE hey_llvm_runtime_core_t24256551_a1
#endif
#ifdef HEX_PROVIDER
extern HeyValue *hey_fn_Binary__empty(void);
extern HeyValue *hey_fn_Binary__concat(HeyValue *);
extern HeyValue *hey_fn_Binary__from_integers(HeyValue *);
static void provider(void){
 HeyValue *empty=hey_fn_Binary__empty();check(empty&&empty->kind==HEY_BYTES&&empty->as.bytes_value.length==0,"actual Binary.empty");hey_llvm_release_value_ptr(empty);
 HeyValue values=hey_json_empty_array();
 values=hey_json_push(values,hey_int(0));values=hey_json_push(values,hey_int(195));values=hey_json_push(values,hey_int(169));values=hey_json_push(values,hey_int(255));
 HeyValue *result=hey_fn_Binary__from_integers(&values);hey_value_release(values);
 const unsigned char expected[]={0,195,169,255};check(result&&result->kind==HEY_BYTES&&result->as.bytes_value.length==4&&!memcmp(result->as.bytes_value.data,expected,4),"actual Binary.from_integers");hey_llvm_release_value_ptr(result);
 HeyValue parts=hey_json_empty_array();parts=hey_json_push(parts,hey_bytes_from_parts(expected,2));parts=hey_json_push(parts,hey_bytes_from_parts(expected+2,2));
 result=hey_fn_Binary__concat(&parts);hey_value_release(parts);
 check(result&&result->kind==HEY_BYTES&&result->as.bytes_value.length==4&&!memcmp(result->as.bytes_value.data,expected,4),"actual Binary.concat");hey_llvm_release_value_ptr(result);
}
#endif
static size_t refs(HeyValue v){
 if(v.kind==HEY_STRING&&hey_str_class(&v.as.str)==HEY_STR_OWNED)return hey_sds_refs(hey_string_value_data(&v));
 if(v.kind==HEY_JSON)return v.as.json_value->refs;
 return 0;
}
static void failure(HeyValue value,const char *message){
 size_t count=refs(value);HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *result=DECODE(&value);hey_llvm_release_value_ptr(result);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1&&!strcmp(hey_runtime_last_error_message(),message),"original first diagnostic");
 check(hey_thread_errors.frames==before,"recovery frame");
 if(refs(value)!=count)fprintf(stderr,"CREDITS actual=%zu expected=%zu\n",refs(value),count);
 check(refs(value)==count,"consumed input credit retired");
 check(hex_temporary_live==0,"temporary hexadecimal buffer retired");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void normal(const char *text,const unsigned char *bytes,size_t length){
 HeyValue value=hey_string(text);size_t count=refs(value);HeyFrameCleanup *before=hey_thread_errors.frames;
 HeyValue *result=DECODE(&value);check(result&&result->kind==HEY_BYTES&&result->as.bytes_value.length==length&&(!length||!memcmp(result->as.bytes_value.data,bytes,length)),"exact decoded bytes");
 check(hey_thread_errors.frames==before&&refs(value)==count,"normal frame/borrowed input");
hey_llvm_release_value_ptr(result);
check(value.kind==HEY_STRING&&hey_string_value_length(&value)==strlen(text)&&!memcmp(hey_string_value_data(&value),text,strlen(text))&&refs(value)==count,"original after result retirement");
result=DECODE(&value);
hey_value_release(value);check(result->as.bytes_value.length==length&&(!length||!memcmp(result->as.bytes_value.data,bytes,length)),"result after original retirement");hey_llvm_release_value_ptr(result);
}
int main(int argc,char **argv){
 hey_runtime_init();const char *mode=argc>1?argv[1]:"all";
 if(!strcmp(mode,"all")){normal("",NULL,0);const unsigned char bytes[]={0,0xc3,0xa9,0xff};normal("00c3A9fF",bytes,sizeof(bytes));
  unsigned char long_bytes[128];memset(long_bytes,0xab,sizeof(long_bytes));char text[257];for(int i=0;i<128;i++){text[2*i]='a';text[2*i+1]='B';}text[256]=0;normal(text,long_bytes,sizeof(long_bytes));}
 const char *cases[]={"wrong","nul","odd","digit","space","secret","borrow"};
 for(size_t c=0;c<sizeof(cases)/sizeof(cases[0]);c++)if(!strcmp(mode,"all")||!strcmp(mode,cases[c])){
  HeyValue value=hey_nil(),borrowed_text=hey_nil();const char *message="from_hex expects a string";
  if(!strcmp(cases[c],"wrong"))value=hey_json_empty_object();
  else if(!strcmp(cases[c],"nul")){const char text[]="00112233445566778899\0aabbcc";value=hey_string_from_range(text,sizeof(text)-1);message="hexadecimal text: embedded NUL cannot cross a C-string boundary";}
  else if(!strcmp(cases[c],"odd")){value=hey_string("001122334455667788990");message="from_hex expects an even number of hex digits";}
  else if(!strcmp(cases[c],"digit")){value=hey_string("00112233445566778899zz");message="from_hex expects hexadecimal text";}
  else if(!strcmp(cases[c],"space")){value=hey_string("00 0");message="from_hex expects hexadecimal text";}
  else if(!strcmp(cases[c],"secret"))value=hey_secret_new_builtin(hey_string("00112233445566778899"));
  else {borrowed_text=hey_string("00112233445566778899");value=hey_compiler_node_borrow_handle_create(hey_value_clone(borrowed_text),&borrowed_text);}
  for(int i=0;i<20;i++)failure(value,message);
  if(!strcmp(cases[c],"borrow"))check(hey_compiler_node_borrow_peek(value).kind==HEY_STRING,"compiler borrow remains usable");
  hey_value_release(value);hey_value_release(borrowed_text);
 }
#ifdef HEX_SOURCE
 if(!strcmp(mode,"all")){HeyValue input=hey_string("00");HeyValue *r=hey_fn_decode_once(&input);hey_llvm_release_value_ptr(r);hey_value_release(input);}
#endif
#ifdef HEX_PROVIDER
 provider();
#endif
 check(hex_sds_born==hex_sds_dead,"SDS backing credits retired");check(hex_bytes_born==hex_bytes_dead,"Bytes backing credits retired");
 fprintf(stderr,"BACKINGS SDS=%llu/%llu Bytes=%llu/%llu\n",hex_sds_born,hex_sds_dead,hex_bytes_born,hex_bytes_dead);hey_runtime_shutdown();puts("from_hex PASS");return 0;
}
