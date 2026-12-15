/* Real runtime entrypoints. Inspect immutable key credits, not a model map. */
#include "../../../runtime/hey_runtime_bundle.c"
static int failed, checks;
static void check(int yes,const char *why){checks++;if(!yes){failed=1;fprintf(stderr,"key transfer: %s\n",why);}}

static HeyValue delete_cstr(HeyValue collection, const char *key) {
  return hey_json_delete(collection, hey_string(key ? key : ""));
}

static HeyValue delete_range(HeyValue collection, const char *key, size_t len) {
  return hey_json_delete(collection, hey_string_from_range(key, len));
}

static HeyValue spread_merge(HeyValue left, HeyValue right) {
  HeyValue *box = hey_llvm_box_value(left);
  box = hey_llvm_json_spread_value_owned_take(box, &right);
  hey_value_release(right);
  return hey_runtime_take_boxed_value(box, hey_nil());
}

static HeyValue deep_spread_merge(HeyValue left, HeyValue right) {
  if (left.kind != HEY_JSON || right.kind != HEY_JSON || !left.as.json_value || left.as.json_value->count == 0) {
    return spread_merge(left, right);
  }
  HeyValue merged = spread_merge(hey_value_clone(left), hey_value_clone(right));
  HeyJsonObject *lo = left.as.json_value;
  HeyJsonObject *ro = right.as.json_value;
  if (ro) {
    for (uint32_t i = 0; i < ro->count; i++) {
      const char *rk = hey_json_key_at(ro, i);
      size_t rlen = hey_json_key_length_at(ro, i);
      HeyJsonPair *lp = hey_json_find_pair_range(lo, rk, rlen);
      HeyValue *rv = hey_json_value_at(ro, i);
      if (lp && lp->value.kind == HEY_JSON && rv->kind == HEY_JSON) {
        HeyValue sub = deep_spread_merge(hey_value_clone(lp->value), hey_value_clone(*rv));
        int inplace = 0;
        HeyJsonObject *mo = hey_json_object_for_write(merged, &inplace);
        if (!inplace) hey_value_release(merged);
        hey_json_object_set_take_range(mo, rk, rlen, sub);
        merged = hey_json_value_take(mo);
      }
    }
  }
  hey_value_release(left);
  hey_value_release(right);
  return merged;
}

static HeyValue make_obj2(const char *k1, HeyValue v1, const char *k2, HeyValue v2) {
  HeyJsonObject *o = hey_json_object_new();
  hey_json_object_set_take(o, k1, v1);
  if (k2) hey_json_object_set_take(o, k2, v2);
  else hey_value_release(v2);
  return hey_json_value_take(o);
}

