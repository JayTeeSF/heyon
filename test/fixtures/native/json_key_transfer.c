/* Real runtime entrypoints. Inspect immutable key credits, not a model map. */
#include "../../../runtime/jyt_runtime_bundle.c"
static int failed, checks;
static void check(int yes,const char *why){checks++;if(!yes){failed=1;fprintf(stderr,"key transfer: %s\n",why);}}

static JytValue delete_cstr(JytValue collection, const char *key) {
  return jyt_json_delete(collection, jyt_string(key ? key : ""));
}

static JytValue delete_range(JytValue collection, const char *key, size_t len) {
  return jyt_json_delete(collection, jyt_string_from_range(key, len));
}

static JytValue spread_merge(JytValue left, JytValue right) {
  JytValue *box = jyt_llvm_box_value(left);
  box = jyt_llvm_json_spread_value_owned_take(box, &right);
  jyt_value_release(right);
  return jyt_runtime_take_boxed_value(box, jyt_nil());
}

static JytValue deep_spread_merge(JytValue left, JytValue right) {
  if (left.kind != JYT_JSON || right.kind != JYT_JSON || !left.as.json_value || left.as.json_value->count == 0) {
    return spread_merge(left, right);
  }
  JytValue merged = spread_merge(jyt_value_clone(left), jyt_value_clone(right));
  JytJsonObject *lo = left.as.json_value;
  JytJsonObject *ro = right.as.json_value;
  if (ro) {
    for (uint32_t i = 0; i < ro->count; i++) {
      const char *rk = jyt_json_key_at(ro, i);
      size_t rlen = jyt_json_key_length_at(ro, i);
      JytJsonPair *lp = jyt_json_find_pair_range(lo, rk, rlen);
      JytValue *rv = jyt_json_value_at(ro, i);
      if (lp && lp->value.kind == JYT_JSON && rv->kind == JYT_JSON) {
        JytValue sub = deep_spread_merge(jyt_value_clone(lp->value), jyt_value_clone(*rv));
        int inplace = 0;
        JytJsonObject *mo = jyt_json_object_for_write(merged, &inplace);
        if (!inplace) jyt_value_release(merged);
        jyt_json_object_set_take_range(mo, rk, rlen, sub);
        merged = jyt_json_value_take(mo);
      }
    }
  }
  jyt_value_release(left);
  jyt_value_release(right);
  return merged;
}

static JytValue make_obj2(const char *k1, JytValue v1, const char *k2, JytValue v2) {
  JytJsonObject *o = jyt_json_object_new();
  jyt_json_object_set_take(o, k1, v1);
  if (k2) jyt_json_object_set_take(o, k2, v2);
  else jyt_value_release(v2);
  return jyt_json_value_take(o);
}

