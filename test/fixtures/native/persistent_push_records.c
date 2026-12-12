#include "persistent_push_records_runtime.c"
#include "persistent_push_records_symbols.h"
extern JytValue *CALL_VALUE(JytValue*,JytValue*),*CALL_ONCE(JytValue*,JytValue*),*CALL_ACCUMULATE(JytValue*,JytValue*,JytValue*),*CALL_SCALAR(void),*CALL_OWNED(JytValue*),*CALL_DISCARD(JytValue*,JytValue*),*CALL_FAILED(JytValue*,JytValue*);
extern JytValue *CALL_SNAPSHOT(JytValue*,JytValue*), *CALL_SELF(JytValue*), *CALL_INTERVENING(JytValue*), *CALL_PUT_LOOP(JytValue*,JytValue*,JytValue*,JytValue*);
extern JytValue *CALL_LIVE_BRANCH(JytValue*,JytValue*,JytValue*);
extern JytValue *CALL_LIVE_REBIND(JytValue*,JytValue*,JytValue*),*CALL_LIVE_TERMINATE(JytValue*,JytValue*,JytValue*);
extern JytValue *CALL_INDEX_OPERANDS(JytValue*,JytValue*),*CALL_INDEX_COMPUTED(JytValue*,JytValue*);
extern JytValue *CALL_INDEX_BRANCH_LOOP(JytValue*,JytValue*,JytValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"push: %s\n",message);failed=1;}}
static void drop(JytValue *v){jyt_llvm_release_value_ptr(v);}
static void equal(JytValue a,JytValue b,const char *message){check(jyt_value_equal_borrowed(a,b),message);}
static void fault(JytValue *collection,JytValue *value,int operand,const char *message){
 JytValue choose=jyt_bool(operand!=4);
 unsigned long long s=push_sds_born-push_sds_dead,b=push_big_born-push_big_dead;JytFrameCleanup *frames=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(operand==1?CALL_FAILED(collection,value):operand==2?CALL_OWNED(value):operand==3?CALL_LIVE_BRANCH(collection,value,&choose):operand==4?CALL_LIVE_TERMINATE(collection,value,&choose):operand==5?CALL_INDEX_COMPUTED(collection,value):CALL_VALUE(collection,value));returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"one first error");check(strcmp(jyt_runtime_last_error_message(),message)==0,"exact first error");check(jyt_thread_errors.frames==frames,"caller frame restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
 check(push_sds_born-push_sds_dead==s,"SDS recovery cleanup");check(push_big_born-push_big_dead==b,"BigInt recovery cleanup");
}
/* A transferred shared-shell credit remains in the caller frame until the
 * fallible borrowed fallback completes. Unwind must retire only that credit. */
