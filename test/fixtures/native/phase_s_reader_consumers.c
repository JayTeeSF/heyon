#include "../../../runtime/hey_runtime_bundle.c"
static int checks;
static void require(int okay,const char *why) {
  checks++;
  if(!okay){fprintf(stderr,"FAIL reader consumers: %s\n",why);exit(3);}
}
static void bytes_equal(const HeyValue *value,const char *data,size_t length,const char *why) {
  require(value->kind==HEY_STRING && hey_string_length(value)==length &&
          (!length || !memcmp(hey_string_value_data(value),data,length)),why);
}
static int result_ok(HeyValue value) {
  HeyValue ok=hey_json_get_key_borrowed(&value,"ok");
  int yes=ok.kind==HEY_BOOL && ok.as.bool_value;
  hey_value_release(ok);return yes;
}
static int result_error_code(HeyValue value,const char *expected) {
  if (value.kind!=HEY_JSON || result_ok(value)) return 0;
  HeyValue kind=hey_json_get_key_borrowed(&value,"kind");
  HeyValue code=hey_json_get_key_borrowed(&value,"code");
  int match=kind.kind==HEY_STRING && hey_string_value_compare_cstr(&kind,"result")==0 &&
            code.kind==HEY_STRING && hey_string_value_compare_cstr(&code,expected)==0;
  hey_value_release(kind);hey_value_release(code);return match;
}
static void clobber(void) { volatile unsigned char stack[4096]; for(size_t i=0;i<sizeof(stack);i++)stack[i]=(unsigned char)i; }
static char *failed_path_observer, *failed_sibling_observer;
static void fail_with_owned_nul_path(void) {
  const char bytes[] = "owned-path\0with-tail-and-long-storage";
  HeyValue path = hey_string_from_range(bytes,sizeof(bytes)-1);
  HeyValue mode = hey_string("owned sibling mode long storage");
  failed_path_observer = hey_sds_from_value(&path);
  failed_sibling_observer = hey_sds_from_value(&mode);
  (void)hey_file_open_builtin(path,mode);
  require(0,"NUL file path returned in ordinary recovery");
}
static void fail_after_path_loan(void) {
  HeyValue path = hey_string("missing-owned-path-with-long-storage");
  HeyValue offset = hey_string("owned invalid offset long storage");
  failed_path_observer = hey_sds_from_value(&path);
  failed_sibling_observer = hey_sds_from_value(&offset);
  (void)hey_read_range_builtin(path,offset,hey_int(1));
  require(0,"invalid read offset returned in ordinary recovery");
}
static void check_owned_failure(void (*invoke)(void), HeyFailureKind kind) {
  int before_global_count = hey_runtime_error_count();
  int before_unit_count = hey_thread_errors.count;
  HeyFrameCleanup *before = hey_thread_errors.frames;
  HeyRuntimeRecovery recovery;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) invoke();
  else hey_runtime_recovery_pop(&recovery,1);
  require(hey_thread_errors.frames==before,"failure restores C shadow frames");
  /* Ordinary recovery increments the logical thread/unit count before jumping;
   * the public unhandled-process count increments only after that jump branch. */
  require(hey_thread_errors.count==before_unit_count+1 && hey_runtime_last_failure_kind()==kind,"one routed failure preserves reason");
  require(hey_runtime_error_count()==before_global_count,"handled recovery does not increment unhandled process count");
  require(hey_sds_refs(failed_path_observer)==1,"failure discharges original path and loan credits");
  require(hey_sds_refs(failed_sibling_observer)==1,"failure discharges sibling argument credit");
  hey_sds_release(failed_path_observer);hey_sds_release(failed_sibling_observer);
}
int main(int argc,char **argv) {
  require(argc==2 && chdir(argv[1])==0,"private fixture directory");
  hey_runtime_init();
  require(hey_rc_assert_enabled && hey_alloc_stats_enabled,"RC and allocation diagnostics are active");
  HeyFrameCleanup *entry_frames = hey_thread_errors.frames;
  const char data[]="abcdefghijklm";const size_t lengths[]={0,1,12,13};
  for(size_t i=0;i<4;i++) {
    HeyValue value=hey_string_from_range(data,lengths[i]);
    char *copy=hey_value_to_owned_cstr(value);
    require(strlen(copy)==lengths[i] && !memcmp(copy,data,lengths[i]),"owned render0/1/12/13 terminated");free(copy);
    size_t length=0;const char *diagnostic=NULL;
    const char *borrow=hey_text_operand(&value,&length,"bad",&diagnostic);
    clobber();
    require(!diagnostic && length==lengths[i] && !memcmp(borrow,data,length),"returned text view borrows caller address");
    const unsigned char *byte_data=NULL;size_t byte_length=0;char *owned=NULL;
    require(hey_io_bytes_view(&value,&byte_data,&byte_length,&owned) && byte_length==length && !memcmp(byte_data,data,length),"I/O byte view borrows caller address");
    free(owned); int order_ok=0;
    HeyValue same=hey_string_from_range(data,length);
    require(hey_value_equal_raw(value,same) && hey_compare_raw(value,same,&order_ok)==0 && order_ok,"counted equality/order");
    hey_value_release(same);hey_value_release(value);
  }
  const char binary[]={'a',0,'b'};
  HeyValue value=hey_string_from_range(binary,sizeof(binary));
  char *copy=hey_value_to_owned_cstr(value);
  require(!memcmp(copy,binary,sizeof(binary)) && copy[sizeof(binary)]==0,"owned render preserves NUL payload plus terminator");free(copy);
  int order_ok=0; HeyValue other=hey_string("a");require(!hey_value_equal_raw(value,other) && hey_compare_raw(value,other,&order_ok)>0 && order_ok,"NUL suffix not equal to C prefix");hey_value_release(other);
  HeyValue joined=hey_join_builtin(hey_json_push(hey_json_push(hey_json_empty_array(),hey_value_clone(value)),hey_string("x")),hey_string("/"));
  const char joined_bytes[]={'a',0,'b','/','x'};bytes_equal(&joined,joined_bytes,sizeof(joined_bytes),"join preserves counted payload");hey_value_release(joined);
  HeyValue clock=hey_sync_clock_builtin(hey_int(1),hey_int(0),hey_value_clone(value));
  HeyValue device=hey_sync_object_field(clock,"device_id");bytes_equal(&device,binary,sizeof(binary),"Sync device retains counted NUL data");hey_value_release(device);
  HeyValue shorter_clock=hey_sync_clock_builtin(hey_int(1),hey_int(0),hey_string("a"));
  HeyValue order=hey_sync_compare_clock_builtin(hey_value_clone(clock),shorter_clock);require(order.kind==HEY_INT && order.as.int_value>0,"Sync ordering includes NUL suffix");hey_value_release(order);
  HeyValue first=hey_sync_first_revision_builtin(hey_value_clone(value),hey_int(1),hey_value_clone(clock),hey_value_clone(value));
  HeyValue next=hey_sync_edit_builtin(hey_value_clone(first),hey_int(2),hey_value_clone(clock),hey_string("a"));
  HeyValue ancestors=hey_sync_object_field(next,"ancestors");require(hey_sync_array_contains_string(ancestors,&value),"Sync ancestry retains full revision ID"); HeyValue prefix_id=hey_string("a");require(!hey_sync_array_contains_string(ancestors,&prefix_id),"Sync ancestry rejects equal C prefix");hey_value_release(prefix_id);hey_value_release(ancestors);
  hey_value_release(first);hey_value_release(next);hey_value_release(clock);hey_value_release(value);
  HeyValue parsed=hey_parse_fixed_builtin(hey_string("123456789.12"),hey_int(2));require(parsed.kind==HEY_INT && parsed.as.int_value==12345678912L,"inline12 bounded fixed scanner");hey_value_release(parsed);
  parsed=hey_parse_int_builtin(hey_string("123456789012"));require(parsed.kind==HEY_INT && parsed.as.int_value==123456789012L,"inline12 terminated integer scanner");hey_value_release(parsed);
  /* Twelve-byte path has no inline terminator: fopen must receive an owned loan. */
  const char path[]="reader-sso12";require(sizeof(path)-1==12,"fixture path length12");
  HeyValue written=hey_path_write_atomic_builtin(hey_string(path),hey_string("contents"));require(result_ok(written),"atomic write path12");hey_value_release(written);
  HeyValue read=hey_read_range_builtin(hey_string(path),hey_int(0),hey_int(8));bytes_equal(&read,"contents",8,"read path12");hey_value_release(read);
  HeyValue metadata=hey_path_metadata_builtin(hey_string(path));HeyValue exists=hey_json_get_key_borrowed(&metadata,"exists");require(exists.kind==HEY_BOOL&&exists.as.bool_value,"stat path12");hey_value_release(exists);hey_value_release(metadata);
  HeyValue digest=hey_crypto_sha256_file_builtin(hey_string(path));require(result_ok(digest),"hash path12");hey_value_release(digest);
  require(unlink(path)==0,"remove private fixture file");
  HeyValue args=hey_json_push(hey_json_empty_array(),hey_string("native-build-dir"));
  HeyValue package=hey_packages_command_builtin(args);require(result_ok(package),"package command loans survive consumed args");hey_value_release(package);
  args=hey_json_push(hey_json_push(hey_json_empty_array(),hey_string("verify-install")),hey_string(path));
  package=hey_packages_command_builtin(args);require(result_error_code(package,"install_metadata_missing"),"invalid package path remains exact Result error");hey_value_release(package);
args=hey_json_push(hey_json_empty_array(),hey_string("unknown-command"));
package=hey_packages_command_builtin(args);require(result_error_code(package,"package_usage"),"invalid command remains exact Result error");hey_value_release(package);
args=hey_json_push(hey_json_push(hey_json_empty_array(),hey_string("digest")),hey_string("."));
package=hey_packages_command_builtin(args);require(result_error_code(package,"package_invalid"),"missing manifest remains exact Result error");hey_value_release(package);
  HeyValue symbol=hey_string_from_range("Text\0unknown",12);HeyValue docs=hey_docs_lookup_builtin(symbol);HeyValue code=hey_json_get_key_borrowed(&docs,"code");require(code.kind==HEY_STRING&&hey_string_value_compare_cstr(&code,"unknown_symbol")==0,"Docs NUL lookup keeps structured unknown error");hey_value_release(code);HeyValue message=hey_json_get_key_borrowed(&docs,"error");require(hey_string_length(&message)==strlen("unknown doc symbol: ")+12,"Docs unknown diagnostic retains counted bytes");hey_value_release(message);hey_value_release(docs);
  require(hey_thread_errors.frames==entry_frames,"all normal reader exits balance shadow frames");
  /* Existing cstr preflight publishes hey_runtime_error (NATIVE), not conversion. */
  check_owned_failure(fail_with_owned_nul_path,HEY_FAILURE_NATIVE);
  check_owned_failure(fail_after_path_loan,HEY_FAILURE_NATIVE);
  hey_runtime_shutdown();printf("reader consumers PASS checks=%d\n",checks);return 0;
}
