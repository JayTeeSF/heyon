#include "bytes_int_runtime.c"
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"Bytes Int: %s\n",why);exit(91);}}
#ifdef BYTES_SOURCE
extern HeyValue *hey_fn_at_value(HeyValue *,HeyValue *);
extern HeyValue *hey_fn_find_value(HeyValue *,HeyValue *,HeyValue *);
extern HeyValue *hey_fn_sequence_value(HeyValue *,HeyValue *,HeyValue *,HeyValue *);
extern HeyValue *hey_fn_sequence_once(HeyValue *,HeyValue *,HeyValue *,HeyValue *);
extern HeyValue *hey_fn_byte_big_literal(HeyValue *);
extern HeyValue *hey_fn_sequence_big_literal(HeyValue *,HeyValue *);
#define AT hey_fn_at_value
#define FIND hey_fn_find_value
#define SEQUENCE hey_fn_sequence_value
#else
#define AT hey_llvm_runtime_core_t1428417541_a2
#define FIND hey_llvm_runtime_core_t994841629_a3
#define SEQUENCE hey_llvm_runtime_core_t87590758_a4
#endif
static size_t refs(HeyValue *v){
 if(v->kind==HEY_STRING)return hey_str_class(&v->as.str)==HEY_STR_OWNED?hey_sds_refs(hey_string_value_data(v)):0;
 if(v->kind==HEY_BYTES)return atomic_load_explicit(&v->as.bytes_value.backing->refs,memory_order_relaxed);
 if(v->kind==HEY_BIGINT)return atomic_load_explicit(&v->as.bigint_value->refs,memory_order_relaxed);
 return 0;
}
static HeyValue *invoke(int op,HeyValue *a,HeyValue *b,HeyValue *c,HeyValue *d){return op==0?AT(a,b):op==1?FIND(a,b,c):SEQUENCE(a,b,c,d);}
static void normal(int op,HeyValue *a,HeyValue *b,HeyValue *c,HeyValue *d,long expected){
 size_t counts[]={refs(a),refs(b),refs(c),refs(d)};HeyFrameCleanup *before=hey_thread_errors.frames;
 HeyValue *r=invoke(op,a,b,c,d);check(r&&r->kind==HEY_INT&&r->as.int_value==expected,"exact integer result");hey_llvm_release_value_ptr(r);
 check(hey_thread_errors.frames==before,"normal frame");check(refs(a)==counts[0]&&refs(b)==counts[1]&&refs(c)==counts[2]&&refs(d)==counts[3],"normal borrowed aliases");
}
static void failure(int op,HeyValue *a,HeyValue *b,HeyValue *c,HeyValue *d,const char *message){
 size_t counts[]={refs(a),refs(b),refs(c),refs(d)};HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *r=invoke(op,a,b,c,d);hey_llvm_release_value_ptr(r);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1&&strstr(hey_runtime_last_error_message(),message),"original first diagnostic");check(hey_thread_errors.frames==before,"recovery frame");
 if(refs(a)!=counts[0]||refs(b)!=counts[1]||refs(c)!=counts[2]||refs(d)!=counts[3])fprintf(stderr,"CREDITS op=%d actual=%zu/%zu/%zu/%zu expected=%zu/%zu/%zu/%zu\n",op,refs(a),refs(b),refs(c),refs(d),counts[0],counts[1],counts[2],counts[3]);
 check(refs(a)==counts[0]&&refs(b)==counts[1]&&refs(c)==counts[2]&&refs(d)==counts[3],"consumed argument credit retired");hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
 hey_runtime_init();const unsigned char payload[]={'a',0,0xc3,0xa9,'a',0};HeyValue data=hey_bytes_from_parts(payload,sizeof(payload)),needle=hey_bytes_from_parts(payload+1,2),empty=hey_bytes_from_parts(NULL,0);
 HeyValue zero=hey_int(0),one=hey_int(1),negative=hey_int(-1),end=hey_int(6),huge=hey_int(LONG_MAX),byte=hey_int(0),beyond=hey_int(256),nil=hey_nil();
 HeyValue big=hey_nil();check(hey_bigint_parse_decimal("18446744073709551616",20,&big),"BigInt fixture");
 HeyValue wrong=hey_string("owned wrong kind keeps its original backing alive");
