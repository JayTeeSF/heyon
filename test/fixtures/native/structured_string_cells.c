#include "hey_runtime.h"
#include "hey_str.h"
#include <string.h>
extern HeyStr CELL_REPLACE(HeyStr,HeyStr);
extern HeyStr CELL_SNAPSHOT(HeyStr,HeyStr);
extern HeyStr CELL_SELF(HeyStr);
extern HeyStr CELL_LOOP(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_BRANCH(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_LOOP_SNAPSHOT(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_PARAMETER(HeyStr,HeyStr);
extern HeyStr CELL_LOCAL(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_MANY(HeyStr,HeyStr);
extern HeyStr CELL_EARLY(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_UNTIL(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_FAILURE(int64_t,HeyStr,HeyStr);
extern HeyStr CELL_ABI_LOOP(int64_t,HeyStr);
extern HeyStr CELL_ABI_SNAPSHOT(int64_t,HeyStr);
extern HeyStr CELL_ABI_APPEND(int64_t,HeyStr,HeyStr);
static int64_t exercise(void) {
  const unsigned lengths[]={0,1,12,13,97};
  for(int n=0;n<100;n++)for(int mode=0;mode<3;mode++)for(int k=0;k<5;k++)for(int fn=0;fn<3;fn++) {
    char before[97],after[97],expected[97];
    for(int i=0;i<97;i++){before[i]=(char)('a'+i%26);after[i]=(char)('A'+i%26);}
    if(lengths[k]>2){before[2]=0;after[2]=0;}
    memcpy(expected,fn==0?after:before,lengths[k]);
    HeyStr source=mode==0?hey_str_borrow_bytes(before,lengths[k]):hey_str_from_bytes(before,lengths[k]);
    HeyStr next=mode==0?hey_str_borrow_bytes(after,lengths[k]):hey_str_from_bytes(after,lengths[k]);
    HeyStr alias=mode==2?hey_str_to_owned(&source):hey_str_empty();
    HeyStr result=fn==0?CELL_REPLACE(source,next):fn==1?CELL_SNAPSHOT(source,next):CELL_SELF(source);
    hey_str_release(&source);hey_str_release(&next);hey_str_release(&alias);
    memset(before,127,sizeof before);memset(after,127,sizeof after);
    if(hey_str_length(&result)!=lengths[k]||memcmp(hey_str_data(&result),expected,lengths[k]))return 3;
    if(lengths[k]>12&&(hey_str_class(&result)!=HEY_STR_OWNED||hey_sds_refs(hey_str_data(&result))!=1))return 4;
    hey_str_release(&result);
  }
  HeyStr(*loops[])(int64_t,HeyStr,HeyStr)={CELL_LOOP,CELL_BRANCH,CELL_LOOP_SNAPSHOT,CELL_LOCAL,CELL_EARLY,CELL_UNTIL,CELL_FAILURE};
  for(int n=0;n<100;n++)for(int k=0;k<5;k++)for(int flag=0;flag<2;flag++)for(int fn=0;fn<7;fn++) {
    char a[97],b[97],expected[97];memset(a,97,sizeof a);memset(b,98,sizeof b);if(lengths[k]>2){a[2]=0;b[2]=0;}
    int changed=(fn<2||fn==4||fn==6)?flag:fn==5?!flag:0;memcpy(expected,changed?b:a,lengths[k]);
    HeyStr left=hey_str_from_bytes(a,lengths[k]),right=hey_str_from_bytes(b,lengths[k]);
    HeyStr result=loops[fn](flag,left,right);hey_str_release(&left);hey_str_release(&right);
    if(hey_str_length(&result)!=lengths[k]||memcmp(hey_str_data(&result),expected,lengths[k]))return 5;
    if(lengths[k]>12&&hey_sds_refs(hey_str_data(&result))!=1)return 6;
    hey_str_release(&result);
  }
for(int n=0;n<100;n++)for(int k=0;k<5;k++) {
  char a[97],b[97],expected[388];memset(a,97,sizeof a);memset(b,98,sizeof b);if(lengths[k]>2){a[2]=0;b[2]=0;}
  memcpy(expected,a,lengths[k]);for(int j=1;j<4;j++)memcpy(expected+j*lengths[k],b,lengths[k]);
  HeyStr source=hey_str_from_bytes(a,lengths[k]),next=hey_str_from_bytes(b,lengths[k]);
  HeyStr result=CELL_MANY(source,next);hey_str_release(&source);hey_str_release(&next);
  if(hey_str_length(&result)!=4*lengths[k]||memcmp(hey_str_data(&result),expected,4*lengths[k]))return 8;
  if(hey_str_length(&result)>12&&hey_sds_refs(hey_str_data(&result))!=1)return 9;
  hey_str_release(&result);
}
/* An unannotated public String result requires ABI boxing. Both the mutable
 * cell's transferred credit and the independent snapshot must survive that
 * rewrite, including the zero-iteration continuation. */
const char abi_input[]="original\0long string alias";
for(int flag=0;flag<2;flag++)for(int keep=0;keep<2;keep++) {
  HeyStr input=hey_str_from_bytes(abi_input,sizeof abi_input-1);
  HeyStr alias=hey_str_to_owned(&input);
  HeyStr result=keep?CELL_ABI_SNAPSHOT(flag,input):CELL_ABI_LOOP(flag,input);
  const char *expected=flag&&!keep?"replacement longer than inline":abi_input;
  size_t expected_len=flag&&!keep?strlen(expected):sizeof abi_input-1;
  hey_str_release(&input);
  if(hey_str_length(&result)!=expected_len||memcmp(hey_str_data(&result),expected,expected_len))return 10;
  if(hey_str_length(&alias)!=sizeof abi_input-1||memcmp(hey_str_data(&alias),abi_input,sizeof abi_input-1))return 11;
  hey_str_release(&alias);hey_str_release(&result);
}
/* Append consumes its left SSA credit before the boxed factory call. Both the
 * failure continuation and the loop backedge must see that transfer. */
for(int flag=0;flag<2;flag++) {
  HeyStr input=hey_str_from_bytes(abi_input,sizeof abi_input-1);
  HeyStr alias=hey_str_to_owned(&input);
  HeyStr piece=hey_str_borrow_bytes("piece\0suffix",12);
  HeyStr result=CELL_ABI_APPEND(flag,input,piece);
  const char *expected=flag?"replacement longer than inline":abi_input;
  size_t expected_len=flag?strlen(expected):sizeof abi_input-1;
  hey_str_release(&input);
  if(hey_str_length(&result)!=expected_len||memcmp(hey_str_data(&result),expected,expected_len))return 12;
  if(hey_str_length(&alias)!=sizeof abi_input-1||memcmp(hey_str_data(&alias),abi_input,sizeof abi_input-1))return 13;
  hey_str_release(&alias);hey_str_release(&result);
}
HeyStr source=hey_str_from_bytes("source thirteen",15),next=hey_str_from_bytes("replacement length",18);
  HeyStr replaced=CELL_PARAMETER(source,next);hey_str_release(&source);hey_str_release(&next);
  if(hey_str_length(&replaced)!=18||memcmp(hey_str_data(&replaced),"replacement length",18))return 7;
  hey_str_release(&replaced);
  return 0;
}

int main(void){hey_runtime_init();int status=(int)hey_runtime_run_entry(exercise);hey_runtime_shutdown();return status;}
