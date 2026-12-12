#include "../../../runtime/jyt_runtime_bundle.c"
static int checks;
static void require(int okay,const char *why){checks++;if(!okay){fprintf(stderr,"FAIL storage promotion: %s\n",why);exit(3);}}
typedef struct {int family;JytValue array;JytActorArgs *actor;} Target;
static Target target_new(int family){
  Target t={0};t.family=family;
  if(family==2){t.actor=jyt_xmalloc(sizeof(*t.actor));t.actor->count=1;t.actor->values=jyt_xmalloc(sizeof(JytValue));t.actor->values[0]=jyt_nil();}
  else{t.array=jyt_json_empty_array();t.array=jyt_json_push(t.array,jyt_nil());}
  return t;
}
static JytValue *target_value(Target *t){return t->family==2?&t->actor->values[0]:&t->array.as.array_value->values[0];}
static void target_put(Target *t,JytValue value){
  if(t->family==2)jyt_actor_arg_set(t->actor,0,value);
  else if(t->family==1)t->array=jyt_json_put_owned(t->array,jyt_int(0),value);
  else t->array=jyt_json_put(t->array,jyt_int(0),value);
}
static void target_drop(Target *t){if(t->family==2)jyt_actor_args_release(t->actor);else jyt_value_release(t->array);}
static JytValue borrowed(const char *data,size_t n){JytValue v={0};v.kind=JYT_STRING;v.as.str=jyt_str_borrow_bytes(data,n);return v;}
static void fill(char *data,size_t n){for(size_t i=0;i<n;i++)data[i]=(char)('a'+i%26);if(n)data[n/2]=0;}
static void check_bytes(const JytValue *v,const char *data,size_t n,const char *why){require(v&&v->kind==JYT_STRING&&jyt_string_value_length(v)==n&&!memcmp(jyt_string_value_data(v),data,n),why);}
static void borrowed_store(int family,size_t n,int class_check){
  char input[128],expected[128];fill(input,n);memcpy(expected,input,n);Target t=target_new(family);
  target_put(&t,borrowed(input,n));
  if(class_check)require(jyt_str_class(&target_value(&t)->as.str)!=JYT_STR_BORROWED,"owning storage cannot retain BORROWED class");
  memset(input,'Z',n);check_bytes(target_value(&t),expected,n,"stored bytes survive backing overwrite");target_drop(&t);
}
static void store_alias(int family){
  char expected[96];fill(expected,sizeof(expected));Target t=target_new(family);
  target_put(&t,jyt_string_from_range(expected,sizeof(expected)));
  JytValue view=borrowed(jyt_string_value_data(target_value(&t)),sizeof(expected));
  target_put(&t,view); /* writer must promote BEFORE releasing the old slot */
  require(jyt_str_class(&target_value(&t)->as.str)!=JYT_STR_BORROWED,"replacement alias is promoted");
  check_bytes(target_value(&t),expected,sizeof(expected),"replacement alias survives old-slot discharge");target_drop(&t);
}
static void owned_move(int family){
  char data[96];fill(data,sizeof(data));Target t=target_new(family);JytValue source=jyt_string_from_range(data,sizeof(data));
  char *observer=jyt_sds_from_value(&source);JytValue moved=source;source=jyt_nil();target_put(&t,moved);
  require(jyt_string_value_data(target_value(&t))==observer&&jyt_sds_refs(observer)==2,"owned store moves without extra retain");
  target_drop(&t);require(jyt_sds_refs(observer)==1,"owned store discharges exactly once");jyt_sds_release(observer);
}
static void concat(size_t n,int class_check){
  char input[128],expected[128];fill(input,n);memcpy(expected,input,n);
  JytValue result=jyt_add(borrowed(input,n),jyt_string(""));
  if(class_check)require(jyt_str_class(&result.as.str)!=JYT_STR_BORROWED,"owning concat result cannot retain BORROWED class");
  memset(input,'Z',n);check_bytes(&result,expected,n,"concat result survives backing overwrite");jyt_value_release(result);
}
static void static_store(int family){
  JytValue source={0};source.kind=JYT_STRING;source.as.str=jyt_str_from_static(JYT_SDS("static literal longer than twelve"));
  const char *original=jyt_string_value_data(&source);Target t=target_new(family);target_put(&t,source);
  require(jyt_str_class(&target_value(&t)->as.str)==JYT_STR_STATIC&&jyt_string_value_data(target_value(&t))==original,"static owner stays static at store");target_drop(&t);
  JytValue result=jyt_add(source,jyt_string(""));require(jyt_str_class(&result.as.str)==JYT_STR_STATIC&&jyt_string_value_data(&result)==original,"static concat owner stays static");jyt_value_release(result);
}
static void shared_array(void){
  char input[96],expected[96];fill(input,sizeof(input));memcpy(expected,input,sizeof(input));Target t=target_new(0);JytValue original=jyt_value_clone(t.array);
  target_put(&t,borrowed(input,sizeof(input)));memset(input,'Z',sizeof(input));
  require(t.array.as.array_value!=original.as.array_value&&original.as.array_value->values[0].kind==JYT_NIL,"ordinary indexed COW leaves original unchanged");
  require(jyt_str_class(&target_value(&t)->as.str)!=JYT_STR_BORROWED,"COW indexed output promotes borrowed class");
  check_bytes(target_value(&t),expected,sizeof(expected),"COW indexed output survives overwrite");target_drop(&t);jyt_value_release(original);
}
static void concat_owned_and_alias(void){
  char data[96],doubled[192];fill(data,sizeof(data));memcpy(doubled,data,sizeof(data));memcpy(doubled+sizeof(data),data,sizeof(data));
  JytValue source=jyt_string_from_range(data,sizeof(data));char *observer=jyt_sds_from_value(&source);
  JytValue moved=source;source=jyt_nil();JytValue result=jyt_add(moved,jyt_string(""));
  require(jyt_string_value_data(&result)==observer&&jyt_sds_refs(observer)==2,"owned concat with empty moves without retain");
  jyt_value_release(result);require(jyt_sds_refs(observer)==1,"owned concat discharges once");jyt_sds_release(observer);
  source=jyt_string_from_range(data,sizeof(data));JytValue alias=borrowed(jyt_string_value_data(&source),sizeof(data));
  moved=source;source=jyt_nil();result=jyt_add(moved,alias);
  check_bytes(&result,doubled,sizeof(doubled),"concat alias copies before old backing release");jyt_value_release(result);
}
int main(int argc,char **argv){
  jyt_runtime_init();require(jyt_rc_assert_enabled&&jyt_alloc_stats_enabled,"RC and allocation diagnostics active");
  if(argc>1){
    int family=argc>2?atoi(argv[2]):0;
    if(!strcmp(argv[1],"class")){borrowed_store(family,13,1);return 0;}
    if(!strcmp(argv[1],"overwrite")){borrowed_store(family,13,0);return 0;}
    if(!strcmp(argv[1],"concat-class")){concat(13,1);return 0;}
    if(!strcmp(argv[1],"concat-overwrite")){concat(13,0);return 0;}
  }
  const size_t lengths[]={0,1,12,13,96};
  for(int family=0;family<3;family++){for(size_t i=0;i<5;i++)borrowed_store(family,lengths[i],1);store_alias(family);owned_move(family);static_store(family);}
  shared_array();
  for(size_t i=0;i<5;i++)concat(lengths[i],1);concat_owned_and_alias();
  jyt_runtime_shutdown();printf("storage promotions PASS checks=%d\n",checks);return 0;
}
