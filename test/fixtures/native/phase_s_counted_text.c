#include "../../../runtime/jyt_runtime_bundle.c"

static int checks;
static void require(int okay,const char *label) {
  checks++;if(!okay){fprintf(stderr,"FAIL counted text: %s\n",label);exit(3);}
}
static void bytes(JytValue value,const char *expected,size_t length,const char *label) {
  require(value.kind==JYT_STRING && jyt_string_value_length(&value)==length &&
          !memcmp(jyt_string_value_data(&value),expected,length),label);
  jyt_value_release(value);
}
static void lengths(void) {
  const char source[]="aBcDeFgHiJkLm",upper[]="ABCDEFGHIJKLM",lower[]="abcdefghijklm";
  const size_t sizes[]={0,1,12,13};
  for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {
    size_t n=sizes[i];char doubled[26],surrounded[15];
    memcpy(doubled,source,n);memcpy(doubled+n,source,n);
    surrounded[0]='[';memcpy(surrounded+1,source,n);surrounded[n+1]=']';
    bytes(hey_text_lower_builtin(jyt_string_from_range(source,n)),lower,n,"lower counted length");
    bytes(hey_text_upper_builtin(jyt_string_from_range(source,n)),upper,n,"upper counted length");
    bytes(hey_text_repeat_builtin(jyt_string_from_range(source,n),jyt_int(2)),doubled,n*2,"repeat counted length");
    bytes(hey_text_surround_builtin(jyt_string_from_range(source,n),jyt_string("["),jyt_string("]")),surrounded,n+2,"surround counted length");
    JytValue parts=jyt_split_builtin(jyt_string_from_range(source,n),jyt_string(","));
    require(parts.kind==JYT_ARRAY && parts.as.array_value->count==1,"split one owned piece");
    /* split has already released its source: this inspects the stored lifetime. */
    bytes(jyt_value_clone(parts.as.array_value->values[0]),source,n,"split piece survives consumed source");
    jyt_value_release(parts);
  }
}
static void nul_bytes(void) {
  const char input[]={'a',0,'b','X'},prefix[]={'a',0,'b'};
  bytes(hey_text_strip_suffix_builtin(jyt_string_from_range(input,sizeof(input)),jyt_string("X")),prefix,sizeof(prefix),"strip suffix preserves NUL prefix");
  const char upper[]={'A',0,'B','X'};
  bytes(hey_text_upper_builtin(jyt_string_from_range(input,sizeof(input))),upper,sizeof(upper),"upper preserves NUL");
  bytes(hey_text_strip_prefix_builtin(jyt_string_from_range(input,sizeof(input)),jyt_string("a")),input+1,sizeof(input)-1,"strip prefix preserves NUL");
  const char chomp[]={'a',0,'b','\r','\n'};
  bytes(hey_text_chomp_builtin(jyt_string_from_range(chomp,sizeof(chomp))),prefix,sizeof(prefix),"chomp preserves NUL");
  const char text[]={'a',0,'b',0,'c'},separator[]={0};
  JytValue parts=jyt_split_builtin(jyt_string_from_range(text,sizeof(text)),jyt_string_from_range(separator,1));
  require(parts.kind==JYT_ARRAY && parts.as.array_value->count==3,"split counted NUL separator");
  for(size_t i=0;i<3;i++)bytes(jyt_value_clone(parts.as.array_value->values[i]),text+i*2,1,"split NUL pieces");
  jyt_value_release(parts);
  parts=hey_text_words_builtin(jyt_string_from_range(text,sizeof(text)));
  require(parts.kind==JYT_ARRAY && parts.as.array_value->count==3,"words intentionally treats NUL as whitespace");
  jyt_value_release(parts);
}
static void parsers(void) {
  const char *tokens[]={"","1","123456789012","1234567890123"};
  const long expected[]={0,1,123456789012L,1234567890123L};
  for(size_t i=0;i<4;i++) {
    JytValue answer=hey_text_int_token_builtin(jyt_string(tokens[i]));
    require(answer.kind==JYT_BOOL && answer.as.bool_value==(i!=0),"terminated token lengths0/1/12/13");
    jyt_value_release(answer);
    JytValue result=hey_text_parse_int_result_builtin(jyt_string(tokens[i]),jyt_string("bad"));
    const JytValue *okay=jyt_json_find_value(result.as.json_value,"ok");
    const JytValue *value=jyt_json_find_value(result.as.json_value,"value");
    require(okay && okay->kind==JYT_BOOL && okay->as.bool_value==(i!=0),"parse Result lengths0/1/12/13");
    if(i)require(value && value->kind==JYT_INT && value->as.int_value==expected[i],"parse Result exact integer");
    jyt_value_release(result);
  }
  const char bad[]={'1',0,'2'},message[]={'b','a','d',0,'n','u','m'};
  int before=hey_runtime_error_probe_begin();
  JytValue token=hey_text_int_token_builtin(jyt_string_from_range(bad,sizeof(bad)));
  require(token.kind==JYT_BOOL && !token.as.bool_value,"NUL token remains false");jyt_value_release(token);
  JytValue result=hey_text_parse_int_result_builtin(jyt_string_from_range(bad,sizeof(bad)),jyt_string_from_range(message,sizeof(message)));
  const JytValue *ok=jyt_json_find_value(result.as.json_value,"ok");
  const JytValue *error=jyt_json_find_value(result.as.json_value,"error");
  require(ok && ok->kind==JYT_BOOL && !ok->as.bool_value,"NUL parse remains error Result");
  require(error && error->kind==JYT_STRING && jyt_string_value_length(error)==sizeof(message) && !memcmp(jyt_string_value_data(error),message,sizeof(message)),"error message retains counted NUL");
  require(!hey_runtime_error_probe_end(before),"NUL parser result does not publish runtime failure");
  jyt_value_release(result);
}
int main(void) {
  jyt_runtime_init();
  require(jyt_rc_assert_enabled && jyt_alloc_stats_enabled,"runtime diagnostic flags are active");
  lengths();nul_bytes();parsers();jyt_runtime_shutdown();
  printf("counted text PASS checks=%d\n",checks);return 0;
}