static HeyValue map(void){
  HeyJsonObject *o=hey_json_object_new();
  for(unsigned i=0;i<40;i++){char key[64];snprintf(key,sizeof key,"ordinary immutable long key number %u",i);hey_json_object_set_take(o,key,hey_int(i));}
  hey_json_object_set_take_range(o,"nul\0tail",8,hey_int(51));
  hey_json_object_set_take(o,"\316\251_unicode_key",hey_int(52));
  return hey_json_value_take(o);
}
static HeyValue transfer(int route,HeyValue source){
  if(route==0){HeyValue *box=hey_llvm_box_value(hey_json_empty_object());box=hey_llvm_json_spread_value_owned_take(box,&source);HeyValue result=hey_value_clone(*box);hey_llvm_release_value_ptr(box);return result;}
  if(route==1)return spread_merge(hey_json_empty_object(),hey_value_clone(source));
  if(route==2)return hey_json_delete(hey_value_clone(source),hey_string("ordinary immutable long key number 3"));
  if(route==3)return delete_cstr(hey_value_clone(source),"ordinary immutable long key number 3");
  return deep_spread_merge(hey_json_empty_object(),hey_value_clone(source));
}
static void transfers(void){
  for(int route=0;route<5;route++){
    HeyValue source=map(),result=transfer(route,source);HeyJsonObject *a=source.as.json_value,*b=result.as.json_value;
    check(b!=a,"result has independent mutable map backing");
    check(b->count==a->count-((route==2||route==3)?1u:0u),"delete/merge result count");
    for(uint32_t i=0;i<a->count;i++){
      if((route==2||route==3)&&i==3)continue;
      const char *key=hey_json_key_at(a,i);size_t n=hey_json_key_length_at(a,i);HeyJsonPair *pair=hey_json_find_pair_range(b,key,n);
      check(pair&&pair->value.as.int_value==hey_json_value_at(a,i)->as.int_value,"all surviving values preserved");
      check(pair&&pair->key==key,"transfer retains original immutable key bytes");
      if(pair&&pair->key==key)check(hey_sds_refs(key)==2,"one key credit per live map");
    }
    result=hey_json_put_key(result,"ordinary immutable long key number 0",hey_int(999));
    check(hey_json_find_value(a,"ordinary immutable long key number 0")->as.int_value==0,"result mutation leaves source unchanged");
    hey_value_release(source);
    HeyJsonPair *nul=hey_json_find_pair_range(result.as.json_value,"nul\0tail",8);
    check(nul&&nul->value.as.int_value==51&&hey_sds_length(nul->key)==8,"counted key survives source retirement");
    check(hey_sds_refs(result.as.json_value->entries[0].key)==1,"surviving key has exactly one credit");
    hey_value_release(result);
  }
  HeyValue left=make_obj2("overlap long key",hey_int(1),"prefix",hey_int(2));
  HeyValue right=make_obj2("overlap long key",hey_int(9),"tail long key",hey_int(3));
  const char *first=left.as.json_value->entries[0].key,*last=right.as.json_value->entries[1].key;
  HeyValue merged=spread_merge(hey_value_clone(left),hey_value_clone(right));
  check(merged.as.json_value->count==3&&merged.as.json_value->entries[0].key==first,"replacement preserves original key and position");
  check(merged.as.json_value->entries[2].key==last,"new merge key is retained from right");
  check(merged.as.json_value->entries[0].value.as.int_value==9,"later value replaces earlier");
  hey_value_release(left);hey_value_release(right);hey_value_release(merged);
}
static void aliases(void){
  HeyValue *box=hey_llvm_box_value(map());HeyValue alias=hey_value_clone(*box);
  box=hey_llvm_json_spread_value_owned_take(box,box);
  check(box->as.json_value->count==42&&alias.as.json_value->count==42,"same-box spread is finite and stable");
  check(box->as.json_value->entries[0].key==alias.as.json_value->entries[0].key,"same-box spread preserves key lifetime");
  hey_llvm_release_value_ptr(box);hey_value_release(alias);
  HeyValue parent=hey_json_empty_object();parent=hey_json_put_key(parent,"nested",map());
  box=hey_llvm_box_value(parent);HeyValue parent_alias=hey_value_clone(*box);HeyValue *child=hey_json_find_value(box->as.json_value,"nested");
  const char *child_key=child->as.json_value->entries[0].key;
  box=hey_llvm_json_spread_value_owned_take(box,child);
  check(box->as.json_value->count==43,"borrowed-field source survives destination COW");
  check(box->as.json_value->entries[1].key==child_key,"borrowed-field key retains source credit");
  check(box->as.json_value!=parent_alias.as.json_value&&parent_alias.as.json_value->count==1,"parent alias forces genuine COW and preserves original field");
  hey_llvm_release_value_ptr(box);hey_value_release(parent_alias);
  HeyValue s=map();HeyValue same=spread_merge(hey_value_clone(s),hey_value_clone(s));
  check(same.as.json_value->count==s.as.json_value->count,"same-map merge neither duplicates nor drops entries");
  hey_value_release(same);hey_value_release(s);
}
static void static_sources(void){
  static const char *const keys[]={"static first key","static second key"};
  HeyJsonObject *shaped=hey_json_shaped_new(keys,2);hey_json_shaped_values(shaped)[0]=hey_int(7);hey_json_shaped_values(shaped)[1]=hey_int(8);
  HeyValue s=hey_json_value_take(shaped),r=transfer(0,s);
  check(r.as.json_value->keys_borrowed&&r.as.json_value->entries[0].key==keys[0],"shaped keys remain static, not SDS headers");
  hey_value_release(s);r=hey_json_put_key(r,"dynamic added key",hey_int(9));
  check(!r.as.json_value->keys_borrowed&&hey_json_find_value(r.as.json_value,keys[0])->as.int_value==7,"mixed static/owned keys promote safely");hey_value_release(r);
  HeyJsonObject *raw=hey_json_object_new();hey_json_object_set_take_static(raw,keys[0],hey_int(21));s=hey_json_value_take(raw);
  r=transfer(1,s);hey_value_release(s);check(r.as.json_value->keys_borrowed&&r.as.json_value->entries[0].key==keys[0],"ordinary raw static key remains borrowed");hey_value_release(r);
}
static void nested(void){
  HeyValue left=make_obj2("nested long key",make_obj2("old child key",hey_int(1),NULL,hey_nil()),NULL,hey_nil());
  HeyValue right=make_obj2("nested long key",make_obj2("new child key",hey_int(2),NULL,hey_nil()),"new outer key",hey_int(3));
  HeyValue result=deep_spread_merge(hey_value_clone(left),hey_value_clone(right));
  HeyValue *r=hey_json_find_value(result.as.json_value,"nested long key"),*b=hey_json_find_value(right.as.json_value,"nested long key");
  check(r->as.json_value->count==2&&b->as.json_value->count==1,"deep merge preserves source child map");
  check(r->as.json_value->entries[1].key==b->as.json_value->entries[0].key,"deep merge retains nested right key");
  hey_value_release(left);hey_value_release(right);check(hey_json_find_value(r->as.json_value,"new child key")->as.int_value==2,"deep result retains children");hey_value_release(result);
  void *region=hey_region_push();HeyValue source=map();hey_region_pop(region);
  result=transfer(0,source);hey_value_release(source);
  check(hey_json_find_value(result.as.json_value,"ordinary immutable long key number 9")->as.int_value==9,"key and value survive source region retirement");hey_value_release(result);
}
static void mixed(void){
  static const char *const names[]={"overlap long key","static tail key"};
  HeyJsonObject *raw=hey_json_shaped_new(names,2);hey_json_shaped_values(raw)[0]=hey_int(1);hey_json_shaped_values(raw)[1]=hey_int(2);
  HeyValue left=hey_json_value_take(raw),right=make_obj2("overlap long key",hey_int(9),"owned tail key",hey_int(3));
  const char *owned=right.as.json_value->entries[1].key;
  HeyValue result=spread_merge(hey_value_clone(left),hey_value_clone(right));
  check(!result.as.json_value->keys_borrowed&&result.as.json_value->entries[2].key==owned,"SDS transfer promotes static destination and retains new key");
  check(!strcmp(result.as.json_value->entries[0].key,names[0])&&hey_json_value_at(left.as.json_value,0)->as.int_value==1,"mixed duplicate preserves position and static source");
  hey_value_release(left);hey_value_release(right);check(hey_sds_refs(owned)==1,"mixed retained SDS key outlives source");hey_value_release(result);
  HeyValue destination=map();raw=hey_json_shaped_new(names,2);hey_json_shaped_values(raw)[0]=hey_int(5);hey_json_shaped_values(raw)[1]=hey_int(6);right=hey_json_value_take(raw);
  result=spread_merge(hey_value_clone(destination),hey_value_clone(right));
  check(!result.as.json_value->keys_borrowed&&result.as.json_value->index!=NULL,"static source into indexed SDS map keeps indexed owned form");
  HeyJsonPair *pair=hey_json_find_pair_range(result.as.json_value,names[1],strlen(names[1]));check(pair&&pair->key!=names[1]&&hey_sds_length(pair->key)==strlen(names[1]),"raw static key is copied when destination requires SDS");
  hey_value_release(right);hey_value_release(destination);check(hey_json_find_value(result.as.json_value,names[1])->as.int_value==6,"mixed static insertion survives sources");hey_value_release(result);
  HeyValue elems[2]={hey_int(1),hey_int(2)};
  HeyValue child=make_obj2("nested",hey_string("replacement string with owned bytes"),"array field",hey_json_array_new_values(2,elems));
  HeyValue parent=hey_json_put_key(hey_json_empty_object(),"nested",child);HeyValue alias=hey_value_clone(parent);
  HeyValue *boxed=hey_llvm_box_value(parent);HeyValue *borrow=hey_json_find_value(boxed->as.json_value,"nested");
  boxed=hey_llvm_json_spread_value_owned_take(boxed,borrow);
  check(hey_json_find_value(boxed->as.json_value,"nested")->kind==HEY_STRING,"spread can replace the parent field that holds its source");
  check(hey_json_find_value(alias.as.json_value,"nested")->kind==HEY_JSON,"shared parent retains original source object");
  HeyValue *array=hey_json_find_value(boxed->as.json_value,"array field");HeyValue appended=hey_json_push(hey_value_clone(*array),hey_int(3));
  check(array->as.array_value->count==2&&appended.as.array_value->count==3,"transferred heap arrays retain ordinary COW isolation");
  hey_value_release(appended);hey_value_release(alias);hey_llvm_release_value_ptr(boxed);
}

