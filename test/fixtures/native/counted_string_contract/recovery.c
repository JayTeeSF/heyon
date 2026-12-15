#include "hey_runtime.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

static HeyValue rejected(const char *mode, HeyValue alias, HeyValue bad_count) {
  if (!strcmp(mode,"find")) return hey_find_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"contains")) return hey_text_contains_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"starts")) return hey_starts_with_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"ends")) return hey_ends_with_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"split")) return hey_split_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"replace")) return hey_text_replace_builtin(hey_string("owned text"),hey_json_empty_array(),hey_string("owned replacement"));
  if (!strcmp(mode,"join")) return hey_join_builtin(hey_string("not an array"),hey_string("owned separator"));
  if (!strcmp(mode,"trim")) return hey_trim_builtin(hey_json_empty_array());
  if (!strcmp(mode,"byte_type")) return hey_text_byte_at_builtin(hey_string("owned text"),hey_string("bad index"));
  if (!strcmp(mode,"byte_range")) return hey_text_byte_at_builtin(hey_string("owned text"),hey_int(10));
  if (!strcmp(mode,"byte_operand")) return hey_text_byte_at_builtin(hey_json_empty_array(),hey_int(0));
  if (!strcmp(mode,"at_type")) return hey_text_starts_with_at_builtin(hey_string("owned text"),hey_string("owned prefix"),hey_string("bad index"));
  if (!strcmp(mode,"at_range")) return hey_text_starts_with_at_builtin(hey_string("owned text"),hey_string("owned prefix"),hey_int(11));
  if (!strcmp(mode,"at_operand")) return hey_text_starts_with_at_builtin(hey_json_empty_array(),hey_string("owned prefix"),hey_int(0));
  if (!strcmp(mode,"at_prefix")) return hey_text_starts_with_at_builtin(hey_string("owned text"),hey_json_empty_array(),hey_int(0));
  if (!strcmp(mode,"parse_int_domain")) return hey_parse_int_builtin(hey_json_empty_array());
  if (!strcmp(mode,"parse_int_invalid")) return hey_parse_int_builtin(hey_string("12x"));
  if (!strcmp(mode,"parse_int_overflow")) return hey_parse_int_builtin(hey_string("9223372036854775808"));
  if (!strcmp(mode,"fixed_scale")) return hey_parse_fixed_builtin(hey_string("12.3"),hey_string("bad scale"));
  if (!strcmp(mode,"fixed_invalid")) return hey_parse_fixed_builtin(hey_string("invalid text"),hey_int(2));
  if (!strcmp(mode,"fixed_fraction")) return hey_parse_fixed_builtin(hey_string("1.234"),hey_int(2));
  if (!strcmp(mode,"fixed_overflow")) return hey_parse_fixed_builtin(hey_string("9223372036854775808"),hey_int(0));
  if (!strcmp(mode,"base_range")) return hey_to_i_base_builtin(hey_string("12"),hey_int(1));
  if (!strcmp(mode,"base_type")) return hey_to_i_base_builtin(hey_string("12"),hey_string("bad base"));
  if (!strcmp(mode,"base_input")) return hey_to_i_base_builtin(hey_json_empty_array(),hey_int(10));
  if (!strcmp(mode,"find_alias")) return hey_find_builtin(hey_value_clone(alias),hey_json_empty_array());
  if (!strcmp(mode,"fixed_alias")) return hey_parse_fixed_builtin(hey_value_clone(alias),hey_int(0));
  if (!strcmp(mode,"domain")) return hey_text_repeat_builtin(hey_string("owned text"),hey_string("wrong count"));
  if (!strcmp(mode,"overflow")) return hey_text_repeat_builtin(hey_string("owned text"),hey_int(LONG_MAX));
  if (!strcmp(mode,"upper")) return hey_text_upper_builtin(hey_json_empty_array());
  if (!strcmp(mode,"lower")) return hey_text_lower_builtin(hey_json_empty_array());
  if (!strcmp(mode,"pad_left")) return hey_text_pad_left_builtin(hey_string("owned text"),hey_string("wrong width"),hey_string("fill"));
  if (!strcmp(mode,"pad_right")) return hey_text_pad_right_builtin(hey_string("owned text"),hey_string("wrong width"),hey_string("fill"));
  if (!strcmp(mode,"pad_overflow")) return hey_text_pad_left_builtin(hey_string("owned text"),hey_int(LONG_MAX),hey_string("fill"));
  if (!strcmp(mode,"blank")) return hey_text_blank_builtin(hey_json_empty_array());
  if (!strcmp(mode,"chomp")) return hey_text_chomp_builtin(hey_json_empty_array());
  if (!strcmp(mode,"truncate")) return hey_text_truncate_builtin(hey_string("owned text"),hey_string("wrong width"),hey_string("suffix"));
  if (!strcmp(mode,"words")) return hey_text_words_builtin(hey_json_empty_array());
  if (!strcmp(mode,"strip_prefix")) return hey_text_strip_prefix_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"strip_suffix")) return hey_text_strip_suffix_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"surround")) return hey_text_surround_builtin(hey_string("owned text"),hey_json_empty_array(),hey_string("right"));
  if (!strcmp(mode,"format")) return hey_text_format_builtin(hey_string("owned template"),hey_string("not object"));
  if (!strcmp(mode,"indent")) return hey_text_indent_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"dedent")) return hey_text_dedent_marker_builtin(hey_string("owned text"),hey_json_empty_array());
  if (!strcmp(mode,"domain_alias")) return hey_text_repeat_builtin(hey_value_clone(alias),hey_value_clone(bad_count));
  if (!strcmp(mode,"overflow_alias")) return hey_text_repeat_builtin(hey_value_clone(alias),hey_int(LONG_MAX));
  return hey_nil();
}

