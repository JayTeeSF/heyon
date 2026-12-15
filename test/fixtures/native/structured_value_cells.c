#include "../../../runtime/hey_runtime_bundle.c"
#include "value_cell_symbols.h"
extern HeyValue *CELL_CHOOSE(int64_t,HeyValue *,HeyValue *);
extern HeyValue *CELL_SNAPSHOT(HeyValue *,HeyValue *);
extern HeyValue *CELL_SELF(HeyValue *);
extern HeyValue *CELL_TWICE(HeyValue *,HeyValue *,HeyValue *);
extern HeyValue *CELL_LOOP(int64_t,HeyValue *,HeyValue *);
extern HeyValue *CELL_LOOP_SNAPSHOT(int64_t,HeyValue *,HeyValue *);
extern HeyValue *CELL_LOCAL(int64_t,HeyValue *,HeyValue *);
extern HeyValue *CELL_EARLY(int64_t,HeyValue *,HeyValue *);
extern HeyValue *CELL_PARAMETER(HeyValue *,HeyValue *);
extern HeyValue *CELL_EFFECT(HeyValue *,HeyValue *);
static int failed;
static void expect(int ok,const char *why){if(!ok){fprintf(stderr,"Value cell: %s\n",why);failed=1;}}
static void answer(HeyValue *r,HeyValue *expected){expect(r&&r!=expected&&hey_value_equal_borrowed(*r,*expected),"tag/payload or independent box credit changed");hey_llvm_release_value_ptr(r);}
static int64_t exercise(void){
  const char text[]="long\0counted Value String";
  uint64_t limbs[]={1,1};
  HeyValue *values[]={hey_llvm_int_value(17),hey_llvm_bool_value(1),hey_llvm_box_value(hey_string_from_range(text,sizeof text-1)),hey_llvm_box_value(hey_json_from_cstr("{\"field\":[1,true,\"heap\"]}")),hey_llvm_box_value(hey_big_make(limbs,2,0))};
  for(int repeat=0;repeat<20;repeat++)for(int i=0;i<5;i++)for(int j=0;j<5;j++){
    HeyValue *a=values[i],*b=values[j],*c=values[(j+1)%5];
    answer(CELL_SNAPSHOT(a,b),a);answer(CELL_SELF(a),a);answer(CELL_TWICE(a,b,c),c);answer(CELL_PARAMETER(a,b),b);
    for(int flag=0;flag<2;flag++){
      answer(CELL_CHOOSE(flag,a,b),flag?b:a);answer(CELL_LOOP(flag,a,b),flag?b:a);
      answer(CELL_LOOP_SNAPSHOT(flag,a,b),a);answer(CELL_LOCAL(flag,a,b),a);answer(CELL_EARLY(flag,a,b),flag?b:a);
    }
  }
  answer(CELL_EFFECT(values[0],values[3]),values[3]);
  for(int i=0;i<5;i++)hey_llvm_release_value_ptr(values[i]);
  const size_t lengths[]={0,1,12,13,97};
  for(int borrowed=0;borrowed<2;borrowed++)for(int k=0;k<5;k++)for(int flag=0;flag<2;flag++){
    size_t n=lengths[k];char a[97],b[97],expected[97];memset(a,'a',sizeof a);memset(b,'b',sizeof b);if(n>2){a[2]=0;b[2]=0;}memcpy(expected,flag?b:a,n);
    HeyValue av=hey_nil(),bv=hey_nil();av.kind=bv.kind=HEY_STRING;av.as.str=borrowed?hey_str_borrow_bytes(a,n):hey_str_from_bytes(a,n);bv.as.str=borrowed?hey_str_borrow_bytes(b,n):hey_str_from_bytes(b,n);
    HeyValue *left=hey_llvm_box_value(av),*right=hey_llvm_box_value(bv);HeyValue *alias=hey_llvm_value_clone_ptr(left);
    HeyValue *result=CELL_CHOOSE(flag,left,right);hey_llvm_release_value_ptr(left);hey_llvm_release_value_ptr(right);hey_llvm_release_value_ptr(alias);memset(a,'X',sizeof a);memset(b,'Y',sizeof b);
    expect(result&&result->kind==HEY_STRING&&hey_string_value_length(result)==n&&!memcmp(hey_string_value_data(result),expected,n),"borrowed/owned counted String escape changed");
    if(n>12)expect(hey_sds_refs(hey_str_data(&result->as.str))==1,"String result leaked a backing credit");
    hey_llvm_release_value_ptr(result);
  }
  return failed?91:0;
}
int main(void){hey_runtime_init();int result=(int)hey_runtime_run_entry(exercise);hey_runtime_shutdown();puts(result?"Value cells FAIL":"Value cells PASS");return result;}