static JytValue map(void){
  JytJsonObject *o=jyt_json_object_new();
  for(unsigned i=0;i<40;i++){char key[64];snprintf(key,sizeof key,"ordinary immutable long key number %u",i);jyt_json_object_set_take(o,key,jyt_int(i));}
  jyt_json_object_set_take_range(o,"nul\0tail",8,jyt_int(51));
  jyt_json_object_set_take(o,"\316\251_unicode_key",jyt_int(52));
  return jyt_json_value_take(o);
}
static JytValue transfer(int route,JytValue source){
  if(route==0){JytValue *box=jyt_llvm_box_value(jyt_json_empty_object());box=jyt_llvm_json_spread_value_owned_take(box,&source);JytValue result=jyt_value_clone(*box);jyt_llvm_release_value_ptr(box);return result;}
  if(route==1)return spread_merge(jyt_json_empty_object(),jyt_value_clone(source));
  if(route==2)return jyt_json_delete(jyt_value_clone(source),jyt_string("ordinary immutable long key number 3"));
  if(route==3)return delete_cstr(jyt_value_clone(source),"ordinary immutable long key number 3");
  return deep_spread_merge(jyt_json_empty_object(),jyt_value_clone(source));
}
static void transfers(void){
  for(int route=0;route<5;route++){
    JytValue source=map(),result=transfer(route,source);JytJsonObject *a=source.as.json_value,*b=result.as.json_value;
    check(b!=a,"result has independent mutable map backing");
    check(b->count==a->count-((route==2||route==3)?1u:0u),"delete/merge result count");
    for(uint32_t i=0;i<a->count;i++){
      if((route==2||route==3)&&i==3)continue;
      const char *key=jyt_json_key_at(a,i);size_t n=jyt_json_key_length_at(a,i);JytJsonPair *pair=jyt_json_find_pair_range(b,key,n);
      check(pair&&pair->value.as.int_value==jyt_json_value_at(a,i)->as.int_value,"all surviving values preserved");
      check(pair&&pair->key==key,"transfer retains original immutable key bytes");
      if(pair&&pair->key==key)check(jyt_sds_refs(key)==2,"one key credit per live map");
    }
    result=jyt_json_put_key(result,"ordinary immutable long key number 0",jyt_int(999));
    check(jyt_json_find_value(a,"ordinary immutable long key number 0")->as.int_value==0,"result mutation leaves source unchanged");
    jyt_value_release(source);
    JytJsonPair *nul=jyt_json_find_pair_range(result.as.json_value,"nul\0tail",8);
    check(nul&&nul->value.as.int_value==51&&jyt_sds_length(nul->key)==8,"counted key survives source retirement");
    check(jyt_sds_refs(result.as.json_value->entries[0].key)==1,"surviving key has exactly one credit");
    jyt_value_release(result);
  }
  JytValue left=make_obj2("overlap long key",jyt_int(1),"prefix",jyt_int(2));
  JytValue right=make_obj2("overlap long key",jyt_int(9),"tail long key",jyt_int(3));
  const char *first=left.as.json_value->entries[0].key,*last=right.as.json_value->entries[1].key;
  JytValue merged=spread_merge(jyt_value_clone(left),jyt_value_clone(right));
  check(merged.as.json_value->count==3&&merged.as.json_value->entries[0].key==first,"replacement preserves original key and position");
  check(merged.as.json_value->entries[2].key==last,"new merge key is retained from right");
  check(merged.as.json_value->entries[0].value.as.int_value==9,"later value replaces earlier");
  jyt_value_release(left);jyt_value_release(right);jyt_value_release(merged);
}
static void aliases(void){
  JytValue *box=jyt_llvm_box_value(map());JytValue alias=jyt_value_clone(*box);
  box=jyt_llvm_json_spread_value_owned_take(box,box);
  check(box->as.json_value->count==42&&alias.as.json_value->count==42,"same-box spread is finite and stable");
  check(box->as.json_value->entries[0].key==alias.as.json_value->entries[0].key,"same-box spread preserves key lifetime");
  jyt_llvm_release_value_ptr(box);jyt_value_release(alias);
  JytValue parent=jyt_json_empty_object();parent=jyt_json_put_key(parent,"nested",map());
  box=jyt_llvm_box_value(parent);JytValue parent_alias=jyt_value_clone(*box);JytValue *child=jyt_json_find_value(box->as.json_value,"nested");
  const char *child_key=child->as.json_value->entries[0].key;
  box=jyt_llvm_json_spread_value_owned_take(box,child);
  check(box->as.json_value->count==43,"borrowed-field source survives destination COW");
  check(box->as.json_value->entries[1].key==child_key,"borrowed-field key retains source credit");
  check(box->as.json_value!=parent_alias.as.json_value&&parent_alias.as.json_value->count==1,"parent alias forces genuine COW and preserves original field");
  jyt_llvm_release_value_ptr(box);jyt_value_release(parent_alias);
  JytValue s=map();JytValue same=spread_merge(jyt_value_clone(s),jyt_value_clone(s));
  check(same.as.json_value->count==s.as.json_value->count,"same-map merge neither duplicates nor drops entries");
  jyt_value_release(same);jyt_value_release(s);
}
static void static_sources(void){
  static const char *const keys[]={"static first key","static second key"};
  JytJsonObject *shaped=jyt_json_shaped_new(keys,2);jyt_json_shaped_values(shaped)[0]=jyt_int(7);jyt_json_shaped_values(shaped)[1]=jyt_int(8);
  JytValue s=jyt_json_value_take(shaped),r=transfer(0,s);
  check(r.as.json_value->keys_borrowed&&r.as.json_value->entries[0].key==keys[0],"shaped keys remain static, not SDS headers");
  jyt_value_release(s);r=jyt_json_put_key(r,"dynamic added key",jyt_int(9));
  check(!r.as.json_value->keys_borrowed&&jyt_json_find_value(r.as.json_value,keys[0])->as.int_value==7,"mixed static/owned keys promote safely");jyt_value_release(r);
  JytJsonObject *raw=jyt_json_object_new();jyt_json_object_set_take_static(raw,keys[0],jyt_int(21));s=jyt_json_value_take(raw);
  r=transfer(1,s);jyt_value_release(s);check(r.as.json_value->keys_borrowed&&r.as.json_value->entries[0].key==keys[0],"ordinary raw static key remains borrowed");jyt_value_release(r);
}
static void nested(void){
  JytValue left=make_obj2("nested long key",make_obj2("old child key",jyt_int(1),NULL,jyt_nil()),NULL,jyt_nil());
  JytValue right=make_obj2("nested long key",make_obj2("new child key",jyt_int(2),NULL,jyt_nil()),"new outer key",jyt_int(3));
  JytValue result=deep_spread_merge(jyt_value_clone(left),jyt_value_clone(right));
  JytValue *r=jyt_json_find_value(result.as.json_value,"nested long key"),*b=jyt_json_find_value(right.as.json_value,"nested long key");
  check(r->as.json_value->count==2&&b->as.json_value->count==1,"deep merge preserves source child map");
  check(r->as.json_value->entries[1].key==b->as.json_value->entries[0].key,"deep merge retains nested right key");
  jyt_value_release(left);jyt_value_release(right);check(jyt_json_find_value(r->as.json_value,"new child key")->as.int_value==2,"deep result retains children");jyt_value_release(result);
  void *region=jyt_region_push();JytValue source=map();jyt_region_pop(region);
  result=transfer(0,source);jyt_value_release(source);
  check(jyt_json_find_value(result.as.json_value,"ordinary immutable long key number 9")->as.int_value==9,"key and value survive source region retirement");jyt_value_release(result);
}
static void mixed(void){
  static const char *const names[]={"overlap long key","static tail key"};
  JytJsonObject *raw=jyt_json_shaped_new(names,2);jyt_json_shaped_values(raw)[0]=jyt_int(1);jyt_json_shaped_values(raw)[1]=jyt_int(2);
  JytValue left=jyt_json_value_take(raw),right=make_obj2("overlap long key",jyt_int(9),"owned tail key",jyt_int(3));
  const char *owned=right.as.json_value->entries[1].key;
  JytValue result=spread_merge(jyt_value_clone(left),jyt_value_clone(right));
  check(!result.as.json_value->keys_borrowed&&result.as.json_value->entries[2].key==owned,"SDS transfer promotes static destination and retains new key");
  check(!strcmp(result.as.json_value->entries[0].key,names[0])&&jyt_json_value_at(left.as.json_value,0)->as.int_value==1,"mixed duplicate preserves position and static source");
  jyt_value_release(left);jyt_value_release(right);check(jyt_sds_refs(owned)==1,"mixed retained SDS key outlives source");jyt_value_release(result);
  JytValue destination=map();raw=jyt_json_shaped_new(names,2);jyt_json_shaped_values(raw)[0]=jyt_int(5);jyt_json_shaped_values(raw)[1]=jyt_int(6);right=jyt_json_value_take(raw);
  result=spread_merge(jyt_value_clone(destination),jyt_value_clone(right));
  check(!result.as.json_value->keys_borrowed&&result.as.json_value->index!=NULL,"static source into indexed SDS map keeps indexed owned form");
  JytJsonPair *pair=jyt_json_find_pair_range(result.as.json_value,names[1],strlen(names[1]));check(pair&&pair->key!=names[1]&&jyt_sds_length(pair->key)==strlen(names[1]),"raw static key is copied when destination requires SDS");
  jyt_value_release(right);jyt_value_release(destination);check(jyt_json_find_value(result.as.json_value,names[1])->as.int_value==6,"mixed static insertion survives sources");jyt_value_release(result);
  JytValue elems[2]={jyt_int(1),jyt_int(2)};
  JytValue child=make_obj2("nested",jyt_string("replacement string with owned bytes"),"array field",jyt_json_array_new_values(2,elems));
  JytValue parent=jyt_json_put_key(jyt_json_empty_object(),"nested",child);JytValue alias=jyt_value_clone(parent);
  JytValue *boxed=jyt_llvm_box_value(parent);JytValue *borrow=jyt_json_find_value(boxed->as.json_value,"nested");
  boxed=jyt_llvm_json_spread_value_owned_take(boxed,borrow);
  check(jyt_json_find_value(boxed->as.json_value,"nested")->kind==JYT_STRING,"spread can replace the parent field that holds its source");
  check(jyt_json_find_value(alias.as.json_value,"nested")->kind==JYT_JSON,"shared parent retains original source object");
  JytValue *array=jyt_json_find_value(boxed->as.json_value,"array field");JytValue appended=jyt_json_push(jyt_value_clone(*array),jyt_int(3));
  check(array->as.array_value->count==2&&appended.as.array_value->count==3,"transferred heap arrays retain ordinary COW isolation");
  jyt_value_release(appended);jyt_value_release(alias);jyt_llvm_release_value_ptr(boxed);
}

