#include "../../../runtime/jyt_runtime_bundle.c"
static const char heap_text[]="owned\0String payload retained across mutation and unwind";
static const char expected_storage[]="compiler-node borrow cannot be stored in an array; promote it to owned first";
static const char expected_spread[]="merge expects two JSON objects or two JSON arrays";
static const char expected_immutable[]="generated compiler nodes are immutable; use the generated rewriter boundary";
static JytValue *prefix,*right,*key;
static JytValue borrow_owner,raw_field;
static char raw_bytes[97],raw_wanted[97];
static int operation,mode,continued;
static unsigned long cases;
static void expect(int ok,const char *why){if(!ok){fprintf(stderr,"owned mutation: %s\n",why);abort();}}
static JytValue text(void){return jyt_string_from_range(heap_text,sizeof heap_text-1);}
static JytValue big(void){uint64_t limbs[]={1,1};return jyt_big_make(limbs,2,0);}
static JytValue borrow(void){borrow_owner=text();return hey_compiler_node_borrow_handle_create(borrow_owner,&borrow_owner);}
static JytValue record(void){return jyt_json_put(jyt_json_empty_object(),jyt_string("field"),text());}
static JytValue list(void){return jyt_json_push(jyt_json_empty_array(),text());}
static JytValue value(int kind){switch(kind){case 0:return jyt_int(17);case 1:return jyt_bool(1);case 2:return jyt_float(1.5);case 3:return text();case 4:return big();case 5:return record();case 6:return list();case 7:return jyt_nil();case 8:{const unsigned char bytes[]={1,0,255,2};return jyt_bytes_from_parts(bytes,sizeof bytes);}default:return borrow();}}
static size_t refs(const JytValue *v){
 if(!v)return 0;
 switch(v->kind){case JYT_STRING:return jyt_str_class(&v->as.str)==JYT_STR_OWNED?jyt_sds_refs(jyt_string_value_data(v)):0;case JYT_ARRAY:return v->as.array_value?v->as.array_value->refs:0;case JYT_JSON:return hey_json_object_is_exact_node(v->as.json_value)?atomic_load_explicit(&hey_exact_node_storage(v->as.json_value)->exact_refs,memory_order_relaxed):v->as.json_value->refs;case JYT_BIGINT:return atomic_load_explicit(&v->as.bigint_value->refs,memory_order_relaxed);case JYT_BYTES:return v->as.bytes_value.backing?atomic_load_explicit(&v->as.bytes_value.backing->refs,memory_order_relaxed):0;case HEY_COMPILER_NODE_BORROW:{HeyCompilerNodeBorrowHandleSlot *s=hey_compiler_node_borrow_handle_slot(v);return s?s->refs:0;}default:return 0;}
}
static void text_is(const JytValue *v){expect(v&&v->kind==JYT_STRING&&jyt_string_value_length(v)==sizeof heap_text-1&&!memcmp(jyt_string_value_data(v),heap_text,sizeof heap_text-1),"counted String payload");}
static JytValue *field(JytValue *v,const char *name){expect(v&&v->kind==JYT_JSON,"record carrier");JytValue *r=jyt_json_find_value(v->as.json_value,name);expect(r!=NULL,"record field");return r;}
static int64_t mutate(void){
 void *slots[]={&prefix};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"v",1);JytValue *box=prefix;
 if(operation<=2){
  if(mode==0)prefix=jyt_llvm_json_put_value_owned(prefix,key,operation==1?prefix:right);
  else if(mode==1){JytValue item=operation==1?jyt_value_clone(*prefix):operation==2?raw_field:jyt_value_clone(*right);JytValue incoming=*prefix;jyt_box_store(prefix,jyt_nil());jyt_box_store(prefix,jyt_json_put(incoming,jyt_int(0),item));}
  else{JytValue *result=jyt_llvm_json_put_value(prefix,key,right);jyt_llvm_release_value_ptr(prefix);prefix=result;}
  if(operation==1){JytValue *v=&prefix->as.array_value->values[0];expect(v->kind==JYT_ARRAY&&v->as.array_value->count==1&&v->as.array_value->values[0].kind==JYT_NIL,"self indexed store snapshot");}
  else if(operation==2){memset(raw_bytes,'X',sizeof raw_bytes);JytValue *v=&prefix->as.array_value->values[0];expect(v->kind==JYT_STRING&&jyt_string_value_length(v)==sizeof raw_bytes&&!memcmp(jyt_string_value_data(v),raw_wanted,sizeof raw_wanted)&&jyt_str_class(&v->as.str)==JYT_STR_OWNED,"indexed borrowed String promotion");}
  else expect(jyt_value_equal_borrowed(prefix->as.array_value->values[0],*right),"indexed field identity");
 }else{
  JytValue *source=right;
  if(operation==3||operation==4)source=prefix;
  else if(operation==5)source=&prefix->as.array_value->values[0];
  else if(operation==6)source=field(prefix,"nested");
  prefix=jyt_llvm_json_spread_value_owned_take(prefix,source);
  if(operation==3){expect(prefix->kind==JYT_ARRAY&&prefix->as.array_value->count==6,"self List cardinality");text_is(&prefix->as.array_value->values[0]);expect(jyt_value_equal_borrowed(prefix->as.array_value->values[0],prefix->as.array_value->values[3]),"self List field snapshot");}
  else if(operation==4){expect(prefix->kind==JYT_JSON&&prefix->as.json_value->count==3,"self Map cardinality");text_is(field(prefix,"field"));}
  else if(operation==5){expect(prefix->kind==JYT_ARRAY&&prefix->as.array_value->count==3,"interior List cardinality");text_is(&prefix->as.array_value->values[1]);expect(prefix->as.array_value->values[2].kind==JYT_BIGINT,"interior List Int identity");}
  else if(operation==6){expect(prefix->kind==JYT_JSON&&prefix->as.json_value->count==2,"interior Map cardinality");text_is(field(prefix,"nested"));expect(field(prefix,"second")->kind==JYT_BIGINT,"interior Map Int identity");}
 }
 if(mode!=2)expect(prefix==box&&prefix->box_refs==0,"stable destination box header");
 continued++;jyt_frame_cleanup_pop(&frame);jyt_llvm_release_value_ptr(prefix);prefix=NULL;return 0;
}
static int64_t restored(void){JytValue *v=jyt_llvm_nil_value();jyt_llvm_release_value_ptr(v);return 0;}
static void run(int op,int call_mode,int kind,int alias){
 operation=op;mode=call_mode;continued=0;right=NULL;key=jyt_llvm_int_value(0);prefix=NULL;
 const char *diagnostic=NULL;
 if(op<=2){prefix=jyt_llvm_box_value(jyt_json_push(jyt_json_empty_array(),jyt_nil()));if(op==0){right=jyt_llvm_box_value(value(kind));if(kind==9)diagnostic=expected_storage;}if(op==2){memset(raw_bytes,'r',sizeof raw_bytes);raw_bytes[3]=0;memcpy(raw_wanted,raw_bytes,sizeof raw_bytes);raw_field=jyt_nil();raw_field.kind=JYT_STRING;raw_field.as.str=jyt_str_borrow_bytes(raw_bytes,sizeof raw_bytes);}}
 else if(op==3){JytValue v=jyt_json_push(list(),big());v=jyt_json_push(v,jyt_bool(1));prefix=jyt_llvm_box_value(v);}
 else if(op==4){JytValue v=jyt_json_put(record(),jyt_int(1),big());v=jyt_json_put(v,jyt_string("1"),jyt_bool(1));prefix=jyt_llvm_box_value(v);}
 else if(op==5){JytValue inner=jyt_json_push(list(),big());prefix=jyt_llvm_box_value(jyt_json_push(jyt_json_empty_array(),inner));}
 else if(op==6){JytValue inner=jyt_json_put(jyt_json_empty_object(),jyt_string("nested"),text());inner=jyt_json_put(inner,jyt_string("second"),big());prefix=jyt_llvm_box_value(jyt_json_put(jyt_json_empty_object(),jyt_string("nested"),inner));}
 else if(op==7){prefix=jyt_llvm_box_value(list());right=jyt_llvm_box_value(record());diagnostic=expected_spread;}
 else if(op==8){prefix=jyt_llvm_box_value(record());right=jyt_llvm_box_value(list());diagnostic=expected_spread;}
 else if(op==9){prefix=jyt_llvm_box_value(list());right=jyt_llvm_box_value(borrow());diagnostic=expected_spread;}
 else{JytValue fields[]={text(),jyt_int(1),text(),text()};prefix=jyt_llvm_box_value(hey_compiler_node_make_builtin(jyt_string("expr"),jyt_json_array_new_values(4,fields)));right=jyt_llvm_box_value(record());diagnostic=expected_immutable;}
 JytValue *kept=alias?jyt_llvm_value_clone_ptr(prefix):NULL;size_t before_right=refs(right);unsigned right_box=right?right->box_refs:0;JytFrameCleanup *before_frame=jyt_thread_errors.frames;int errors=jyt_thread_errors.count;
 int status=(int)jyt_runtime_run_entry(mutate);expect(status==(diagnostic?70:0),"managed status");expect(continued==(diagnostic?0:1),"first failure stops continuation");expect(jyt_thread_errors.frames==before_frame,"cleanup frame restoration");
 if(diagnostic){expect(jyt_thread_errors.count==errors+1&&jyt_runtime_last_failure_kind()==JYT_FAILURE_NATIVE&&!strcmp(jyt_runtime_last_error_message(),diagnostic),"exact first diagnostic");}
 expect(refs(right)==before_right&&(!right||right->box_refs==right_box),"borrowed source/field credit");
 if(right&&right->kind==HEY_COMPILER_NODE_BORROW)expect(jyt_sds_refs(jyt_string_value_data(&borrow_owner))==1,"borrow owner's String credit");
 if(kept){if(op<=2)expect(kept->as.array_value->count==1&&kept->as.array_value->values[0].kind==JYT_NIL,"indexed receiver alias");else if(op==3)expect(kept->as.array_value->count==3,"self List receiver alias");else if(op==4)expect(kept->as.json_value->count==3,"self Map receiver alias");else if(op==5)expect(kept->as.array_value->count==1&&kept->as.array_value->values[0].kind==JYT_ARRAY,"interior List receiver alias");else if(op==6)expect(kept->as.json_value->count==1&&field(kept,"nested")->kind==JYT_JSON,"interior Map receiver alias");else if(op==7||op==9)expect(kept->as.array_value->count==1,"failed List receiver alias");else if(op==8)expect(kept->as.json_value->count==1,"failed Map receiver alias");else expect(hey_json_object_is_exact_node(kept->as.json_value),"immutable receiver alias");}
 expect(jyt_runtime_run_entry(restored)==0,"next recovery entry");jyt_llvm_release_value_ptr(kept);jyt_llvm_release_value_ptr(right);jyt_llvm_release_value_ptr(key);jyt_runtime_clear_error();cases++;
}
int main(void){jyt_runtime_init();jyt_runtime_error_silence_push();for(int n=0;n<30;n++)for(int alias=0;alias<2;alias++){for(int m=0;m<3;m++)for(int kind=0;kind<10;kind++)run(0,m,kind,alias);run(1,0,0,alias);run(1,1,0,alias);run(2,1,0,alias);for(int op=3;op<=10;op++)run(op,0,0,alias);}jyt_runtime_error_silence_pop();jyt_runtime_shutdown();printf("owned mutations PASS cases=%lu\n",cases);return 0;}
