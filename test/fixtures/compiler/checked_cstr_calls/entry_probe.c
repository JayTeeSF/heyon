#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern int gate_entry_fixture(int,char **);
int main(int argc,char **argv){
 if(argc!=3)return 90;int bad=!strcmp(argv[1],"nul"),recover=!strcmp(argv[2],"recovery");
 jyt_runtime_init();volatile int error=0,jumped=0;JytRuntimeRecovery recovery;
 if(recover)jyt_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jumped=1;jyt_runtime_recovery_pop(&recovery,1);}
 else{char *args[]={"entry",NULL};int result=gate_entry_fixture(1,args);if(result)return 91;if(recover)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);
 printf("ERROR %d\nLEDGER %s\n",error,json);free(json);jyt_value_release(stats);if(jumped)jyt_runtime_shutdown();return error!=bad;
}