/* A missing delete must not copy the surviving map. This also exercises the
 * borrowed LLVM ABI: it retains its argument, so unique-only mutation cannot
 * remove that allocation. A subsequent write must still obey ordinary COW. */
static JytValue delete_absent(int route, JytValue source) {
  if (route == 0) return jyt_json_delete(jyt_value_clone(source), jyt_string("absent key with owned backing"));
  if (route == 1) return delete_cstr(jyt_value_clone(source), "absent");
  JytValue *receiver = jyt_llvm_box_value(jyt_value_clone(source));
  JytValue *key = jyt_llvm_box_value(jyt_string("absent key with owned backing"));
  JytValue *deleted = jyt_llvm_json_delete_value(receiver, key);
  JytValue result = jyt_value_clone(*deleted);
  jyt_llvm_release_value_ptr(deleted);
  jyt_llvm_release_value_ptr(key);
  jyt_llvm_release_value_ptr(receiver);
  return result;
}
static void check_missing_delete(JytValue source) {
  const size_t count = jyt_json_object_count(source.as.json_value);
  for (int route = 0; route < 3; route++) {
    JytValue result = delete_absent(route, source);
    check(source.as.json_value ? result.as.json_value == source.as.json_value :
          result.as.json_value != NULL, "absent delete preserves the caller's backing after clone");
    check(jyt_json_object_count(result.as.json_value) == count, "absent delete preserves all fields");
    result = jyt_json_put_key(result, "after no-op", jyt_int(99));
    check(jyt_json_object_count(source.as.json_value) == count, "later COW write preserves the original alias");
    check(jyt_json_find_value(source.as.json_value, "after no-op") == NULL, "no-op result does not make source mutable through an alias");
    check(jyt_json_find_value(result.as.json_value, "after no-op")->as.int_value == 99, "no-op result supports normal later writes");
    jyt_value_release(result);
  }
  jyt_value_release(source);
}
static void missing_delete(void) {
  JytValue empty = jyt_json_delete(jyt_json_value_take(NULL), jyt_string("missing owned key backing"));
  check(empty.kind == JYT_JSON && empty.as.json_value == NULL,
        "generic null-backed miss transfers its input without materialization");
  jyt_value_release(empty);
  empty = delete_cstr(jyt_json_value_take(NULL), "missing");
  check(empty.kind == JYT_JSON && empty.as.json_value == NULL,
        "C-string null-backed miss transfers its input without materialization");
  jyt_value_release(empty);
  check_missing_delete(jyt_json_empty_object());
  check_missing_delete(jyt_json_value_take(NULL));
  check_missing_delete(make_obj2("present", jyt_nil(), "other", jyt_int(2)));
  {
    JytValue elems[2] = {jyt_int(1), jyt_int(2)};
    check_missing_delete(make_obj2("child", make_obj2("values", jyt_json_array_new_values(2, elems), NULL, jyt_nil()),
                                   "text", jyt_string("long independently owned string value")));
  }
  check_missing_delete(map()); /* Indexed, counted-NUL and Unicode keys. */
  static const char *const keys[] = {"first", "last"};
  JytJsonObject *shaped = jyt_json_shaped_new(keys, 2);
  jyt_json_shaped_values(shaped)[0] = jyt_int(1);
  jyt_json_shaped_values(shaped)[1] = jyt_int(2);
  check_missing_delete(jyt_json_value_take(shaped));
  JytJsonObject *borrowed = jyt_json_object_new();
  jyt_json_object_set_take_static(borrowed, "first", jyt_int(1));
  check_missing_delete(jyt_json_value_take(borrowed));
  void *region = jyt_region_push();
  JytValue regional = map();
  jyt_region_pop(region);
  check_missing_delete(regional);

  JytJsonObject *src_obj = jyt_json_object_new();
  jyt_json_object_set_take(src_obj, "present", jyt_nil());
  jyt_json_object_set_take(src_obj, "", jyt_int(8));
  jyt_json_object_set_take(src_obj, "12", jyt_int(9));
  JytValue source = jyt_json_value_take(src_obj);
  JytValue result = jyt_json_delete(jyt_value_clone(source), jyt_string("present"));
  check(jyt_json_object_count(result.as.json_value) == 2 &&
        jyt_json_find_value(result.as.json_value, "present") == NULL, "present nil field is deleted, not mistaken for a miss");
  check(jyt_json_find_value(source.as.json_value, "present") != NULL, "present deletion preserves shared source");
  jyt_value_release(result);
  source = jyt_json_put(source, jyt_int(12), jyt_int(121));
  result = jyt_json_delete(jyt_value_clone(source), jyt_int(12));
  {
    JytValue k12 = jyt_int(12);
    check(!jyt_json_has_borrowed(&result, &k12) &&
          jyt_json_find_value(result.as.json_value, "12")->as.int_value == 9, "numeric deletion does not delete the distinct String key");
  }
  jyt_value_release(result);
  result = jyt_json_delete(jyt_value_clone(source), jyt_int(13));
  check(result.as.json_value == source.as.json_value, "absent numeric key uses the no-op path");
  jyt_value_release(result);
  result = delete_cstr(jyt_value_clone(source), NULL);
  check(jyt_json_find_value(result.as.json_value, "") == NULL, "null C-string key still denotes the empty key");
  jyt_value_release(result);
  jyt_value_release(source);

  source = map();
  result = jyt_json_delete(jyt_value_clone(source), jyt_string("nul"));
  check(result.as.json_value == source.as.json_value, "NUL prefix is not the counted key");
  jyt_value_release(result);
  result = delete_range(jyt_value_clone(source), "nul\0tail", 8);
  check(jyt_json_object_count(result.as.json_value) == 41 &&
        jyt_json_find_value_range(result.as.json_value, "nul\0tail", 8) == NULL, "counted-NUL present key is removed exactly");
  jyt_value_release(result);
  result = delete_cstr(jyt_value_clone(source), "\316\251_unicode_key");
  check(jyt_json_object_count(result.as.json_value) == 41, "Unicode present key is removed");
  jyt_value_release(result);
  jyt_value_release(source);

  source = map();
  (void)jyt_json_find_value(source.as.json_value, "absent"); /* Warm the existing index. */
  unsigned long long before = jyt_alloc_shard_total(JYT_SHARD_XMALLOC_CALLS);
  unsigned long long bytes_before = jyt_alloc_shard_total(JYT_SHARD_XMALLOC_BYTES);
  for (int iteration = 0; iteration < 4096; iteration++)
    source = delete_cstr(source, "absent");
  unsigned long long calls = jyt_alloc_shard_total(JYT_SHARD_XMALLOC_CALLS) - before;
  unsigned long long bytes = jyt_alloc_shard_total(JYT_SHARD_XMALLOC_BYTES) - bytes_before;
  printf("MISSING_DELETE_COST iterations=4096 keys=42 allocation_calls=%llu allocation_bytes=%llu\n", calls, bytes);
  check(calls == 0 && bytes == 0, "repeated missing deletes allocate no replacement maps");
  check(jyt_json_object_count(source.as.json_value) == 42, "allocation workload preserves all 42 entries");
  jyt_value_release(source);
}

