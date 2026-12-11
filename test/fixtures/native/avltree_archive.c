#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>
extern HeyValue *hey_fn_AVLTree__empty(HeyValue*),*hey_fn_AVLTree__length(HeyValue*),*hey_fn_AVLTree__keys(HeyValue*),*hey_fn_AVLTree__valid__(HeyValue*);
extern HeyValue *hey_fn_AVLTree__put(HeyValue*,HeyValue*,HeyValue*),*hey_fn_AVLTree__delete(HeyValue*,HeyValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"AVL: %s\n",message);failed=1;}}
static HeyValue *compare(HeyValue **args,long count){check(count==2&&args[0]->kind==HEY_INT&&args[1]->kind==HEY_INT,"callback shape");long a=args[0]->as.int_value,b=args[1]->as.int_value;return hey_llvm_int_value((a>b)-(a<b));}
static void length(HeyValue *tree,long want){HeyValue *v=hey_fn_AVLTree__length(tree);check(v&&v->kind==HEY_INT&&v->as.int_value==want,"persistent size");hey_llvm_release_value_ptr(v);}
static void valid(HeyValue *tree){HeyValue *v=hey_fn_AVLTree__valid__(tree);check(v&&v->kind==HEY_BOOL&&v->as.bool_value,"height/balance invariant");hey_llvm_release_value_ptr(v);}
int main(void){
 hey_runtime_init();HeyValue callback=hey_callable_direct("native integer comparator",2,compare);HeyValue *tree=hey_fn_AVLTree__empty(&callback);length(tree,0);
 for(long i=63;i>=0;i--){HeyValue key=hey_int(i),value=hey_int(i*3);HeyValue *next=hey_fn_AVLTree__put(tree,&key,&value);length(tree,63-i);hey_llvm_release_value_ptr(tree);tree=next;valid(tree);}
 HeyValue *snapshot=hey_llvm_value_clone_ptr(tree);length(snapshot,64);
 for(long i=1;i<64;i+=2){HeyValue key=hey_int(i);HeyValue *next=hey_fn_AVLTree__delete(tree,&key);hey_llvm_release_value_ptr(tree);tree=next;valid(tree);length(snapshot,64);}
 length(tree,32);HeyValue *keys=hey_fn_AVLTree__keys(tree);HeyValue count=hey_json_len(hey_value_clone(*keys));check(keys&&keys->kind==HEY_ARRAY&&count.kind==HEY_INT&&count.as.int_value==32,"key count");hey_value_release(count);
 for(long i=0;i<32;i++){HeyValue *key=hey_llvm_json_get_index_value(keys,i);check(key&&key->kind==HEY_INT&&key->as.int_value==i*2,"ordered indexed keys");hey_llvm_release_value_ptr(key);}
 hey_llvm_release_value_ptr(keys);hey_llvm_release_value_ptr(tree);valid(snapshot);hey_llvm_release_value_ptr(snapshot);hey_value_release(callback);hey_runtime_shutdown();puts(failed?"AVL FAIL":"AVL PASS inserts=64 deletes=32 aliases=preserved");return failed?91:0;
}
