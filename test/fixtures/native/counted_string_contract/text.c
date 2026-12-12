#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>
#include <limits.h>
#define S(s) jyt_string_from_range((s),sizeof(s)-1)
#define CHECK(c) do {if(!(c)) {fprintf(stderr,"FAIL %s line=%d\n",argv[1],__LINE__);return 21;}}while(0)
static int equal(JytValue v,const char *s,size_t n){return v.kind==JYT_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.str.data,s,n));}
/* One strict numeric parse in returning mode: its exact answer and the exact diagnostics it raised, in order. */
static int numeric(JytValue v,long answer,const char *first,const char *second){
 int errors=0;JytValue last=jyt_nil();
 if(v.kind!=JYT_INT||v.as.int_value!=answer){jyt_value_release(v);return 0;}
 jyt_value_release(v);errors=jyt_runtime_error_count();
 last=hey_runtime_last_error_value();
 const char *want=second?second:first;int ok=errors==(first?1:0)+(second?1:0)&&(!want||(last.kind==JYT_STRING&&last.as.str.length==strlen(want)&&!memcmp(last.as.str.data,want,strlen(want))));
 jyt_value_release(last);jyt_runtime_clear_error();return ok;
}
int main(int argc,char **argv){
 if(argc!=2)return 64;jyt_runtime_init();JytValue v=jyt_nil();
 if(!strcmp(argv[1],"repeat")) v=hey_text_repeat_builtin(S("a\0b"),jyt_int(2));
 else if(!strcmp(argv[1],"multiply")) v=jyt_mul(S("a\0b"),jyt_int(2));
 else if(!strcmp(argv[1],"pad_left")) v=hey_text_pad_left_builtin(S("a\0b"),jyt_int(4),S("0"));
 else if(!strcmp(argv[1],"pad_right")) v=hey_text_pad_right_builtin(S("a\0b"),jyt_int(4),S("0"));
 else if(!strcmp(argv[1],"pad_nul_fill")) v=hey_text_pad_left_builtin(S("ab"),jyt_int(3),S("\0Z"));
 else if(!strcmp(argv[1],"truncate")) v=hey_text_truncate_builtin(S("ab\0cdef"),jyt_int(5),S(".\0"));
 else if(!strcmp(argv[1],"chomp")) v=hey_text_chomp_builtin(S("a\0b\r\n"));
 else if(!strcmp(argv[1],"strip_prefix")) v=hey_text_strip_prefix_builtin(S("a\0bc"),S("a\0"));
 else if(!strcmp(argv[1],"strip_suffix")) v=hey_text_strip_suffix_builtin(S("ab\0c"),S("\0c"));
 else if(!strcmp(argv[1],"replace_nul")) v=hey_text_replace_builtin(S("a\0b"),S("\0"),S("Z"));
 else if(!strcmp(argv[1],"words")) {v=hey_text_words_builtin(S("a\0b c"));JytValue n=jyt_json_len(jyt_value_clone(v));CHECK(n.kind==JYT_INT&&n.as.int_value==3);for(int i=0;i<3;i++){JytValue part=jyt_json_get(jyt_value_clone(v),jyt_int(i));CHECK(equal(part,i==0?"a":i==1?"b":"c",1));jyt_value_release(part);}goto done;}
 else if(!strcmp(argv[1],"surround")) v=hey_text_surround_builtin(S("a\0b"),S("[\0"),S("\0]"));
 else if(!strcmp(argv[1],"int_token")) {v=hey_text_int_token_builtin(S("12\0x"));CHECK(v.kind==JYT_BOOL&&!v.as.bool_value);goto done;}
 else if(!strcmp(argv[1],"parse_result")) {v=hey_text_parse_int_result_builtin(S("12\0x"),S("bad\0input"));JytValue okay=jyt_json_get(jyt_value_clone(v),S("ok"));CHECK(okay.kind==JYT_BOOL&&!okay.as.bool_value);JytValue err=jyt_json_get(jyt_value_clone(v),S("error"));CHECK(equal(err,"bad\0input",9));jyt_value_release(err);goto done;}
 else if(!strcmp(argv[1],"format")) {JytValue map=jyt_json_put(jyt_json_empty_object(),S("k\0z"),S("v\0w"));v=hey_text_format_builtin(S("A\0{k\0z}"),map);}
 else if(!strcmp(argv[1],"format_missing")) v=hey_text_format_builtin(S("A\0{k\0z}"),jyt_json_empty_object());
 else if(!strcmp(argv[1],"indent")) v=hey_text_indent_builtin(S("a\0b\nc\0d\n"),S(".\0"));
 else if(!strcmp(argv[1],"dedent")) v=hey_text_dedent_marker_builtin(S(".\0a\0b\n.\0c"),S(".\0"));
 else if(!strcmp(argv[1],"repeat_zero")) v=hey_text_repeat_builtin(S("a\0b"),jyt_int(-1));
 else if(!strcmp(argv[1],"chomp_cr")) v=hey_text_chomp_builtin(S("ab\r\n"));
 else if(!strcmp(argv[1],"repeat_empty")) v=hey_text_repeat_builtin(S(""),jyt_int(LONG_MAX));
 else if(!strcmp(argv[1],"suffix_mismatch")) v=hey_text_strip_suffix_builtin(S("ab\0c"),S("\0d"));
 else if(!strcmp(argv[1],"alias")){JytValue input=S("a\0b");v=hey_text_repeat_builtin(jyt_value_clone(input),jyt_int(2));CHECK(equal(input,"a\0b",3));jyt_value_release(input);}
 else if(!strcmp(argv[1],"repeat_domain")){hey_runtime_set_count_errors(1);int before=jyt_runtime_error_count();v=hey_text_repeat_builtin(jyt_int(7),jyt_int(2));CHECK(jyt_runtime_error_count()==before+1&&equal(v,"",0));jyt_runtime_clear_error();goto done;}
 else if(!strcmp(argv[1],"overflow")){hey_runtime_set_count_errors(1);int before=jyt_runtime_error_count();v=hey_text_repeat_builtin(S("abc"),jyt_int(LONG_MAX));CHECK(jyt_runtime_error_count()==before+1&&equal(v,"",0));jyt_runtime_clear_error();goto done;}
 else if(!strcmp(argv[1],"strict_numbers")){
  const char *wide="parse_fixed found a value outside the 64-bit range",*bad="parse_fixed found invalid fixed-point text",*excess="parse_fixed has too many fractional digits for scale";
  const char *int_wide="parse_int found an integer outside the 64-bit range",*int_bad="parse_int found invalid integer text";
  hey_runtime_set_count_errors(1);jyt_runtime_clear_error();
  CHECK(jyt_runtime_error_count()==0);
  CHECK(numeric(jyt_parse_fixed_builtin(S("9223372036854775807"),jyt_int(0)),LONG_MAX,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("-9223372036854775808"),jyt_int(0)),LONG_MIN,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("922337203685477580.7"),jyt_int(1)),LONG_MAX,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("-922337203685477580.8"),jyt_int(1)),LONG_MIN,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S(" +1.5 "),jyt_int(2)),150,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("-0.05"),jyt_int(2)),-5,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("12."),jyt_int(2)),1200,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("7"),jyt_int(9)),7000000000L,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("0.000000001"),jyt_int(9)),1,NULL,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("9223372036854775808"),jyt_int(0)),0,wide,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("-9223372036854775809"),jyt_int(0)),0,wide,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("922337203685477580.8"),jyt_int(1)),0,wide,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("-922337203685477580.9"),jyt_int(1)),0,wide,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("99999999999999999999999"),jyt_int(0)),0,wide,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("9223372036854775807"),jyt_int(9)),0,wide,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("99999999999999999999x"),jyt_int(0)),0,bad,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("1\0x"),jyt_int(0)),1,bad,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("1.5\0"),jyt_int(1)),15,bad,NULL));
  CHECK(numeric(jyt_parse_fixed_builtin(S("1.234"),jyt_int(2)),123,excess,bad));
  CHECK(numeric(jyt_parse_fixed_builtin(S(".5"),jyt_int(1)),5,bad,NULL));
  CHECK(numeric(jyt_parse_int_builtin(S("9223372036854775807")),LONG_MAX,NULL,NULL));
  CHECK(numeric(jyt_parse_int_builtin(S("-9223372036854775808")),LONG_MIN,NULL,NULL));
  CHECK(numeric(jyt_parse_int_builtin(S("9223372036854775808")),0,int_wide,NULL));
  CHECK(numeric(jyt_parse_int_builtin(S("12\0x")),0,int_bad,NULL));
  CHECK(numeric(jyt_parse_int_builtin(S("12\0")),0,int_bad,NULL));
  CHECK(jyt_runtime_error_count()==0);
  goto done;}
 else return 64;
 const char *expected=NULL;size_t length=0;
#define E(name,s) if(!strcmp(argv[1],name)){expected=(s);length=sizeof(s)-1;}
 E("repeat","a\0ba\0b") E("multiply","a\0ba\0b") E("pad_left","0a\0b") E("pad_right","a\0b0") E("pad_nul_fill","\0Zab") E("truncate","ab\0.\0") E("chomp","a\0b") E("strip_prefix","bc") E("strip_suffix","ab") E("replace_nul","aZb") E("surround","[\0a\0b\0]") E("format","A\0v\0w") E("format_missing","A\0{k\0z}") E("indent",".\0a\0b\n.\0c\0d\n") E("dedent","a\0b\nc") E("repeat_zero","") E("chomp_cr","ab")
 E("repeat_empty","") E("suffix_mismatch","ab\0c") E("alias","a\0ba\0b")
 CHECK(expected&&equal(v,expected,length));
done:jyt_value_release(v);jyt_runtime_shutdown();puts("PASS");return 0;
}
