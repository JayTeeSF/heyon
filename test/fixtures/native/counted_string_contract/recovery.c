#include "jyt_runtime.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

static JytValue rejected(const char *mode, JytValue alias, JytValue bad_count) {
  if (!strcmp(mode,"find")) return hey_find_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"contains")) return hey_text_contains_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"starts")) return hey_starts_with_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"ends")) return hey_ends_with_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"split")) return jyt_split_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"replace")) return hey_text_replace_builtin(jyt_string("owned text"),jyt_json_empty_array(),jyt_string("owned replacement"));
  if (!strcmp(mode,"join")) return hey_join_builtin(jyt_string("not an array"),jyt_string("owned separator"));
  if (!strcmp(mode,"trim")) return hey_trim_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"byte_type")) return hey_text_byte_at_builtin(jyt_string("owned text"),jyt_string("bad index"));
  if (!strcmp(mode,"byte_range")) return hey_text_byte_at_builtin(jyt_string("owned text"),jyt_int(10));
  if (!strcmp(mode,"byte_operand")) return hey_text_byte_at_builtin(jyt_json_empty_array(),jyt_int(0));
  if (!strcmp(mode,"at_type")) return hey_text_starts_with_at_builtin(jyt_string("owned text"),jyt_string("owned prefix"),jyt_string("bad index"));
  if (!strcmp(mode,"at_range")) return hey_text_starts_with_at_builtin(jyt_string("owned text"),jyt_string("owned prefix"),jyt_int(11));
  if (!strcmp(mode,"at_operand")) return hey_text_starts_with_at_builtin(jyt_json_empty_array(),jyt_string("owned prefix"),jyt_int(0));
  if (!strcmp(mode,"at_prefix")) return hey_text_starts_with_at_builtin(jyt_string("owned text"),jyt_json_empty_array(),jyt_int(0));
  if (!strcmp(mode,"parse_int_domain")) return jyt_parse_int_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"parse_int_invalid")) return jyt_parse_int_builtin(jyt_string("12x"));
  if (!strcmp(mode,"parse_int_overflow")) return jyt_parse_int_builtin(jyt_string("9223372036854775808"));
  if (!strcmp(mode,"fixed_scale")) return jyt_parse_fixed_builtin(jyt_string("12.3"),jyt_string("bad scale"));
  if (!strcmp(mode,"fixed_invalid")) return jyt_parse_fixed_builtin(jyt_string("invalid text"),jyt_int(2));
  if (!strcmp(mode,"fixed_fraction")) return jyt_parse_fixed_builtin(jyt_string("1.234"),jyt_int(2));
  if (!strcmp(mode,"fixed_overflow")) return jyt_parse_fixed_builtin(jyt_string("9223372036854775808"),jyt_int(0));
  if (!strcmp(mode,"base_range")) return jyt_to_i_base_builtin(jyt_string("12"),jyt_int(1));
  if (!strcmp(mode,"base_type")) return jyt_to_i_base_builtin(jyt_string("12"),jyt_string("bad base"));
  if (!strcmp(mode,"base_input")) return jyt_to_i_base_builtin(jyt_json_empty_array(),jyt_int(10));
  if (!strcmp(mode,"find_alias")) return hey_find_builtin(jyt_value_clone(alias),jyt_json_empty_array());
  if (!strcmp(mode,"fixed_alias")) return jyt_parse_fixed_builtin(jyt_value_clone(alias),jyt_int(0));
  if (!strcmp(mode,"domain")) return hey_text_repeat_builtin(jyt_string("owned text"),jyt_string("wrong count"));
  if (!strcmp(mode,"overflow")) return hey_text_repeat_builtin(jyt_string("owned text"),jyt_int(LONG_MAX));
  if (!strcmp(mode,"upper")) return hey_text_upper_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"lower")) return hey_text_lower_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"pad_left")) return hey_text_pad_left_builtin(jyt_string("owned text"),jyt_string("wrong width"),jyt_string("fill"));
  if (!strcmp(mode,"pad_right")) return hey_text_pad_right_builtin(jyt_string("owned text"),jyt_string("wrong width"),jyt_string("fill"));
  if (!strcmp(mode,"pad_overflow")) return hey_text_pad_left_builtin(jyt_string("owned text"),jyt_int(LONG_MAX),jyt_string("fill"));
  if (!strcmp(mode,"blank")) return hey_text_blank_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"chomp")) return hey_text_chomp_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"truncate")) return hey_text_truncate_builtin(jyt_string("owned text"),jyt_string("wrong width"),jyt_string("suffix"));
  if (!strcmp(mode,"words")) return hey_text_words_builtin(jyt_json_empty_array());
  if (!strcmp(mode,"strip_prefix")) return hey_text_strip_prefix_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"strip_suffix")) return hey_text_strip_suffix_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"surround")) return hey_text_surround_builtin(jyt_string("owned text"),jyt_json_empty_array(),jyt_string("right"));
  if (!strcmp(mode,"format")) return hey_text_format_builtin(jyt_string("owned template"),jyt_string("not object"));
  if (!strcmp(mode,"indent")) return hey_text_indent_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"dedent")) return hey_text_dedent_marker_builtin(jyt_string("owned text"),jyt_json_empty_array());
  if (!strcmp(mode,"domain_alias")) return hey_text_repeat_builtin(jyt_value_clone(alias),jyt_value_clone(bad_count));
  if (!strcmp(mode,"overflow_alias")) return hey_text_repeat_builtin(jyt_value_clone(alias),jyt_int(LONG_MAX));
  return jyt_nil();
}

