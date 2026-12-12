#include "../../../runtime/jyt_runtime_bundle.c"
static int checks;
static void require(int okay,const char *why) {
  checks++;
  if(!okay){fprintf(stderr,"FAIL reader consumers: %s\n",why);exit(3);}
}
static void bytes_equal(const JytValue *value,const char *data,size_t length,const char *why) {
  require(value->kind==JYT_STRING && jyt_string_length(value)==length &&
          (!length || !memcmp(jyt_string_value_data(value),data,length)),why);
}
static int result_ok(JytValue value) {
  JytValue ok=jyt_json_get_key_borrowed(&value,"ok");
  int yes=ok.kind==JYT_BOOL && ok.as.bool_value;
  jyt_value_release(ok);return yes;
}
static int result_error_code(JytValue value,const char *expected) {
  if (value.kind!=JYT_JSON || result_ok(value)) return 0;
  JytValue kind=jyt_json_get_key_borrowed(&value,"kind");
  JytValue code=jyt_json_get_key_borrowed(&value,"code");
  int match=kind.kind==JYT_STRING && jyt_string_value_compare_cstr(&kind,"result")==0 &&
            code.kind==JYT_STRING && jyt_string_value_compare_cstr(&code,expected)==0;
  jyt_value_release(kind);jyt_value_release(code);return match;
}
static void clobber(void) { volatile unsigned char stack[4096]; for(size_t i=0;i<sizeof(stack);i++)stack[i]=(unsigned char)i; }
static char *failed_path_observer, *failed_sibling_observer;
static void fail_with_owned_nul_path(void) {
  const char bytes[] = "owned-path\0with-tail-and-long-storage";
  JytValue path = jyt_string_from_range(bytes,sizeof(bytes)-1);
  JytValue mode = jyt_string("owned sibling mode long storage");
  failed_path_observer = jyt_sds_from_value(&path);
  failed_sibling_observer = jyt_sds_from_value(&mode);
  (void)jyt_file_open_builtin(path,mode);
  require(0,"NUL file path returned in ordinary recovery");
}
static void fail_after_path_loan(void) {
  JytValue path = jyt_string("missing-owned-path-with-long-storage");
  JytValue offset = jyt_string("owned invalid offset long storage");
  failed_path_observer = jyt_sds_from_value(&path);
  failed_sibling_observer = jyt_sds_from_value(&offset);
  (void)jyt_read_range_builtin(path,offset,jyt_int(1));
  require(0,"invalid read offset returned in ordinary recovery");
}
static void check_owned_failure(void (*invoke)(void), JytFailureKind kind) {
  int before_global_count = jyt_runtime_error_count();
  int before_unit_count = jyt_thread_errors.count;
  JytFrameCleanup *before = jyt_thread_errors.frames;
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) invoke();
  else jyt_runtime_recovery_pop(&recovery,1);
  require(jyt_thread_errors.frames==before,"failure restores C shadow frames");
  /* Ordinary recovery increments the logical thread/unit count before jumping;
   * the public unhandled-process count increments only after that jump branch. */
  require(jyt_thread_errors.count==before_unit_count+1 && jyt_runtime_last_failure_kind()==kind,"one routed failure preserves reason");
  require(jyt_runtime_error_count()==before_global_count,"handled recovery does not increment unhandled process count");
  require(jyt_sds_refs(failed_path_observer)==1,"failure discharges original path and loan credits");
  require(jyt_sds_refs(failed_sibling_observer)==1,"failure discharges sibling argument credit");
  jyt_sds_release(failed_path_observer);jyt_sds_release(failed_sibling_observer);
}
int main(int argc,char **argv) {
  require(argc==2 && chdir(argv[1])==0,"private fixture directory");
  jyt_runtime_init();
  require(jyt_rc_assert_enabled && jyt_alloc_stats_enabled,"RC and allocation diagnostics are active");
  JytFrameCleanup *entry_frames = jyt_thread_errors.frames;
  const char data[]="abcdefghijklm";const size_t lengths[]={0,1,12,13};
  for(size_t i=0;i<4;i++) {
    JytValue value=jyt_string_from_range(data,lengths[i]);
    char *copy=jyt_value_to_owned_cstr(value);
    require(strlen(copy)==lengths[i] && !memcmp(copy,data,lengths[i]),"owned render0/1/12/13 terminated");free(copy);
    size_t length=0;const char *diagnostic=NULL;
    const char *borrow=jyt_text_operand(&value,&length,"bad",&diagnostic);
    clobber();
    require(!diagnostic && length==lengths[i] && !memcmp(borrow,data,length),"returned text view borrows caller address");
    const unsigned char *byte_data=NULL;size_t byte_length=0;char *owned=NULL;
    require(jyt_io_bytes_view(&value,&byte_data,&byte_length,&owned) && byte_length==length && !memcmp(byte_data,data,length),"I/O byte view borrows caller address");
    free(owned); int order_ok=0;
    JytValue same=jyt_string_from_range(data,length);
    require(jyt_value_equal_raw(value,same) && jyt_compare_raw(value,same,&order_ok)==0 && order_ok,"counted equality/order");
    jyt_value_release(same);jyt_value_release(value);
  }
  const char binary[]={'a',0,'b'};
  JytValue value=jyt_string_from_range(binary,sizeof(binary));
  char *copy=jyt_value_to_owned_cstr(value);
  require(!memcmp(copy,binary,sizeof(binary)) && copy[sizeof(binary)]==0,"owned render preserves NUL payload plus terminator");free(copy);
  int order_ok=0; JytValue other=jyt_string("a");require(!jyt_value_equal_raw(value,other) && jyt_compare_raw(value,other,&order_ok)>0 && order_ok,"NUL suffix not equal to C prefix");jyt_value_release(other);
  JytValue joined=hey_join_builtin(jyt_json_push(jyt_json_push(jyt_json_empty_array(),jyt_value_clone(value)),jyt_string("x")),jyt_string("/"));
  const char joined_bytes[]={'a',0,'b','/','x'};bytes_equal(&joined,joined_bytes,sizeof(joined_bytes),"join preserves counted payload");jyt_value_release(joined);
  JytValue clock=hey_sync_clock_builtin(jyt_int(1),jyt_int(0),jyt_value_clone(value));
  JytValue device=hey_sync_object_field(clock,"device_id");bytes_equal(&device,binary,sizeof(binary),"Sync device retains counted NUL data");jyt_value_release(device);
  JytValue shorter_clock=hey_sync_clock_builtin(jyt_int(1),jyt_int(0),jyt_string("a"));
  JytValue order=hey_sync_compare_clock_builtin(jyt_value_clone(clock),shorter_clock);require(order.kind==JYT_INT && order.as.int_value>0,"Sync ordering includes NUL suffix");jyt_value_release(order);
  JytValue first=hey_sync_first_revision_builtin(jyt_value_clone(value),jyt_int(1),jyt_value_clone(clock),jyt_value_clone(value));
  JytValue next=hey_sync_edit_builtin(jyt_value_clone(first),jyt_int(2),jyt_value_clone(clock),jyt_string("a"));
  JytValue ancestors=hey_sync_object_field(next,"ancestors");require(hey_sync_array_contains_string(ancestors,&value),"Sync ancestry retains full revision ID"); JytValue prefix_id=jyt_string("a");require(!hey_sync_array_contains_string(ancestors,&prefix_id),"Sync ancestry rejects equal C prefix");jyt_value_release(prefix_id);jyt_value_release(ancestors);
  jyt_value_release(first);jyt_value_release(next);jyt_value_release(clock);jyt_value_release(value);
  JytValue parsed=jyt_parse_fixed_builtin(jyt_string("123456789.12"),jyt_int(2));require(parsed.kind==JYT_INT && parsed.as.int_value==12345678912L,"inline12 bounded fixed scanner");jyt_value_release(parsed);
  parsed=jyt_parse_int_builtin(jyt_string("123456789012"));require(parsed.kind==JYT_INT && parsed.as.int_value==123456789012L,"inline12 terminated integer scanner");jyt_value_release(parsed);
  /* Twelve-byte path has no inline terminator: fopen must receive an owned loan. */
  const char path[]="reader-sso12";require(sizeof(path)-1==12,"fixture path length12");
  JytValue written=jyt_path_write_atomic_builtin(jyt_string(path),jyt_string("contents"));require(result_ok(written),"atomic write path12");jyt_value_release(written);
  JytValue read=jyt_read_range_builtin(jyt_string(path),jyt_int(0),jyt_int(8));bytes_equal(&read,"contents",8,"read path12");jyt_value_release(read);
  JytValue metadata=jyt_path_metadata_builtin(jyt_string(path));JytValue exists=jyt_json_get_key_borrowed(&metadata,"exists");require(exists.kind==JYT_BOOL&&exists.as.bool_value,"stat path12");jyt_value_release(exists);jyt_value_release(metadata);
  JytValue digest=jyt_crypto_sha256_file_builtin(jyt_string(path));require(result_ok(digest),"hash path12");jyt_value_release(digest);
  require(unlink(path)==0,"remove private fixture file");
  JytValue args=jyt_json_push(jyt_json_empty_array(),jyt_string("native-build-dir"));
  JytValue package=hey_packages_command_builtin(args);require(result_ok(package),"package command loans survive consumed args");jyt_value_release(package);
  args=jyt_json_push(jyt_json_push(jyt_json_empty_array(),jyt_string("verify-install")),jyt_string(path));
  package=hey_packages_command_builtin(args);require(result_error_code(package,"install_metadata_missing"),"invalid package path remains exact Result error");jyt_value_release(package);
args=jyt_json_push(jyt_json_empty_array(),jyt_string("unknown-command"));
package=hey_packages_command_builtin(args);require(result_error_code(package,"package_usage"),"invalid command remains exact Result error");jyt_value_release(package);
args=jyt_json_push(jyt_json_push(jyt_json_empty_array(),jyt_string("digest")),jyt_string("."));
package=hey_packages_command_builtin(args);require(result_error_code(package,"package_invalid"),"missing manifest remains exact Result error");jyt_value_release(package);
  JytValue symbol=jyt_string_from_range("Text\0unknown",12);JytValue docs=hey_docs_lookup_builtin(symbol);JytValue code=jyt_json_get_key_borrowed(&docs,"code");require(code.kind==JYT_STRING&&jyt_string_value_compare_cstr(&code,"unknown_symbol")==0,"Docs NUL lookup keeps structured unknown error");jyt_value_release(code);JytValue message=jyt_json_get_key_borrowed(&docs,"error");require(jyt_string_length(&message)==strlen("unknown doc symbol: ")+12,"Docs unknown diagnostic retains counted bytes");jyt_value_release(message);jyt_value_release(docs);
  require(jyt_thread_errors.frames==entry_frames,"all normal reader exits balance shadow frames");
  /* Existing cstr preflight publishes jyt_runtime_error (NATIVE), not conversion. */
  check_owned_failure(fail_with_owned_nul_path,JYT_FAILURE_NATIVE);
  check_owned_failure(fail_after_path_loan,JYT_FAILURE_NATIVE);
  jyt_runtime_shutdown();printf("reader consumers PASS checks=%d\n",checks);return 0;
}