/* A missing delete must not copy the surviving map. This also exercises the
 * borrowed LLVM ABI: it retains its argument, so unique-only mutation cannot
 * remove that allocation. A subsequent write must still obey ordinary COW. */
static HeyValue delete_absent(int route, HeyValue source) {
  if (route == 0) return hey_json_delete(hey_value_clone(source), hey_string("absent key with owned backing"));
  if (route == 1) return delete_cstr(hey_value_clone(source), "absent");
  HeyValue *receiver = hey_llvm_box_value(hey_value_clone(source));
  HeyValue *key = hey_llvm_box_value(hey_string("absent key with owned backing"));
  HeyValue *deleted = hey_llvm_json_delete_value(receiver, key);
  HeyValue result = hey_value_clone(*deleted);
  hey_llvm_release_value_ptr(deleted);
  hey_llvm_release_value_ptr(key);
  hey_llvm_release_value_ptr(receiver);
  return result;
}
static void check_missing_delete(HeyValue source) {
  const size_t count = hey_json_object_count(source.as.json_value);
  for (int route = 0; route < 3; route++) {
    HeyValue result = delete_absent(route, source);
    check(source.as.json_value ? result.as.json_value == source.as.json_value :
          result.as.json_value != NULL, "absent delete preserves the caller's backing after clone");
    check(hey_json_object_count(result.as.json_value) == count, "absent delete preserves all fields");
    result = hey_json_put_key(result, "after no-op", hey_int(99));
    check(hey_json_object_count(source.as.json_value) == count, "later COW write preserves the original alias");
    check(hey_json_find_value(source.as.json_value, "after no-op") == NULL, "no-op result does not make source mutable through an alias");
    check(hey_json_find_value(result.as.json_value, "after no-op")->as.int_value == 99, "no-op result supports normal later writes");
    hey_value_release(result);
  }
  hey_value_release(source);
}
static void missing_delete(void) {
  HeyValue empty = hey_json_delete(hey_json_value_take(NULL), hey_string("missing owned key backing"));
  check(empty.kind == HEY_JSON && empty.as.json_value == NULL,
        "generic null-backed miss transfers its input without materialization");
  hey_value_release(empty);
  empty = delete_cstr(hey_json_value_take(NULL), "missing");
  check(empty.kind == HEY_JSON && empty.as.json_value == NULL,
        "C-string null-backed miss transfers its input without materialization");
  hey_value_release(empty);
  check_missing_delete(hey_json_empty_object());
  check_missing_delete(hey_json_value_take(NULL));
  check_missing_delete(make_obj2("present", hey_nil(), "other", hey_int(2)));
  {
    HeyValue elems[2] = {hey_int(1), hey_int(2)};
    check_missing_delete(make_obj2("child", make_obj2("values", hey_json_array_new_values(2, elems), NULL, hey_nil()),
                                   "text", hey_string("long independently owned string value")));
  }
  check_missing_delete(map()); /* Indexed, counted-NUL and Unicode keys. */
  static const char *const keys[] = {"first", "last"};
  HeyJsonObject *shaped = hey_json_shaped_new(keys, 2);
  hey_json_shaped_values(shaped)[0] = hey_int(1);
  hey_json_shaped_values(shaped)[1] = hey_int(2);
  check_missing_delete(hey_json_value_take(shaped));
  HeyJsonObject *borrowed = hey_json_object_new();
  hey_json_object_set_take_static(borrowed, "first", hey_int(1));
  check_missing_delete(hey_json_value_take(borrowed));
  void *region = hey_region_push();
  HeyValue regional = map();
  hey_region_pop(region);
  check_missing_delete(regional);

  HeyJsonObject *src_obj = hey_json_object_new();
  hey_json_object_set_take(src_obj, "present", hey_nil());
  hey_json_object_set_take(src_obj, "", hey_int(8));
  hey_json_object_set_take(src_obj, "12", hey_int(9));
  HeyValue source = hey_json_value_take(src_obj);
  HeyValue result = hey_json_delete(hey_value_clone(source), hey_string("present"));
  check(hey_json_object_count(result.as.json_value) == 2 &&
        hey_json_find_value(result.as.json_value, "present") == NULL, "present nil field is deleted, not mistaken for a miss");
  check(hey_json_find_value(source.as.json_value, "present") != NULL, "present deletion preserves shared source");
  hey_value_release(result);
  source = hey_json_put(source, hey_int(12), hey_int(121));
  result = hey_json_delete(hey_value_clone(source), hey_int(12));
  {
    HeyValue k12 = hey_int(12);
    check(!hey_json_has_borrowed(&result, &k12) &&
          hey_json_find_value(result.as.json_value, "12")->as.int_value == 9, "numeric deletion does not delete the distinct String key");
  }
  hey_value_release(result);
  result = hey_json_delete(hey_value_clone(source), hey_int(13));
  check(result.as.json_value == source.as.json_value, "absent numeric key uses the no-op path");
  hey_value_release(result);
  result = delete_cstr(hey_value_clone(source), NULL);
  check(hey_json_find_value(result.as.json_value, "") == NULL, "null C-string key still denotes the empty key");
  hey_value_release(result);
  hey_value_release(source);

  source = map();
  result = hey_json_delete(hey_value_clone(source), hey_string("nul"));
  check(result.as.json_value == source.as.json_value, "NUL prefix is not the counted key");
  hey_value_release(result);
  result = delete_range(hey_value_clone(source), "nul\0tail", 8);
  check(hey_json_object_count(result.as.json_value) == 41 &&
        hey_json_find_value_range(result.as.json_value, "nul\0tail", 8) == NULL, "counted-NUL present key is removed exactly");
  hey_value_release(result);
  result = delete_cstr(hey_value_clone(source), "\316\251_unicode_key");
  check(hey_json_object_count(result.as.json_value) == 41, "Unicode present key is removed");
  hey_value_release(result);
  hey_value_release(source);

  source = map();
  (void)hey_json_find_value(source.as.json_value, "absent"); /* Warm the existing index. */
  unsigned long long before = hey_alloc_shard_total(HEY_SHARD_XMALLOC_CALLS);
  unsigned long long bytes_before = hey_alloc_shard_total(HEY_SHARD_XMALLOC_BYTES);
  for (int iteration = 0; iteration < 4096; iteration++)
    source = delete_cstr(source, "absent");
  unsigned long long calls = hey_alloc_shard_total(HEY_SHARD_XMALLOC_CALLS) - before;
  unsigned long long bytes = hey_alloc_shard_total(HEY_SHARD_XMALLOC_BYTES) - bytes_before;
  printf("MISSING_DELETE_COST iterations=4096 keys=42 allocation_calls=%llu allocation_bytes=%llu\n", calls, bytes);
  check(calls == 0 && bytes == 0, "repeated missing deletes allocate no replacement maps");
  check(hey_json_object_count(source.as.json_value) == 42, "allocation workload preserves all 42 entries");
  hey_value_release(source);
}

