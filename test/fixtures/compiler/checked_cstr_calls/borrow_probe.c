#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern long gate_direct(JytValue *);
extern long gate_borrow_after(JytValue *);
int main(int argc, char **argv) {
 if(argc!=3)return 90;
 jyt_runtime_init();
 int bad=!strcmp(argv[2],"nul");
 JytValue field=jyt_string_from_range(bad?"a\0b":"borrowed",bad?3:8);
 JytValue owner=jyt_string("owner");
 JytValue handle=hey_compiler_node_borrow_handle_create(owner,&field);
 JytValue *input=jyt_llvm_value_clone_ptr(&handle);
 jyt_value_release(handle);
 int stale=!strcmp(argv[2],"stale");
 if(stale){JytValue ended=hey_compiler_node_borrow_handle_end(*input);jyt_value_release(ended);}
 int before=hey_runtime_error_probe_begin();
 long result=!strcmp(argv[1],"later")?gate_borrow_after(input):gate_direct(input);
 int error=hey_runtime_error_probe_end(before);
 if(input->kind!=HEY_COMPILER_NODE_BORROW)return 91;
 JytValue viewed=hey_compiler_node_borrow_peek(*input);
 int should_live=!stale&&(bad||strcmp(argv[1],"later"));
 if((viewed.kind==JYT_STRING)!=should_live)return 92;
 if(bad?(result!=0||!error):(result!=(!strcmp(argv[1],"later")?66:41)||error))return 93;
 jyt_llvm_release_value_ptr(input);jyt_value_release(field);
 JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);
 printf("BORROW PASS\nLEDGER %s\n",json);free(json);jyt_value_release(stats);
 jyt_runtime_shutdown();return 0;
}