static void shared_fault(JytValue *shared,JytValue *key,JytValue *field,int put){
 unsigned long long s=push_sds_born-push_sds_dead,b=push_big_born-push_big_dead;
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *credit=jyt_llvm_box_retain(shared);void *slots[]={&credit};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"v",1);JytValue *result=put?jyt_llvm_json_put_value_take_receiver(credit,key,field):jyt_llvm_json_push_value_take_receiver(credit,field);credit=NULL;jyt_frame_cleanup_pop(&frame);drop(result);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"fallback one first error");check(strstr(jyt_runtime_last_error_message(),"compiler-node borrow cannot be stored")!=NULL,"fallback exact storage rejection");check(jyt_thread_errors.frames==before,"fallback caller frame restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();check(shared->box_refs==0&&shared->as.array_value->count==1&&shared->as.array_value->values[0].kind==JYT_INT,"fallback alias credit and value survive failure");check(push_sds_born-push_sds_dead==s&&push_big_born-push_big_dead==b,"fallback backing recovery");
}
int main(int argc,char **argv){jyt_runtime_init();
 static const char text_bytes[]="counted\0long UTF8 \xc3\xa9"; JytValue *text=jyt_llvm_box_value(jyt_string_from_range(text_bytes,sizeof(text_bytes)-1));
 JytValue *list=jyt_llvm_box_value(hey_json_from_cstr("[\"old long original element\"]")),*alias=jyt_llvm_value_clone_ptr(list);
 if(argc==2&&strcmp(argv[1],"cow")==0){JytValue *r=CALL_VALUE(list,text);check(list->as.array_value->count==1&&alias->as.array_value->count==1,"persistent alias survives append");drop(r);drop(alias);drop(list);drop(text);jyt_runtime_shutdown();return failed?91:0;}
 JytValue *r=CALL_VALUE(list,text);check(list->as.array_value->count==1&&alias->as.array_value->count==1,"persistent alias survives append");check(r&&r->kind==JYT_ARRAY&&r->as.array_value->count==2,"append shape");equal(r->as.array_value->values[1],*text,"stored String");drop(list);drop(alias);equal(r->as.array_value->values[1],*text,"result survives receiver final release");drop(r);
 uint64_t limbs[]={1,1};JytValue *big=jyt_llvm_box_value(jyt_big_make(limbs,2,0));JytValue *invalid[]={jyt_llvm_nil_value(),jyt_llvm_bool_value(1),jyt_llvm_float_value(2.5),jyt_llvm_box_value(jyt_secret_new_builtin(jyt_string("secret payload"))),jyt_llvm_box_value(jyt_json_empty_object())};
 JytValue *borrow=jyt_llvm_box_value(hey_compiler_node_borrow_handle_create(jyt_value_clone(*text),text));
 for(int n=0;n<20;n++){
  list=jyt_llvm_box_value(hey_json_from_cstr("[\"owned old array String\"]"));r=CALL_VALUE(list,big);equal(r->as.array_value->values[1],*big,"unbounded Int field");drop(r);
  r=CALL_VALUE(list,list);check(r->as.array_value->values[1].kind==JYT_ARRAY&&r->as.array_value->values[1].as.array_value->count==1,"self input captures old immutable array");drop(r);
  r=CALL_DISCARD(list,text);equal(*r,*list,"receiver discarded append preserves input");check(list->as.array_value->count==1,"receiver discard did not mutate input");drop(r);
  fault(list,borrow,0,"compiler-node borrow cannot be stored in an array; promote it to owned first");
  fault(list,borrow,2,"compiler-node borrow cannot be stored in an array; promote it to owned first");
  fault(list,borrow,3,"compiler-node borrow cannot be stored in an array; promote it to owned first");
  fault(list,borrow,4,"compiler-node borrow cannot be stored in an array; promote it to owned first");
  for(int i=0;i<5;i++)fault(invalid[i],text,0,"push expects a JSON array");
  drop(list);
 }
 list=jyt_llvm_box_value(jyt_json_empty_array());r=CALL_ONCE(list,text);drop(r);fault(list,text,1,"push field first failure");
 r=CALL_SCALAR();JytValue expected=jyt_nil();check(jyt_bigint_parse_decimal("922337203685477580812345",24,&expected),"independent BigInt");check(r&&r->kind==JYT_ARRAY&&r->as.array_value->count==3,"scalar append shape");equal(r->as.array_value->values[0],expected,"literal unbounded integer payload");check(r->as.array_value->values[1].kind==JYT_BOOL&&r->as.array_value->values[1].as.bool_value,"Bool payload");check(jyt_string_length(&r->as.array_value->values[2])==3&&!memcmp(jyt_string_value_data(&r->as.array_value->values[2]),"A\0B",3),"NUL field payload");jyt_value_release(expected);drop(r);
 for(int n=64;n<=128;n*=2){JytValue *count=jyt_llvm_int_value(n);unsigned long long copies=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPIES),bytes=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPY_BYTES);r=CALL_ACCUMULATE(list,text,count);copies=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPIES)-copies;bytes=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPY_BYTES)-bytes;check(r&&r->kind==JYT_ARRAY&&r->as.array_value->count==(size_t)n&&list->as.array_value->count==0,"loop append semantics");fprintf(stderr,"PUSH_SCALE n=%d copies=%llu bytes=%llu\n",n,copies,bytes);drop(r);drop(count);}
