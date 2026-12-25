#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern int gate_entry_fixture(int,char **);
int main(int argc,char **argv){
 if(argc!=3)return 90;int bad=!strcmp(argv[1],"nul"),recover=!strcmp(argv[2],"recovery");
 hey_runtime_init();volatile int error=0,jumped=0;HeyRuntimeRecovery recovery;
 if(recover)hey_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&HEY_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jumped=1;hey_runtime_recovery_pop(&recovery,1);}
 else{char *args[]={"entry",NULL};int result=gate_entry_fixture(1,args);if(result)return 91;if(recover)hey_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 HeyValue stats=hey_allocations_value();char *json=hey_value_to_owned_cstr(stats);
 printf("ERROR %d\nLEDGER %s\n",error,json);free(json);hey_value_release(stats);if(jumped)hey_runtime_shutdown();return error!=bad;
}