static HeyValue missing_delete_lifetime_map(int layout) {
  static const char *const keys[] = {"number", "text", "nested"};
  void *region = layout == 3 ? hey_region_push() : NULL;
  HeyValue elements[] = {hey_int(11), hey_int(22)};
  HeyValue values[] = {hey_int(7), hey_string("owned text retained after the original map dies"),
                       hey_json_array_new_values(2, elements)};
  HeyValue result;
  if (layout == 2) {
    HeyJsonObject *object = hey_json_shaped_new(keys, 3);
    for (unsigned i = 0; i < 3; i++) hey_json_shaped_values(object)[i] = values[i];
    result = hey_json_value_take(object);
  } else {
    HeyJsonObject *object = hey_json_object_new();
    for (unsigned i = 0; i < 3; i++) hey_json_object_set_take_static(object, keys[i], values[i]);
    if (layout == 1) {
      for (unsigned i = 0; i < 40; i++) {
        char key[48]; snprintf(key, sizeof key, "indexed lifetime field %u", i);
        hey_json_object_set_take(object, key, hey_int(i));
      }
    }
    result = hey_json_value_take(object);
  }
  if (region) hey_region_pop(region);
  return result;
}

static void check_missing_delete_lifetime_fields(HeyValue value, int layout, long number) {
  HeyJsonObject *object = value.as.json_value;
  size_t expected_count = layout == 1 ? 43u : 3u;
  check(value.kind == HEY_JSON && hey_json_object_count(object) == expected_count,
        "source-first retirement preserves the complete returned map");
  HeyValue *field = hey_json_find_value(object, "number");
  check(field && field->kind == HEY_INT && field->as.int_value == number,
        "source-first returned scalar has the independently expected value");
  field = hey_json_find_value(object, "text");
  check(field && field->kind == HEY_STRING &&
        hey_string_value_compare_cstr(field, "owned text retained after the original map dies") == 0,
        "returned heap String outlives its source map");
  field = hey_json_find_value(object, "nested");
  check(field && field->kind == HEY_ARRAY && field->as.array_value->count == 2 &&
        hey_json_array_get_elem(field->as.array_value, 0).kind == HEY_INT &&
        hey_json_array_get_elem(field->as.array_value, 0).as.int_value == 11 &&
        hey_json_array_get_elem(field->as.array_value, 1).kind == HEY_INT &&
        hey_json_array_get_elem(field->as.array_value, 1).as.int_value == 22,
        "returned nested Array outlives its source map");
  if (layout == 1) {
    field = hey_json_find_value(object, "indexed lifetime field 39");
    check(field && field->kind == HEY_INT && field->as.int_value == 39,
          "indexed lookup remains valid after source-first retirement");
  }
}