/* One owned credit is not a unique box shell. The native caller retains a
 * separate alias; the consuming adapter must fall back without mutating it. */
JytValue *shared=jyt_llvm_box_value(hey_json_from_cstr("[1]"));
r=jyt_llvm_json_push_value_take_receiver(jyt_llvm_box_retain(shared),text);
check(shared->box_refs==0&&shared->as.array_value->count==1,"shared shell keeps its independent credit/value");
check(r->as.array_value->count==2,"shared shell push result");drop(r);
JytValue *zero=jyt_llvm_int_value(0);
r=jyt_llvm_json_put_value_take_receiver(jyt_llvm_box_retain(shared),zero,text);
check(shared->box_refs==0&&shared->as.array_value->values[0].kind==JYT_INT,"put shared shell unchanged");equal(r->as.array_value->values[0],*text,"put shared shell result");drop(r);
r=CALL_SNAPSHOT(shared,text);check(r->as.array_value->values[0].as.array_value->count==1&&r->as.array_value->values[1].as.array_value->count==2,"local snapshot survives consuming successor");drop(r);
r=CALL_SELF(shared);check(r->as.array_value->count==2&&r->as.array_value->values[1].as.array_value->count==1,"local self-input observes original value");drop(r);
r=CALL_INTERVENING(shared);check(r->as.array_value->count==2&&r->as.array_value->values[1].as.array_value->count==1,"intervening cell read prevents early take");drop(r);
for(int take=0;take<2;take++){
 JytValue choose=jyt_bool(take);
 r=CALL_LIVE_BRANCH(shared,text,&choose);
 check(r&&r->kind==JYT_ARRAY&&r->as.array_value->count==2,"branch result shape");
 JytValue original=r->as.array_value->values[0],successor=r->as.array_value->values[1];
 check(shared->as.array_value->count==1&&original.as.array_value->count==1,"original receiver live across either branch");
 check(successor.kind==JYT_ARRAY&&successor.as.array_value->count==2,"branch successor survives local cell cleanup");
 equal(successor.as.array_value->values[1],take?*text:*shared,"branch-specific live operand preserved");
 JytValue retained=jyt_value_clone(successor);drop(r);
 check(retained.as.array_value->count==2,"branch retained result independent of returned aggregate");
 jyt_value_release(retained);
 r=CALL_INDEX_BRANCH_LOOP(shared,text,&choose);
 equal(r->as.array_value->values[0],*shared,"branch loop retains original receiver");
 JytValue branch_loop=r->as.array_value->values[1];
 check(branch_loop.kind==JYT_ARRAY&&branch_loop.as.array_value->count==3,"push/spread loop successor count");
 if(branch_loop.kind==JYT_ARRAY&&branch_loop.as.array_value->count==3){equal(branch_loop.as.array_value->values[1],*text,"first push/spread field");equal(branch_loop.as.array_value->values[2],*text,"second push/spread field");}
 drop(r);
 r=CALL_LIVE_REBIND(shared,text,&choose);
 equal(r->as.array_value->values[0],*shared,"snapshot survives rebinding and lexical shadow");
 JytValue rebound=r->as.array_value->values[1];
 check(rebound.kind==JYT_ARRAY&&rebound.as.array_value->count==(size_t)take,"branch-local shadow is distinct from outer cell");
 if(take)equal(rebound.as.array_value->values[0],*text,"shadow retains its own operand");
 drop(r);
 r=CALL_LIVE_TERMINATE(shared,text,&choose);
 JytValue carried=r->as.array_value->values[0];
 check(carried.kind==JYT_ARRAY&&carried.as.array_value->count==(size_t)(take?1:3),"return terminates before loop backedge");
 equal(r->as.array_value->values[1],*shared,"original remains live across loop return");
 if(!take){equal(carried.as.array_value->values[1],*text,"first loop field");equal(carried.as.array_value->values[2],*text,"second loop field");}
 drop(r);
}
r=CALL_INDEX_OPERANDS(shared,text);
equal(r->as.array_value->values[0],*shared,"operand analysis preserves original receiver");
JytValue indexed=r->as.array_value->values[1];
check(indexed.kind==JYT_ARRAY&&indexed.as.array_value->count==6,"indexed operand append count");
if(indexed.kind==JYT_ARRAY&&indexed.as.array_value->count==6){
 JytValue *fields=indexed.as.array_value->values;
 check(jyt_string_length(&fields[1])==5&&!memcmp(jyt_string_value_data(&fields[1]),"value",5),"literal spelling is data, not a binding use");
 equal(fields[2],*text,"same-spelled parameter remains its original value");
 check(fields[3].kind==JYT_INT&&fields[3].as.int_value==2,"scalar read before receiver update");
 check(fields[4].kind==JYT_BOOL&&fields[4].as.bool_value,"comparison operand preserved");
 check(fields[5].kind==JYT_INT&&fields[5].as.int_value==5,"borrowed length observes pre-update receiver");
}
drop(r);
r=CALL_INDEX_COMPUTED(shared,text);
equal(r->as.array_value->values[0],*shared,"computed callee observes retained receiver");
JytValue computed=r->as.array_value->values[1];
check(computed.kind==JYT_ARRAY&&computed.as.array_value->count==2,"computed call append shape");
if(computed.kind==JYT_ARRAY&&computed.as.array_value->count==2)equal(computed.as.array_value->values[1],*text,"computed callback operand retained");
drop(r);
fault(list,text,5,"empty computed receiver");
for(int n=64;n<=128;n*=2){JytValue *count=jyt_llvm_int_value(n);unsigned long long copies=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPIES),bytes=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPY_BYTES);r=CALL_PUT_LOOP(shared,zero,text,count);copies=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPIES)-copies;bytes=jyt_alloc_shard_total(JYT_SHARD_DEEP_COPY_BYTES)-bytes;equal(r->as.array_value->values[0],*text,"put loop field");check(shared->as.array_value->values[0].kind==JYT_INT,"put loop original");fprintf(stderr,"PUT_SCALE n=%d copies=%llu bytes=%llu\n",n,copies,bytes);drop(r);drop(count);}
 for(int n=0;n<20;n++){shared_fault(shared,zero,borrow,0);shared_fault(shared,zero,borrow,1);}drop(shared);drop(zero);
/* Put's borrowed receiver/key peeks remain valid under a transferred shell.
 * The result must own ordinary storage, never the opaque borrowed handle. */
JytValue map=jyt_json_empty_object(),position=jyt_string("counted long opaque key");
JytValue *receiver=jyt_llvm_box_value(hey_compiler_node_borrow_handle_create(jyt_value_clone(map),&map));
JytValue *key=jyt_llvm_box_value(hey_compiler_node_borrow_handle_create(jyt_value_clone(position),&position));
r=jyt_llvm_json_put_value_take_receiver(receiver,key,text);
check(jyt_json_object_count(map.as.json_value)==0,"opaque receiver snapshot");
JytValue found=jyt_json_get_borrowed(r,&position);equal(found,*text,"opaque key and receiver materialize ordinary result");jyt_value_release(found);drop(r);drop(key);jyt_value_release(map);jyt_value_release(position);
 drop(list);drop(borrow);drop(big);drop(text);for(int i=0;i<5;i++)drop(invalid[i]);jyt_runtime_shutdown();check(push_sds_born==push_sds_dead,"all SDS retired");check(push_big_born==push_big_dead,"all BigInts retired");printf("push %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",push_sds_born,push_sds_dead,push_big_born,push_big_dead);return failed?91:0;}