static JytValue missing_delete_lifetime_map(int layout) {
  static const char *const keys[] = {"number", "text", "nested"};
  void *region = layout == 3 ? jyt_region_push() : NULL;
  JytValue elements[] = {jyt_int(11), jyt_int(22)};
  JytValue values[] = {jyt_int(7), jyt_string("owned text retained after the original map dies"),
                       jyt_json_array_new_values(2, elements)};
  JytValue result;
  if (layout == 2) {
    JytJsonObject *object = jyt_json_shaped_new(keys, 3);
    for (unsigned i = 0; i < 3; i++) jyt_json_shaped_values(object)[i] = values[i];
    result = jyt_json_value_take(object);
  } else {
    JytJsonObject *object = jyt_json_object_new();
    for (unsigned i = 0; i < 3; i++) jyt_json_object_set_take_static(object, keys[i], values[i]);
    if (layout == 1) {
      for (unsigned i = 0; i < 40; i++) {
        char key[48]; snprintf(key, sizeof key, "indexed lifetime field %u", i);
        jyt_json_object_set_take(object, key, jyt_int(i));
      }
    }
    result = jyt_json_value_take(object);
  }
  if (region) jyt_region_pop(region);
  return result;
}

static void check_missing_delete_lifetime_fields(JytValue value, int layout, long number) {
  JytJsonObject *object = value.as.json_value;
  size_t expected_count = layout == 1 ? 43u : 3u;
  check(value.kind == JYT_JSON && jyt_json_object_count(object) == expected_count,
        "source-first retirement preserves the complete returned map");
  JytValue *field = jyt_json_find_value(object, "number");
  check(field && field->kind == JYT_INT && field->as.int_value == number,
        "source-first returned scalar has the independently expected value");
  field = jyt_json_find_value(object, "text");
  check(field && field->kind == JYT_STRING &&
        jyt_string_value_compare_cstr(field, "owned text retained after the original map dies") == 0,
        "returned heap String outlives its source map");
  field = jyt_json_find_value(object, "nested");
  check(field && field->kind == JYT_ARRAY && field->as.array_value->count == 2 &&
        jyt_json_array_get_elem(field->as.array_value, 0).kind == JYT_INT &&
        jyt_json_array_get_elem(field->as.array_value, 0).as.int_value == 11 &&
        jyt_json_array_get_elem(field->as.array_value, 1).kind == JYT_INT &&
        jyt_json_array_get_elem(field->as.array_value, 1).as.int_value == 22,
        "returned nested Array outlives its source map");
  if (layout == 1) {
    field = jyt_json_find_value(object, "indexed lifetime field 39");
    check(field && field->kind == JYT_INT && field->as.int_value == 39,
          "indexed lookup remains valid after source-first retirement");
  }
}

