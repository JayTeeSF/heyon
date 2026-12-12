#include "jyt_runtime.h"
#include "jyt_str.h"
#include <string.h>
extern JytStr CELL_REPLACE(JytStr,JytStr);
extern JytStr CELL_SNAPSHOT(JytStr,JytStr);
extern JytStr CELL_SELF(JytStr);
extern JytStr CELL_LOOP(int64_t,JytStr,JytStr);
extern JytStr CELL_BRANCH(int64_t,JytStr,JytStr);
extern JytStr CELL_LOOP_SNAPSHOT(int64_t,JytStr,JytStr);
extern JytStr CELL_PARAMETER(JytStr,JytStr);
extern JytStr CELL_LOCAL(int64_t,JytStr,JytStr);
extern JytStr CELL_MANY(JytStr,JytStr);
extern JytStr CELL_EARLY(int64_t,JytStr,JytStr);
extern JytStr CELL_UNTIL(int64_t,JytStr,JytStr);
extern JytStr CELL_FAILURE(int64_t,JytStr,JytStr);
extern JytStr CELL_ABI_LOOP(int64_t,JytStr);
extern JytStr CELL_ABI_SNAPSHOT(int64_t,JytStr);
extern JytStr CELL_ABI_APPEND(int64_t,JytStr,JytStr);
static int64_t exercise(void) {
  const unsigned lengths[]={0,1,12,13,97};
  for(int n=0;n<100;n++)for(int mode=0;mode<3;mode++)for(int k=0;k<5;k++)for(int fn=0;fn<3;fn++) {
    char before[97],after[97],expected[97];
    for(int i=0;i<97;i++){before[i]=(char)('a'+i%26);after[i]=(char)('A'+i%26);}
    if(lengths[k]>2){before[2]=0;after[2]=0;}
    memcpy(expected,fn==0?after:before,lengths[k]);
    JytStr source=mode==0?jyt_str_borrow_bytes(before,lengths[k]):jyt_str_from_bytes(before,lengths[k]);
    JytStr next=mode==0?jyt_str_borrow_bytes(after,lengths[k]):jyt_str_from_bytes(after,lengths[k]);
    JytStr alias=mode==2?jyt_str_to_owned(&source):jyt_str_empty();
    JytStr result=fn==0?CELL_REPLACE(source,next):fn==1?CELL_SNAPSHOT(source,next):CELL_SELF(source);
    jyt_str_release(&source);jyt_str_release(&next);jyt_str_release(&alias);
    memset(before,127,sizeof before);memset(after,127,sizeof after);
    if(jyt_str_length(&result)!=lengths[k]||memcmp(jyt_str_data(&result),expected,lengths[k]))return 3;
    if(lengths[k]>12&&(jyt_str_class(&result)!=JYT_STR_OWNED||jyt_sds_refs(jyt_str_data(&result))!=1))return 4;
    jyt_str_release(&result);
  }
  JytStr(*loops[])(int64_t,JytStr,JytStr)={CELL_LOOP,CELL_BRANCH,CELL_LOOP_SNAPSHOT,CELL_LOCAL,CELL_EARLY,CELL_UNTIL,CELL_FAILURE};
  for(int n=0;n<100;n++)for(int k=0;k<5;k++)for(int flag=0;flag<2;flag++)for(int fn=0;fn<7;fn++) {
    char a[97],b[97],expected[97];memset(a,97,sizeof a);memset(b,98,sizeof b);if(lengths[k]>2){a[2]=0;b[2]=0;}
    int changed=(fn<2||fn==4||fn==6)?flag:fn==5?!flag:0;memcpy(expected,changed?b:a,lengths[k]);
    JytStr left=jyt_str_from_bytes(a,lengths[k]),right=jyt_str_from_bytes(b,lengths[k]);
    JytStr result=loops[fn](flag,left,right);jyt_str_release(&left);jyt_str_release(&right);
    if(jyt_str_length(&result)!=lengths[k]||memcmp(jyt_str_data(&result),expected,lengths[k]))return 5;
    if(lengths[k]>12&&jyt_sds_refs(jyt_str_data(&result))!=1)return 6;
    jyt_str_release(&result);
  }
for(int n=0;n<100;n++)for(int k=0;k<5;k++) {
  char a[97],b[97],expected[388];memset(a,97,sizeof a);memset(b,98,sizeof b);if(lengths[k]>2){a[2]=0;b[2]=0;}
  memcpy(expected,a,lengths[k]);for(int j=1;j<4;j++)memcpy(expected+j*lengths[k],b,lengths[k]);
  JytStr source=jyt_str_from_bytes(a,lengths[k]),next=jyt_str_from_bytes(b,lengths[k]);
  JytStr result=CELL_MANY(source,next);jyt_str_release(&source);jyt_str_release(&next);
  if(jyt_str_length(&result)!=4*lengths[k]||memcmp(jyt_str_data(&result),expected,4*lengths[k]))return 8;
  if(jyt_str_length(&result)>12&&jyt_sds_refs(jyt_str_data(&result))!=1)return 9;
  jyt_str_release(&result);
}
/* An unannotated public String result requires ABI boxing. Both the mutable
 * cell's transferred credit and the independent snapshot must survive that
 * rewrite, including the zero-iteration continuation. */
const char abi_input[]="original\0long string alias";
for(int flag=0;flag<2;flag++)for(int keep=0;keep<2;keep++) {
  JytStr input=jyt_str_from_bytes(abi_input,sizeof abi_input-1);
  JytStr alias=jyt_str_to_owned(&input);
  JytStr result=keep?CELL_ABI_SNAPSHOT(flag,input):CELL_ABI_LOOP(flag,input);
  const char *expected=flag&&!keep?"replacement longer than inline":abi_input;
  size_t expected_len=flag&&!keep?strlen(expected):sizeof abi_input-1;
  jyt_str_release(&input);
  if(jyt_str_length(&result)!=expected_len||memcmp(jyt_str_data(&result),expected,expected_len))return 10;
  if(jyt_str_length(&alias)!=sizeof abi_input-1||memcmp(jyt_str_data(&alias),abi_input,sizeof abi_input-1))return 11;
  jyt_str_release(&alias);jyt_str_release(&result);
}
/* Append consumes its left SSA credit before the boxed factory call. Both the
 * failure continuation and the loop backedge must see that transfer. */
for(int flag=0;flag<2;flag++) {
  JytStr input=jyt_str_from_bytes(abi_input,sizeof abi_input-1);
  JytStr alias=jyt_str_to_owned(&input);
  JytStr piece=jyt_str_borrow_bytes("piece\0suffix",12);
  JytStr result=CELL_ABI_APPEND(flag,input,piece);
  const char *expected=flag?"replacement longer than inline":abi_input;
  size_t expected_len=flag?strlen(expected):sizeof abi_input-1;
  jyt_str_release(&input);
  if(jyt_str_length(&result)!=expected_len||memcmp(jyt_str_data(&result),expected,expected_len))return 12;
  if(jyt_str_length(&alias)!=sizeof abi_input-1||memcmp(jyt_str_data(&alias),abi_input,sizeof abi_input-1))return 13;
  jyt_str_release(&alias);jyt_str_release(&result);
}
JytStr source=jyt_str_from_bytes("source thirteen",15),next=jyt_str_from_bytes("replacement length",18);
  JytStr replaced=CELL_PARAMETER(source,next);jyt_str_release(&source);jyt_str_release(&next);
  if(jyt_str_length(&replaced)!=18||memcmp(jyt_str_data(&replaced),"replacement length",18))return 7;
  jyt_str_release(&replaced);
  return 0;
}

int main(void){jyt_runtime_init();int status=(int)jyt_runtime_run_entry(exercise);jyt_runtime_shutdown();return status;}