static void missing_delete_lifetime(void) {
  for (int layout = 0; layout < 4; layout++) {
    for (int route = 0; route < 3; route++) {
      for (int keep_alias = 0; keep_alias < 2; keep_alias++) {
        HeyValue source = missing_delete_lifetime_map(layout);
        HeyValue alias = keep_alias ? hey_value_clone(source) : hey_nil();
        HeyValue result = delete_absent(route, source);
        hey_value_release(source);
        check_missing_delete_lifetime_fields(result, layout, 7);
        result = hey_json_put_key(result, "number", hey_int(99));
        check_missing_delete_lifetime_fields(result, layout, 99);
        if (keep_alias) check_missing_delete_lifetime_fields(alias, layout, 7);
        hey_value_release(alias);
        hey_value_release(result);
      }
    }
  }
}

static void missing_delete_credit_cycle(int route) {
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take_static(object, "scalar", hey_int(31));
  hey_json_object_set_take_static(object, "other", hey_int(47));
  HeyValue source = hey_json_value_take(object);
  HeyValue result = delete_absent(route, source);
  check(result.as.json_value == object && object->refs == 2,
        "missing delete has exactly source and returned map credits");
  hey_value_release(source);
  check(result.as.json_value->refs == 1,
        "source retirement leaves exactly the returned map credit");
  hey_value_release(result);
}