static void missing_delete_lifetime(void) {
  for (int layout = 0; layout < 4; layout++) {
    for (int route = 0; route < 3; route++) {
      for (int keep_alias = 0; keep_alias < 2; keep_alias++) {
        JytValue source = missing_delete_lifetime_map(layout);
        JytValue alias = keep_alias ? jyt_value_clone(source) : jyt_nil();
        JytValue result = delete_absent(route, source);
        jyt_value_release(source);
        check_missing_delete_lifetime_fields(result, layout, 7);
        result = jyt_json_put_key(result, "number", jyt_int(99));
        check_missing_delete_lifetime_fields(result, layout, 99);
        if (keep_alias) check_missing_delete_lifetime_fields(alias, layout, 7);
        jyt_value_release(alias);
        jyt_value_release(result);
      }
    }
  }
}

static void missing_delete_credit_cycle(int route) {
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take_static(object, "scalar", jyt_int(31));
  jyt_json_object_set_take_static(object, "other", jyt_int(47));
  JytValue source = jyt_json_value_take(object);
  JytValue result = delete_absent(route, source);
  check(result.as.json_value == object && object->refs == 2,
        "missing delete has exactly source and returned map credits");
  jyt_value_release(source);
  check(result.as.json_value->refs == 1,
        "source retirement leaves exactly the returned map credit");
  jyt_value_release(result);
}