/* The exact answer each rejected call returns when the error is counted and returned instead of unwinding. */
static int answer(const char *mode, JytValue result) {
  static const char *falses[]={"blank","contains","starts","ends","at_type","at_range","at_operand","at_prefix",NULL};
  static const char *zeros[]={"byte_type","byte_range","byte_operand","parse_int_domain","parse_int_invalid","parse_int_overflow",
    "fixed_scale","fixed_invalid","fixed_overflow","fixed_alias","base_range","base_type","base_input",NULL};
  for (int i=0; falses[i]; i++) if (!strcmp(mode,falses[i])) return result.kind==JYT_BOOL && !result.as.bool_value;
  for (int i=0; zeros[i]; i++) if (!strcmp(mode,zeros[i])) return result.kind==JYT_INT && result.as.int_value==0;
  if (!strcmp(mode,"find") || !strcmp(mode,"find_alias")) return result.kind==JYT_INT && result.as.int_value==-1;
  if (!strcmp(mode,"fixed_fraction")) return result.kind==JYT_INT && result.as.int_value==123;
  if (!strcmp(mode,"join")) return result.kind==JYT_NIL;
  if (!strcmp(mode,"words") || !strcmp(mode,"split")) {
    if (result.kind!=JYT_ARRAY) return 0;
    JytValue count=jyt_json_len(jyt_value_clone(result));
    return count.kind==JYT_INT && count.as.int_value==0;
  }
  return result.kind==JYT_STRING && result.as.str.length==0;
}

int main(int argc, char **argv) {
  if (argc!=3) return 2;
  const char *mode=argv[1], *control=argv[2];
  jyt_runtime_init();
  JytValue alias=jyt_string_from_range("a\0b",3),bad_count=jyt_string("wrong count");
  volatile int caught=0;
  if (!strcmp(control,"probe")) {
    int before=hey_runtime_error_probe_begin();
    JytValue result=rejected(mode,alias,bad_count);
    int fallback=answer(mode,result);
    jyt_value_release(result);
    caught=hey_runtime_error_probe_end(before);
    if (!fallback) return 3;
  } else if (!strcmp(control,"recovery")) {
    JytRuntimeRecovery recovery;
    jyt_runtime_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery)!=0) {
      caught=1;jyt_runtime_recovery_pop(&recovery,1);
    } else {
      JytValue result=rejected(mode,alias,bad_count);
      jyt_value_release(result);jyt_runtime_recovery_pop(&recovery,0);
    }
  } else return 2;
  int unchanged=alias.kind==JYT_STRING && alias.as.str.length==3 && !memcmp(alias.as.str.data,"a\0b",3) &&
    bad_count.kind==JYT_STRING && bad_count.as.str.length==11 && !memcmp(bad_count.as.str.data,"wrong count",11);
  jyt_value_release(alias);jyt_value_release(bad_count);
  jyt_runtime_clear_error();jyt_runtime_shutdown();
  if (caught!=1 || !unchanged) return 4;
  puts("PASS");return 0;
}
