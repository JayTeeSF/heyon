#include "jyt_runtime.h"
#include <stdio.h>
int http_ingress_probe(const char *,const char *);
int main(int argc,char **argv){if(argc!=3)return 64;jyt_runtime_init();int rc=http_ingress_probe(argv[1],argv[2]);jyt_runtime_shutdown();if(!rc)puts("PASS");return rc;}
