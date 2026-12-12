#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>
extern JytValue *hey_fn_AVLTree__empty(JytValue*),*hey_fn_AVLTree__length(JytValue*),*hey_fn_AVLTree__keys(JytValue*),*hey_fn_AVLTree__valid__(JytValue*);
extern JytValue *hey_fn_AVLTree__put(JytValue*,JytValue*,JytValue*),*hey_fn_AVLTree__delete(JytValue*,JytValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"AVL: %s\n",message);failed=1;}}
static JytValue *compare(JytValue **args,long count){check(count==2&&args[0]->kind==JYT_INT&&args[1]->kind==JYT_INT,"callback shape");long a=args[0]->as.int_value,b=args[1]->as.int_value;return jyt_llvm_int_value((a>b)-(a<b));}
static void length(JytValue *tree,long want){JytValue *v=hey_fn_AVLTree__length(tree);check(v&&v->kind==JYT_INT&&v->as.int_value==want,"persistent size");jyt_llvm_release_value_ptr(v);}
static void valid(JytValue *tree){JytValue *v=hey_fn_AVLTree__valid__(tree);check(v&&v->kind==JYT_BOOL&&v->as.bool_value,"height/balance invariant");jyt_llvm_release_value_ptr(v);}
int main(void){
 jyt_runtime_init();JytValue callback=jyt_callable_direct("native integer comparator",2,compare);JytValue *tree=hey_fn_AVLTree__empty(&callback);length(tree,0);
 for(long i=63;i>=0;i--){JytValue key=jyt_int(i),value=jyt_int(i*3);JytValue *next=hey_fn_AVLTree__put(tree,&key,&value);length(tree,63-i);jyt_llvm_release_value_ptr(tree);tree=next;valid(tree);}
 JytValue *snapshot=jyt_llvm_value_clone_ptr(tree);length(snapshot,64);
 for(long i=1;i<64;i+=2){JytValue key=jyt_int(i);JytValue *next=hey_fn_AVLTree__delete(tree,&key);jyt_llvm_release_value_ptr(tree);tree=next;valid(tree);length(snapshot,64);}
 length(tree,32);JytValue *keys=hey_fn_AVLTree__keys(tree);JytValue count=jyt_json_len(jyt_value_clone(*keys));check(keys&&keys->kind==JYT_ARRAY&&count.kind==JYT_INT&&count.as.int_value==32,"key count");jyt_value_release(count);
 for(long i=0;i<32;i++){JytValue *key=jyt_llvm_json_get_index_value(keys,i);check(key&&key->kind==JYT_INT&&key->as.int_value==i*2,"ordered indexed keys");jyt_llvm_release_value_ptr(key);}
 jyt_llvm_release_value_ptr(keys);jyt_llvm_release_value_ptr(tree);valid(snapshot);jyt_llvm_release_value_ptr(snapshot);jyt_value_release(callback);jyt_runtime_shutdown();puts(failed?"AVL FAIL":"AVL PASS inserts=64 deletes=32 aliases=preserved");return failed?91:0;
}
