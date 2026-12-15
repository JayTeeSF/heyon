#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>
#include <limits.h>
#define S(s) hey_string_from_range((s),sizeof(s)-1)
#define CHECK(c) do {if(!(c)) {fprintf(stderr,"FAIL %s line=%d\n",argv[1],__LINE__);return 21;}}while(0)
static int equal(HeyValue v,const char *s,size_t n){return v.kind==HEY_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.str.data,s,n));}
/* One strict numeric parse in returning mode: its exact answer and the exact diagnostics it raised, in order. */
static int numeric(HeyValue v,long answer,const char *first,const char *second){
 int errors=0;HeyValue last=hey_nil();
 if(v.kind!=HEY_INT||v.as.int_value!=answer){hey_value_release(v);return 0;}
 hey_value_release(v);errors=hey_runtime_error_count();
 last=hey_runtime_last_error_value();
 const char *want=second?second:first;int ok=errors==(first?1:0)+(second?1:0)&&(!want||(last.kind==HEY_STRING&&last.as.str.length==strlen(want)&&!memcmp(last.as.str.data,want,strlen(want))));
 hey_value_release(last);hey_runtime_clear_error();return ok;
}
int main(int argc,char **argv){
 if(argc!=2)return 64;hey_runtime_init();HeyValue v=hey_nil();
 if(!strcmp(argv[1],"repeat")) v=hey_text_repeat_builtin(S("a\0b"),hey_int(2));
 else if(!strcmp(argv[1],"multiply")) v=hey_mul(S("a\0b"),hey_int(2));
 else if(!strcmp(argv[1],"pad_left")) v=hey_text_pad_left_builtin(S("a\0b"),hey_int(4),S("0"));
 else if(!strcmp(argv[1],"pad_right")) v=hey_text_pad_right_builtin(S("a\0b"),hey_int(4),S("0"));
 else if(!strcmp(argv[1],"pad_nul_fill")) v=hey_text_pad_left_builtin(S("ab"),hey_int(3),S("\0Z"));
 else if(!strcmp(argv[1],"truncate")) v=hey_text_truncate_builtin(S("ab\0cdef"),hey_int(5),S(".\0"));
 else if(!strcmp(argv[1],"chomp")) v=hey_text_chomp_builtin(S("a\0b\r\n"));
 else if(!strcmp(argv[1],"strip_prefix")) v=hey_text_strip_prefix_builtin(S("a\0bc"),S("a\0"));
 else if(!strcmp(argv[1],"strip_suffix")) v=hey_text_strip_suffix_builtin(S("ab\0c"),S("\0c"));
 else if(!strcmp(argv[1],"replace_nul")) v=hey_text_replace_builtin(S("a\0b"),S("\0"),S("Z"));
 else if(!strcmp(argv[1],"words")) {v=hey_text_words_builtin(S("a\0b c"));HeyValue n=hey_json_len(hey_value_clone(v));CHECK(n.kind==HEY_INT&&n.as.int_value==3);for(int i=0;i<3;i++){HeyValue part=hey_json_get(hey_value_clone(v),hey_int(i));CHECK(equal(part,i==0?"a":i==1?"b":"c",1));hey_value_release(part);}goto done;}
 else if(!strcmp(argv[1],"surround")) v=hey_text_surround_builtin(S("a\0b"),S("[\0"),S("\0]"));
 else if(!strcmp(argv[1],"int_token")) {v=hey_text_int_token_builtin(S("12\0x"));CHECK(v.kind==HEY_BOOL&&!v.as.bool_value);goto done;}
 else if(!strcmp(argv[1],"parse_result")) {v=hey_text_parse_int_result_builtin(S("12\0x"),S("bad\0input"));HeyValue okay=hey_json_get(hey_value_clone(v),S("ok"));CHECK(okay.kind==HEY_BOOL&&!okay.as.bool_value);HeyValue err=hey_json_get(hey_value_clone(v),S("error"));CHECK(equal(err,"bad\0input",9));hey_value_release(err);goto done;}
 else if(!strcmp(argv[1],"format")) {HeyValue map=hey_json_put(hey_json_empty_object(),S("k\0z"),S("v\0w"));v=hey_text_format_builtin(S("A\0{k\0z}"),map);}
 else if(!strcmp(argv[1],"format_missing")) v=hey_text_format_builtin(S("A\0{k\0z}"),hey_json_empty_object());
 else if(!strcmp(argv[1],"indent")) v=hey_text_indent_builtin(S("a\0b\nc\0d\n"),S(".\0"));
 else if(!strcmp(argv[1],"dedent")) v=hey_text_dedent_marker_builtin(S(".\0a\0b\n.\0c"),S(".\0"));
 else if(!strcmp(argv[1],"repeat_zero")) v=hey_text_repeat_builtin(S("a\0b"),hey_int(-1));
 else if(!strcmp(argv[1],"chomp_cr")) v=hey_text_chomp_builtin(S("ab\r\n"));
 else if(!strcmp(argv[1],"repeat_empty")) v=hey_text_repeat_builtin(S(""),hey_int(LONG_MAX));
 else if(!strcmp(argv[1],"suffix_mismatch")) v=hey_text_strip_suffix_builtin(S("ab\0c"),S("\0d"));
 else if(!strcmp(argv[1],"alias")){HeyValue input=S("a\0b");v=hey_text_repeat_builtin(hey_value_clone(input),hey_int(2));CHECK(equal(input,"a\0b",3));hey_value_release(input);}
 else if(!strcmp(argv[1],"repeat_domain")){hey_runtime_set_count_errors(1);int before=hey_runtime_error_count();v=hey_text_repeat_builtin(hey_int(7),hey_int(2));CHECK(hey_runtime_error_count()==before+1&&equal(v,"",0));hey_runtime_clear_error();goto done;}
 else if(!strcmp(argv[1],"overflow")){hey_runtime_set_count_errors(1);int before=hey_runtime_error_count();v=hey_text_repeat_builtin(S("abc"),hey_int(LONG_MAX));CHECK(hey_runtime_error_count()==before+1&&equal(v,"",0));hey_runtime_clear_error();goto done;}
 else if(!strcmp(argv[1],"strict_numbers")){
  const char *wide="parse_fixed found a value outside the 64-bit range",*bad="parse_fixed found invalid fixed-point text",*excess="parse_fixed has too many fractional digits for scale";
  const char *int_wide="parse_int found an integer outside the 64-bit range",*int_bad="parse_int found invalid integer text";
  hey_runtime_set_count_errors(1);hey_runtime_clear_error();
  CHECK(hey_runtime_error_count()==0);
  CHECK(numeric(hey_parse_fixed_builtin(S("9223372036854775807"),hey_int(0)),LONG_MAX,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("-9223372036854775808"),hey_int(0)),LONG_MIN,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("922337203685477580.7"),hey_int(1)),LONG_MAX,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("-922337203685477580.8"),hey_int(1)),LONG_MIN,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S(" +1.5 "),hey_int(2)),150,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("-0.05"),hey_int(2)),-5,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("12."),hey_int(2)),1200,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("7"),hey_int(9)),7000000000L,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("0.000000001"),hey_int(9)),1,NULL,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("9223372036854775808"),hey_int(0)),0,wide,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("-9223372036854775809"),hey_int(0)),0,wide,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("922337203685477580.8"),hey_int(1)),0,wide,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("-922337203685477580.9"),hey_int(1)),0,wide,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("99999999999999999999999"),hey_int(0)),0,wide,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("9223372036854775807"),hey_int(9)),0,wide,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("99999999999999999999x"),hey_int(0)),0,bad,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("1\0x"),hey_int(0)),1,bad,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("1.5\0"),hey_int(1)),15,bad,NULL));
  CHECK(numeric(hey_parse_fixed_builtin(S("1.234"),hey_int(2)),123,excess,bad));
  CHECK(numeric(hey_parse_fixed_builtin(S(".5"),hey_int(1)),5,bad,NULL));
  CHECK(numeric(hey_parse_int_builtin(S("9223372036854775807")),LONG_MAX,NULL,NULL));
  CHECK(numeric(hey_parse_int_builtin(S("-9223372036854775808")),LONG_MIN,NULL,NULL));
  CHECK(numeric(hey_parse_int_builtin(S("9223372036854775808")),0,int_wide,NULL));
  CHECK(numeric(hey_parse_int_builtin(S("12\0x")),0,int_bad,NULL));
  CHECK(numeric(hey_parse_int_builtin(S("12\0")),0,int_bad,NULL));
  CHECK(hey_runtime_error_count()==0);
  goto done;}
 else return 64;
 const char *expected=NULL;size_t length=0;
#define E(name,s) if(!strcmp(argv[1],name)){expected=(s);length=sizeof(s)-1;}
 E("repeat","a\0ba\0b") E("multiply","a\0ba\0b") E("pad_left","0a\0b") E("pad_right","a\0b0") E("pad_nul_fill","\0Zab") E("truncate","ab\0.\0") E("chomp","a\0b") E("strip_prefix","bc") E("strip_suffix","ab") E("replace_nul","aZb") E("surround","[\0a\0b\0]") E("format","A\0v\0w") E("format_missing","A\0{k\0z}") E("indent",".\0a\0b\n.\0c\0d\n") E("dedent","a\0b\nc") E("repeat_zero","") E("chomp_cr","ab")
 E("repeat_empty","") E("suffix_mismatch","ab\0c") E("alias","a\0ba\0b")
 CHECK(expected&&equal(v,expected,length));
done:hey_value_release(v);hey_runtime_shutdown();puts("PASS");return 0;
}