static void missing_delete_balance(void) {
  for (int route = 0; route < 3; route++) missing_delete_credit_cycle(route);
#ifndef HEY_SMALL_CACHE_OFF
  size_t before[HEY_SMALL_CLASSES], after[HEY_SMALL_CLASSES];
  hey_small_debug_live(before);
#endif
  for (int repeat = 0; repeat < 512; repeat++)
    for (int route = 0; route < 3; route++) missing_delete_credit_cycle(route);
#ifndef HEY_SMALL_CACHE_OFF
  hey_small_debug_live(after);
  for (unsigned i = 0; i < HEY_SMALL_CLASSES; i++)
    check(before[i] == after[i], "repeated scalar-only misses conserve pooled map blocks");
  puts("MISSING_DELETE_BALANCE routes=3 iterations=512 exact_credits=checked pooled_blocks=checked");
#else
  puts("MISSING_DELETE_BALANCE routes=3 iterations=512 exact_credits=checked pooled_blocks=not-used");
#endif
}

static void balance(void){
  for(int i=0;i<5;i++){HeyValue a=map(),b=transfer(i,a);hey_value_release(a);hey_value_release(b);}
  size_t before[HEY_SMALL_CLASSES],after[HEY_SMALL_CLASSES];hey_small_debug_live(before);
  for(int j=0;j<100;j++)for(int i=0;i<5;i++){HeyValue a=map(),b=transfer(i,a);hey_value_release(a);hey_value_release(b);}
  hey_small_debug_live(after);for(unsigned i=0;i<HEY_SMALL_CLASSES;i++)check(before[i]==after[i],"allocator classes balance after all transfer routes");
}
int main(int argc,char **argv){
  hey_runtime_init();const char *scenario=argc>1?argv[1]:"transfers";
  if(!strcmp(scenario,"transfers"))transfers();else if(!strcmp(scenario,"aliases"))aliases();else if(!strcmp(scenario,"static"))static_sources();else if(!strcmp(scenario,"nested"))nested();else if(!strcmp(scenario,"balance"))balance();else if(!strcmp(scenario,"mixed"))mixed();else if(!strcmp(scenario,"missing-delete"))missing_delete();else if(!strcmp(scenario,"missing-lifetime"))missing_delete_lifetime();else if(!strcmp(scenario,"missing-balance"))missing_delete_balance();else return 64;
  hey_runtime_shutdown();printf("JSON_KEY_TRANSFER %s scenario=%s checks=%d\n",failed?"FAIL":"PASS",scenario,checks);return failed?91:0;
}