/* The exact answer each rejected call returns when the error is counted and returned instead of unwinding. */
static int answer(const char *mode, HeyValue result) {
  static const char *falses[]={"blank","contains","starts","ends","at_type","at_range","at_operand","at_prefix",NULL};
  static const char *zeros[]={"byte_type","byte_range","byte_operand","parse_int_domain","parse_int_invalid","parse_int_overflow",
    "fixed_scale","fixed_invalid","fixed_overflow","fixed_alias","base_range","base_type","base_input",NULL};
  for (int i=0; falses[i]; i++) if (!strcmp(mode,falses[i])) return result.kind==HEY_BOOL && !result.as.bool_value;
  for (int i=0; zeros[i]; i++) if (!strcmp(mode,zeros[i])) return result.kind==HEY_INT && result.as.int_value==0;
  if (!strcmp(mode,"find") || !strcmp(mode,"find_alias")) return result.kind==HEY_INT && result.as.int_value==-1;
  if (!strcmp(mode,"fixed_fraction")) return result.kind==HEY_INT && result.as.int_value==123;
  if (!strcmp(mode,"join")) return result.kind==HEY_NIL;
  if (!strcmp(mode,"words") || !strcmp(mode,"split")) {
    if (result.kind!=HEY_ARRAY) return 0;
    HeyValue count=hey_json_len(hey_value_clone(result));
    return count.kind==HEY_INT && count.as.int_value==0;
  }
  return result.kind==HEY_STRING && result.as.str.length==0;
}

int main(int argc, char **argv) {
  if (argc!=3) return 2;
  const char *mode=argv[1], *control=argv[2];
  hey_runtime_init();
  HeyValue alias=hey_string_from_range("a\0b",3),bad_count=hey_string("wrong count");
  volatile int caught=0;
  if (!strcmp(control,"probe")) {
    int before=hey_runtime_error_probe_begin();
    HeyValue result=rejected(mode,alias,bad_count);
    int fallback=answer(mode,result);
    hey_value_release(result);
    caught=hey_runtime_error_probe_end(before);
    if (!fallback) return 3;
  } else if (!strcmp(control,"recovery")) {
    HeyRuntimeRecovery recovery;
    hey_runtime_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery)!=0) {
      caught=1;hey_runtime_recovery_pop(&recovery,1);
    } else {
      HeyValue result=rejected(mode,alias,bad_count);
      hey_value_release(result);hey_runtime_recovery_pop(&recovery,0);
    }
  } else return 2;
  int unchanged=alias.kind==HEY_STRING && alias.as.str.length==3 && !memcmp(alias.as.str.data,"a\0b",3) &&
    bad_count.kind==HEY_STRING && bad_count.as.str.length==11 && !memcmp(bad_count.as.str.data,"wrong count",11);
  hey_value_release(alias);hey_value_release(bad_count);
  hey_runtime_clear_error();hey_runtime_shutdown();
  if (caught!=1 || !unchanged) return 4;
  puts("PASS");return 0;
}