HeyValue max_next=hey_nil(),size_max=hey_nil(),negative_big=hey_nil();
check(hey_bigint_parse_decimal("9223372036854775808",19,&max_next),"LONG_MAX+1 fixture");
check(hey_bigint_parse_decimal("18446744073709551615",20,&size_max),"SIZE_MAX fixture");
check(hey_bigint_parse_decimal("-9223372036854775809",20,&negative_big),"negative BigInt fixture");
HeyValue *positive_bounds[]={&huge,&max_next,&size_max,&big};
for(size_t i=0;i<sizeof(positive_bounds)/sizeof(positive_bounds[0]);i++){
 normal(1,&data,&byte,positive_bounds[i],&nil,-1);normal(2,&data,&needle,positive_bounds[i],&end,-1);
 normal(2,&data,&needle,&zero,positive_bounds[i],1);
}
failure(1,&data,&byte,&negative,&nil,"find_byte expects");failure(1,&data,&byte,&negative_big,&nil,"find_byte expects");
failure(2,&data,&needle,&negative,&end,"find_sequence expects");failure(2,&data,&needle,&negative_big,&end,"find_sequence expects");
normal(2,&data,&needle,&zero,&negative_big,1);
hey_value_release(max_next);hey_value_release(size_max);hey_value_release(negative_big);

 normal(0,&data,&zero,&nil,&nil,97);normal(0,&data,&one,&nil,&nil,0);normal(1,&data,&byte,&zero,&nil,1);normal(1,&data,&byte,&huge,&nil,-1);normal(1,&empty,&byte,&zero,&nil,-1);normal(2,&empty,&needle,&zero,&end,-1);
 normal(2,&data,&needle,&zero,&end,1);normal(2,&data,&needle,&huge,&end,-1);normal(2,&data,&empty,&zero,&end,-1);
 /* Positive Int bounds clamp regardless of representation; negative or
  * non-Int finish retains the existing open-end sentinel. */
 normal(2,&data,&needle,&zero,&big,1);normal(2,&data,&needle,&zero,&negative,1);normal(2,&data,&needle,&end,&zero,-1);normal(2,&data,&needle,&zero,&wrong,1);
 for(int i=0;i<20;i++){
  failure(0,&wrong,&wrong,&nil,&nil,"byte_at expects bytes");failure(0,&data,&big,&nil,&nil,"byte_at index out of range");failure(0,&data,&end,&nil,&nil,"byte_at index out of range");failure(0,&empty,&zero,&nil,&nil,"byte_at index out of range");
  failure(1,&wrong,&wrong,&wrong,&nil,"find_byte expects");failure(1,&data,&beyond,&zero,&nil,"find_byte expects");normal(1,&data,&byte,&big,&nil,-1);
  failure(2,&wrong,&wrong,&wrong,&wrong,"find_sequence expects");normal(2,&data,&needle,&big,&end,-1);
 }
 HeyValue secret=hey_secret_new_builtin(hey_string("private bytes must never render"));failure(0,&secret,&zero,&nil,&nil,"byte_at expects bytes");hey_value_release(secret);
 HeyValue borrowed=hey_compiler_node_borrow_handle_create(hey_value_clone(data),&data);failure(0,&borrowed,&zero,&nil,&nil,"byte_at expects bytes");failure(2,&data,&borrowed,&zero,&end,"find_sequence expects");check(hey_compiler_node_borrow_peek(borrowed).kind==HEY_BYTES,"compiler borrow remains usable");hey_value_release(borrowed);check(refs(&data)==1,"compiler borrow not promoted or leaked");
#ifdef BYTES_SOURCE
 HeyValue *literal=hey_fn_byte_big_literal(&data);check(literal&&literal->kind==HEY_INT&&literal->as.int_value==-1,"source LONG_MAX+1 clamp");hey_llvm_release_value_ptr(literal);
 literal=hey_fn_sequence_big_literal(&data,&needle);check(literal&&literal->kind==HEY_INT&&literal->as.int_value==-1,"source SIZE_MAX+1 clamp");hey_llvm_release_value_ptr(literal);
 HeyValue *once=hey_fn_sequence_once(&data,&needle,&zero,&end);check(once&&once->kind==HEY_INT&&once->as.int_value==1,"source once result");hey_llvm_release_value_ptr(once);
#endif
 HeyValue *kept=SEQUENCE(&data,&needle,&zero,&end);hey_value_release(data);hey_value_release(needle);check(kept&&kept->kind==HEY_INT&&kept->as.int_value==1,"owned result after inputs retire");hey_llvm_release_value_ptr(kept);
 hey_value_release(empty);hey_value_release(big);hey_value_release(wrong);check(bytes_sds_born==bytes_sds_dead,"all SDS backing credits retired");check(bytes_backing_born==bytes_backing_dead,"all Bytes backing credits retired");fprintf(stderr,"BACKINGS SDS=%llu/%llu Bytes=%llu/%llu\n",bytes_sds_born,bytes_sds_dead,bytes_backing_born,bytes_backing_dead);hey_runtime_shutdown();puts("Bytes Int transport PASS");return 0;
}