static void missing_delete_balance(void) {
  for (int route = 0; route < 3; route++) missing_delete_credit_cycle(route);
#ifndef JYT_SMALL_CACHE_OFF
  size_t before[JYT_SMALL_CLASSES], after[JYT_SMALL_CLASSES];
  jyt_small_debug_live(before);
#endif
  for (int repeat = 0; repeat < 512; repeat++)
    for (int route = 0; route < 3; route++) missing_delete_credit_cycle(route);
#ifndef JYT_SMALL_CACHE_OFF
  jyt_small_debug_live(after);
  for (unsigned i = 0; i < JYT_SMALL_CLASSES; i++)
    check(before[i] == after[i], "repeated scalar-only misses conserve pooled map blocks");
  puts("MISSING_DELETE_BALANCE routes=3 iterations=512 exact_credits=checked pooled_blocks=checked");
#else
  puts("MISSING_DELETE_BALANCE routes=3 iterations=512 exact_credits=checked pooled_blocks=not-used");
#endif
}

static void balance(void){
  for(int i=0;i<5;i++){JytValue a=map(),b=transfer(i,a);jyt_value_release(a);jyt_value_release(b);}
  size_t before[JYT_SMALL_CLASSES],after[JYT_SMALL_CLASSES];jyt_small_debug_live(before);
  for(int j=0;j<100;j++)for(int i=0;i<5;i++){JytValue a=map(),b=transfer(i,a);jyt_value_release(a);jyt_value_release(b);}
  jyt_small_debug_live(after);for(unsigned i=0;i<JYT_SMALL_CLASSES;i++)check(before[i]==after[i],"allocator classes balance after all transfer routes");
}
int main(int argc,char **argv){
  jyt_runtime_init();const char *scenario=argc>1?argv[1]:"transfers";
  if(!strcmp(scenario,"transfers"))transfers();else if(!strcmp(scenario,"aliases"))aliases();else if(!strcmp(scenario,"static"))static_sources();else if(!strcmp(scenario,"nested"))nested();else if(!strcmp(scenario,"balance"))balance();else if(!strcmp(scenario,"mixed"))mixed();else if(!strcmp(scenario,"missing-delete"))missing_delete();else if(!strcmp(scenario,"missing-lifetime"))missing_delete_lifetime();else if(!strcmp(scenario,"missing-balance"))missing_delete_balance();else return 64;
  jyt_runtime_shutdown();printf("JSON_KEY_TRANSFER %s scenario=%s checks=%d\n",failed?"FAIL":"PASS",scenario,checks);return failed?91:0;
}
