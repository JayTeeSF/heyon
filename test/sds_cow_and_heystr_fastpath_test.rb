# Focused regression gate for general-purpose SDS slack/COW String append,
# buffered Streams.read_line fast path (UTF-8, CRLF/LF, NUL bytes, 64KB boundary, empty lines),
# unboxed HeyStr/i64 Map/Stream/Text helpers, one-block small literal storage,
# and cross-unit MIR worker specialization (LLVM + verified C emitter).
require 'json'
require 'open3'
require 'fileutils'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
ENV['XDG_CACHE_HOME'] ||= File.join(ROOT, 'build', 'cache')
ENV['TMPDIR'] ||= Dir.tmpdir
ENV['HEY_ROOT'] ||= ROOT
ENV['HEY_STDLIB_PATH'] ||= File.join(ROOT, 'stdlib')
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

DEFAULT_DRIVERS = [
  ENV['LLVM_PIPELINE'],
  ENV['VERIFY_PIPELINE'],
  ENV['OWNERSHIP_PIPELINE'],
  File.join(ROOT, 'build', 'evidence-out', 'pipeline'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-product'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-stage2'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-stage1')
].compact
DRIVER = File.expand_path(DEFAULT_DRIVERS.find { |p| File.executable?(p) } || DEFAULT_DRIVERS.first)

OUT = if ENV.key?('OUT')
        File.expand_path(ENV.fetch('OUT'))
      else
        File.join(ENV['TMPDIR'], "hey-sds-cow-heystr-test-#{Process.pid}")
      end
FileUtils.rm_rf(OUT)
FileUtils.mkdir_p(OUT)

def need(ok, message)
  raise message unless ok
end

OPENSSL_CFLAGS = `#{File.join(ROOT, 'bin/subcmds/heyon-openssl-flags')} cflags`.strip.split
OPENSSL_LIBS   = `#{File.join(ROOT, 'bin/subcmds/heyon-openssl-flags')} libs`.strip.split
DEAD_STRIP_FLAG = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'

RUNTIME_OBJ = if ENV['RUNTIME_OBJ'] && File.exist?(ENV['RUNTIME_OBJ'])
                File.expand_path(ENV['RUNTIME_OBJ'])
              else
                obj = File.join(OUT, 'hey_runtime_hooks.o')
                cmd = [
                  'clang', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                  '-fno-common', '-ffunction-sections', '-fdata-sections',
                  '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
                  '-c', File.join(ROOT, 'runtime/hey_runtime_bundle.c'), '-o', obj
                ]
                out_c, err_c, st_c = Open3.capture3(*cmd)
                raise "failed to compile hey_runtime_bundle.c:\n#{out_c}\n#{err_c}" unless st_c.success?
                obj
              end

def build_c_harness(name, c_source)
  c_path = File.join(OUT, "#{name}.c")
  bin_path = File.join(OUT, "#{name}.bin")
  File.write(c_path, c_source)
  cmd = [
    'clang', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
    '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
    c_path, RUNTIME_OBJ,
    DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin_path
  ]
  out, err, st = Open3.capture3(*cmd)
  need(st.success?, "#{name} C compile failed:\n#{out}\n#{err}")
  bin_path
end

def compile_hey_program(name, hey_source)
  hey_path = File.join(OUT, "#{name}.hey")
  ll  = File.join(OUT, "#{name}.ll")
  obj = File.join(OUT, "#{name}.o")
  bin = File.join(OUT, "#{name}.bin")
  File.write(hey_path, hey_source)

  out_p, err_p, st_p = Open3.capture3(DRIVER, 'compile-llvm', hey_path, ll)
  need(st_p.success?, "#{name} failed at compile-llvm:\n#{out_p}\n#{err_p}")

  out_c, err_c, st_c = Open3.capture3('clang', '-x', 'ir', '-Werror', '-Wno-override-module', '-O2', '-c', ll, '-o', obj)
  need(st_c.success?, "#{name} clang -x ir failed:\n#{out_c}\n#{err_c}")

  out_l, err_l, st_l = Open3.capture3(
    'clang', obj, RUNTIME_OBJ,
    DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin
  )
  need(st_l.success?, "#{name} link failed:\n#{out_l}\n#{err_l}")
  [File.read(ll), bin]
end

def compile_hey_c_program(name, hey_source)
  hey_path = File.join(OUT, "#{name}.hey")
  c_out = File.join(OUT, "#{name}.emit.c")
  bin   = File.join(OUT, "#{name}.cbin")
  File.write(hey_path, hey_source)

  out_p, err_p, st_p = Open3.capture3(DRIVER, 'compile-c', hey_path, c_out)
  need(st_p.success?, "#{name} failed at compile-c:\n#{out_p}\n#{err_p}")

  out_c, err_c, st_c = Open3.capture3(
    'clang', '-std=c11', '-O2', '-Wno-unused-function', '-Wno-unused-variable',
    "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
    c_out, RUNTIME_OBJ,
    DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin
  )
  need(st_c.success?, "#{name} HeyMirC clang compile failed:\n#{out_c}\n#{err_c}")
  [File.read(c_out), bin]
end

def run_bin(bin_path, *args, env: {})
  base_env = { 'HEY_RC_ASSERT' => '1', 'HEY_ALLOC_STATS' => '1' }.merge(env)
  Open3.capture3(base_env, bin_path, *args)
end

results = []

# ==============================================================================
# 1. C Runtime: SDS Geometric Slack Promotion, In-Place Append, COW, NUL & UTF-8
# ==============================================================================
c_sds_bin = build_c_harness('sds_slack_cow_unit', <<~'C')
  #include <stdio.h>
  #include <string.h>
  #include "hey_runtime.h"

  static long stat_get(const char *key) {
    HeyValue *a = hey_llvm_allocations_value();
    HeyStr k = hey_str_from_bytes(key, strlen(key));
    HeyValue *gv = hey_llvm_json_get_str_value(a, &k);
    long v = hey_llvm_checked_int_i64(gv);
    hey_llvm_release_value_ptr(gv);
    hey_llvm_string_release(&k);
    hey_llvm_release_value_ptr(a);
    return v;
  }

  int main(int argc, char **argv) {
    int force_shared_mode = (argc > 1 && strcmp(argv[1], "force_shared") == 0);
    hey_runtime_init();
    hey_allocations_reset();

    /* 1a. <= 12B stays inline HEY_STR_SHORT with 0 heap string backings */
    HeyStr s = hey_str_empty();
    HeyStr piece4 = hey_str_from_bytes("abcd", 4);
    s = hey_llvm_string_append_owned(&s, &piece4);
    s = hey_llvm_string_append_owned(&s, &piece4);
    hey_str_append(&s, "abcd", 4);
    if (hey_str_class(&s) != HEY_STR_SHORT || hey_str_length(&s) != 12) return 11;
    if (memcmp(hey_str_data(&s), "abcdabcdabcd", 12) != 0) return 12;
    if (!force_shared_mode && stat_get("string_backings_made") != 0) return 13;

    /* 1b. Crossing 12B allocates 1 slack-bearing SDS backing; next 16 1-byte appends reuse in-place! */
    hey_allocations_reset();
    s = hey_llvm_string_append_owned(&s, &piece4); /* 16 bytes -> capacity >= 32 */
    if (hey_str_class(&s) != HEY_STR_OWNED || hey_str_length(&s) != 16) return 14;
    if (!force_shared_mode && stat_get("string_backings_made") != 1) return 14;
    const char *base_after_promote = hey_str_data(&s);
    HeyStr one_x = hey_str_from_bytes("x", 1);
    hey_allocations_reset();
    for (int i = 0; i < 16; i++) {
      s = hey_llvm_string_append_owned(&s, &one_x);
    }
    if (hey_str_length(&s) != 32) return 15;
    if (!force_shared_mode) {
      if (hey_str_data(&s) != base_after_promote) return 16;
      if (stat_get("string_backings_made") != 0) return 17;
    } else {
      if (stat_get("string_backings_made") != 16) return 18;
    }

    /* 1c. Shared COW: retaining bumps refs to 2, so appending copies without mutating snapshot */
    HeyStr snap = s;
    hey_llvm_string_retain(&snap);
    HeyStr tail = hey_str_from_bytes("!TAIL", 5);
    s = hey_llvm_string_append_owned(&s, &tail);
    if (hey_str_length(&snap) != 32 || memcmp(hey_str_data(&snap), "abcdabcdabcdabcdxxxxxxxxxxxxxxxx", 32) != 0) return 19;
    if (hey_str_length(&s) != 37 || memcmp(hey_str_data(&s) + 32, "!TAIL", 5) != 0) return 20;
    hey_llvm_string_release(&snap);

    /* 1d. Self-append and aliased slice-append preserve exact bytes */
    HeyStr sub = hey_str_slice(&s, 12, 8); /* "abcdxxxx" */
    s = hey_llvm_string_append_owned(&s, &sub);
    if (hey_str_length(&s) != 45 || memcmp(hey_str_data(&s) + 37, "abcdxxxx", 8) != 0) return 21;
    HeyStr self_dup = hey_str_from_bytes("0123456789abcdef", 16);
    self_dup = hey_llvm_string_append_owned(&self_dup, &self_dup);
    if (hey_str_length(&self_dup) != 32 || memcmp(hey_str_data(&self_dup), "0123456789abcdef0123456789abcdef", 32) != 0) return 22;

    /* 1e. Embedded NUL bytes & multi-byte UTF-8 across 12B inline-to-SDS promotion */
    HeyStr nul_a = hey_str_from_bytes("a\0b\0c\0d\0", 8);
    HeyStr nul_b = hey_str_from_bytes("\xC3\x85" "bo\0xyz", 8); /* UTF-8 Åbo + NUL */
    HeyStr nul_joined = hey_llvm_string_append_owned(&nul_a, &nul_b);
    if (hey_str_length(&nul_joined) != 16) return 24;
    if (memcmp(hey_str_data(&nul_joined), "a\0b\0c\0d\0\xC3\x85" "bo\0xyz", 16) != 0) return 25;
    hey_llvm_string_release(&nul_joined);

    hey_llvm_string_release(&self_dup);
    hey_llvm_string_release(&s);
    if (stat_get("string_backings_live") != 0) return 23;

    hey_runtime_shutdown();
    printf("sds_slack_cow_ok mode=%s\n", force_shared_mode ? "force_shared" : "unique");
    return 0;
  }
C

out1, err1, st1 = run_bin(c_sds_bin)
need(st1.success? && out1.include?('sds_slack_cow_ok mode=unique'), "SDS unique test failed (exit #{st1.exitstatus}): #{out1} #{err1}")
out1f, err1f, st1f = run_bin(c_sds_bin, 'force_shared', env: { 'HEY_RC_COW_FORCE_SHARED' => '1' })
need(st1f.success? && out1f.include?('sds_slack_cow_ok mode=force_shared'), "SDS force_shared test failed (exit #{st1f.exitstatus}): #{out1f} #{err1f}")
results << 'c_runtime_sds_slack_cow_nul_utf8'

# ==============================================================================
# 2. C Runtime: Buffered read_line (UTF-8, CRLF, NUL, 64KB Boundary, Empty), Map & Text
# ==============================================================================
sample_lines_path = File.join(OUT, 'lines_fixture.txt')
File.binwrite(
  sample_lines_path,
  "Hamburg;12.0\n" \
  "Constantinople;-4.5\n" \
  "\xC3\x85bo;-2.0\r\n" \
  "A\x00B;3.5\n" \
  "\n"
)

boundary_path = File.join(OUT, 'boundary_64k.txt')
prefix_lines = ("0123456789abcdef\n" * 3854) # 3854 * 17 = 65,518 bytes (18 bytes before 65,536 boundary)
spanning_line = "SpanningStationAcrossReadAheadBufferBoundary;42.1\n" # crosses 65,536!
tail_no_nl = "TrailingNoNewline;-0.5"
File.binwrite(boundary_path, prefix_lines + spanning_line + tail_no_nl)

c_helpers_bin = build_c_harness('heystr_helpers_unit', <<~'C')
  #include <limits.h>
  #include <stdio.h>
  #include <string.h>
  #include "hey_runtime.h"

  extern HeyValue *hey_llvm_file_open_value(HeyValue *path, HeyValue *mode);
  extern HeyValue *hey_llvm_stream_read_line_value(HeyValue *handle, HeyValue *limit);
  extern HeyValue *hey_llvm_stream_close_value(HeyValue *handle);

  static long stat_get(const char *key) {
    HeyValue *a = hey_llvm_allocations_value();
    HeyStr k = hey_str_from_bytes(key, strlen(key));
    HeyValue *gv = hey_llvm_json_get_str_value(a, &k);
    long v = hey_llvm_checked_int_i64(gv);
    hey_llvm_release_value_ptr(gv);
    hey_llvm_string_release(&k);
    hey_llvm_release_value_ptr(a);
    return v;
  }

  int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hey_runtime_init();

    /* 2a. Buffered read_line: <=12B inline, >12B single-backing, region escape, UTF-8 + CRLF, embedded NUL, empty line */
    HeyStr p_str = hey_str_from_bytes(argv[1], strlen(argv[1]));
    HeyValue *path_v = hey_llvm_string_box(&p_str);
    hey_llvm_string_release(&p_str);
    HeyStr m_str = hey_str_from_bytes("read", 4);
    HeyValue *mode_v = hey_llvm_string_box(&m_str);
    HeyValue *opened = hey_llvm_file_open_value(path_v, mode_v);
    hey_llvm_release_value_ptr(path_v);
    hey_llvm_release_value_ptr(mode_v);
    HeyValue *handle = hey_llvm_json_plain_property_borrowed_value(opened, "value");

    hey_allocations_reset();
    /* Line 1: "Hamburg;12.0" (12 bytes -> inline HEY_STR_SHORT, 0 string_backings_made!) */
    HeyValue *r1 = hey_llvm_stream_read_line_i64_value(handle, 256);
    if (stat_get("string_backings_made") != 0) return 31;
    HeyValue *v1 = hey_llvm_json_plain_property_borrowed_value(r1, "value");
    HeyValue *d1 = hey_llvm_json_plain_property_borrowed_value(v1, "data");
    HeyStr s1 = hey_llvm_string_unbox(d1);
    if (hey_str_class(&s1) != HEY_STR_SHORT || hey_str_length(&s1) != 12) return 32;
    hey_llvm_string_release(&s1);
    hey_llvm_release_value_ptr(r1);

    /* Line 2 inside a region: "Constantinople;-4.5" (19 bytes -> 1 backing, survives region pop when cloned) */
    void *reg = hey_region_push();
    hey_allocations_reset();
    HeyValue *r2 = hey_llvm_stream_read_line_i64_value(handle, 256);
    if (stat_get("string_backings_made") != 1) return 33;
    HeyValue *v2 = hey_llvm_json_plain_property_borrowed_value(r2, "value");
    HeyValue *d2 = hey_llvm_json_plain_property_borrowed_value(v2, "data");
    HeyStr escaped = hey_llvm_string_unbox(d2);
    hey_llvm_release_value_ptr(r2);
    hey_region_pop(reg);
    if (hey_str_length(&escaped) != 19 || memcmp(hey_str_data(&escaped), "Constantinople;-4.5", 19) != 0) return 34;
    hey_llvm_string_release(&escaped);

    /* Line 3: UTF-8 Åbo + CRLF ("Åbo;-2.0\r", 10 bytes) */
    HeyValue *r3 = hey_llvm_stream_read_line_i64_value(handle, 256);
    HeyValue *d3 = hey_llvm_json_plain_property_borrowed_value(hey_llvm_json_plain_property_borrowed_value(r3, "value"), "data");
    HeyStr s3 = hey_llvm_string_unbox(d3);
    if (hey_str_length(&s3) != 10 || memcmp(hey_str_data(&s3), "\xC3\x85" "bo;-2.0\r", 10) != 0) return 35;
    hey_llvm_string_release(&s3);
    hey_llvm_release_value_ptr(r3);

    /* Line 4: Embedded NUL byte ("A\0B;3.5", 7 bytes) + split preserving NUL */
    HeyValue *r4 = hey_llvm_stream_read_line_i64_value(handle, 256);
    HeyValue *d4 = hey_llvm_json_plain_property_borrowed_value(hey_llvm_json_plain_property_borrowed_value(r4, "value"), "data");
    HeyStr semi = hey_str_from_bytes(";", 1);
    HeyValue *nul_parts = hey_llvm_split_value_str_value(d4, &semi);
    HeyValue *np0 = hey_llvm_index_read_int_value(nul_parts, 0);
    HeyStr np0_s = hey_llvm_string_unbox(np0);
    if (hey_str_length(&np0_s) != 3 || memcmp(hey_str_data(&np0_s), "A\0B", 3) != 0) return 36;
    hey_llvm_string_release(&np0_s);
    hey_llvm_release_value_ptr(np0);
    hey_llvm_release_value_ptr(nul_parts);
    hey_llvm_release_value_ptr(r4);

    /* Line 5: Empty line ("\n" -> count == 0, eof == false) + Line 6: EOF */
    HeyValue *r5 = hey_llvm_stream_read_line_i64_value(handle, 256);
    HeyValue *v5 = hey_llvm_json_plain_property_borrowed_value(r5, "value");
    if (hey_llvm_checked_int_i64(hey_llvm_json_plain_property_borrowed_value(v5, "count")) != 0) return 37;
    if (hey_llvm_truthy_i64(hey_llvm_json_plain_property_borrowed_value(v5, "eof"))) return 38;
    hey_llvm_release_value_ptr(r5);

    HeyValue *r6 = hey_llvm_stream_read_line_i64_value(handle, 256);
    HeyValue *v6 = hey_llvm_json_plain_property_borrowed_value(r6, "value");
    if (!hey_llvm_truthy_i64(hey_llvm_json_plain_property_borrowed_value(v6, "eof"))) return 39;
    hey_llvm_release_value_ptr(r6);

    HeyValue *closed = hey_llvm_stream_close_value(handle);
    hey_llvm_release_value_ptr(closed);
    hey_llvm_release_value_ptr(opened);

    /* 2b. 64KB read-ahead boundary spanning line + unterminated final line */
    HeyStr bp_str = hey_str_from_bytes(argv[2], strlen(argv[2]));
    HeyValue *bpath_v = hey_llvm_string_box(&bp_str);
    hey_llvm_string_release(&bp_str);
    HeyValue *bmode_v = hey_llvm_string_box(&m_str);
    HeyValue *bopen = hey_llvm_file_open_value(bpath_v, bmode_v);
    hey_llvm_release_value_ptr(bpath_v);
    hey_llvm_release_value_ptr(bmode_v);
    HeyValue *bh = hey_llvm_json_plain_property_borrowed_value(bopen, "value");
    for (int i = 0; i < 3854; i++) {
      HeyValue *rl = hey_llvm_stream_read_line_i64_value(bh, 256);
      hey_llvm_release_value_ptr(rl);
    }
    HeyValue *rspan = hey_llvm_stream_read_line_i64_value(bh, 256);
    HeyStr span_s = hey_llvm_string_unbox(hey_llvm_json_plain_property_borrowed_value(
        hey_llvm_json_plain_property_borrowed_value(rspan, "value"), "data"));
    if (hey_str_length(&span_s) != 49 ||
        memcmp(hey_str_data(&span_s), "SpanningStationAcrossReadAheadBufferBoundary;42.1", 49) != 0) return 40;
    hey_llvm_string_release(&span_s);
    hey_llvm_release_value_ptr(rspan);

    HeyValue *rtail = hey_llvm_stream_read_line_i64_value(bh, 256);
    HeyValue *vtail = hey_llvm_json_plain_property_borrowed_value(rtail, "value");
    HeyStr tail_s = hey_llvm_string_unbox(hey_llvm_json_plain_property_borrowed_value(vtail, "data"));
    if (hey_str_length(&tail_s) != 22 || memcmp(hey_str_data(&tail_s), "TrailingNoNewline;-0.5", 22) != 0) return 40;
    if (!hey_llvm_truthy_i64(hey_llvm_json_plain_property_borrowed_value(vtail, "eof"))) return 40;
    hey_llvm_string_release(&tail_s);
    hey_llvm_release_value_ptr(rtail);
    HeyValue *bclosed = hey_llvm_stream_close_value(bh);
    hey_llvm_release_value_ptr(bclosed);
    hey_llvm_release_value_ptr(bopen);

    /* 2c. Unboxed HeyStr Map lookup & in-place update with borrowed HeyStr slice key + UTF-8 key */
    HeyValue *map = hey_llvm_json_object_literal_seed_value(0);
    HeyStr full = hey_str_from_bytes("xx;\xC3\x85" "bo_Station;yy", 18);
    HeyStr abo_slice = hey_str_slice(&full, 3, 12);
    HeyValue *v_ten = hey_llvm_int_value(10);
    map = hey_llvm_json_put_str_value_take_receiver(map, &abo_slice, v_ten);
    hey_llvm_release_value_ptr(v_ten);

    hey_allocations_reset();
    if (!hey_llvm_json_has_str_i64(map, &abo_slice)) return 41;
    HeyValue *got = hey_llvm_index_read_str_value(map, &abo_slice);
    if (hey_llvm_checked_int_i64(got) != 10) return 42;
    hey_llvm_release_value_ptr(got);
    HeyValue *v_twenty = hey_llvm_int_value(20);
    map = hey_llvm_json_put_str_value_take_receiver(map, &abo_slice, v_twenty);
    hey_llvm_release_value_ptr(v_twenty);
    if (stat_get("string_backings_made") != 0) return 43;

    /* Shared map COW check */
    HeyValue *map_clone = hey_llvm_value_clone_ptr(map);
    HeyValue *v_thirty = hey_llvm_int_value(30);
    map = hey_llvm_json_put_str_value_take_receiver(map, &abo_slice, v_thirty);
    hey_llvm_release_value_ptr(v_thirty);
    HeyValue *orig_got = hey_llvm_json_get_str_value(map_clone, &abo_slice);
    HeyValue *new_got = hey_llvm_json_get_str_value(map, &abo_slice);
    if (hey_llvm_checked_int_i64(orig_got) != 20 || hey_llvm_checked_int_i64(new_got) != 30) return 44;
    hey_llvm_release_value_ptr(orig_got);
    hey_llvm_release_value_ptr(new_got);
    hey_llvm_release_value_ptr(map_clone);
    hey_llvm_release_value_ptr(map);
    hey_llvm_string_release(&abo_slice);
    hey_llvm_string_release(&full);

    /* 2d. Split (>4 pieces inline-to-heap growth) & Fixed-Point parse/format */
    HeyStr csv = hey_str_from_bytes("a;bb;ccc;dddd;eeeee;ffffff", 26);
    HeyValue *parts = hey_llvm_split_str_value(&csv, &semi);
    if (hey_llvm_container_length_i64(parts) != 6) return 51;
    hey_llvm_release_value_ptr(parts);
    hey_llvm_string_release(&csv);
    hey_llvm_string_release(&semi);

    HeyStr neg_zero_one = hey_str_from_bytes("-0.1", 4);
    if (hey_llvm_parse_fixed_str_i64(&neg_zero_one, 1) != -1) return 52;
    HeyStr fmt_neg = hey_llvm_format_fixed_str(-1, 1);
    if (hey_str_length(&fmt_neg) != 4 || memcmp(hey_str_data(&fmt_neg), "-0.1", 4) != 0) return 53;
    HeyStr fmt_min = hey_llvm_format_fixed_str(INT64_MIN, 1);
    if (memcmp(hey_str_data(&fmt_min), "-922337203685477580.8", 21) != 0) return 54;
    if (hey_llvm_parse_fixed_str_i64(&fmt_min, 1) != INT64_MIN) return 55;
    hey_llvm_string_release(&fmt_min);

    /* 2e. One-block inline object/array seed + growth beyond inline capacity */
    hey_allocations_reset();
    long xm_base = stat_get("xmalloc_calls");
    hey_allocations_reset();
    HeyValue *rec = hey_llvm_json_object_literal_seed_value(2);
    if (stat_get("xmalloc_calls") - xm_base != 2) return 61;
    rec = hey_llvm_json_put_key_i64_owned(rec, "a", 1);
    rec = hey_llvm_json_put_key_i64_owned(rec, "b", 2);
    rec = hey_llvm_json_put_key_i64_owned(rec, "c", 3);
    if (hey_llvm_json_get_key_i64(rec, HEY_SDS("c")) != 3) return 62;
    hey_llvm_release_value_ptr(rec);

    hey_allocations_reset();
    HeyValue *arr = hey_llvm_json_array_literal_seed_value(2);
    if (stat_get("xmalloc_calls") - xm_base != 2) return 63;
    arr = hey_llvm_json_push_i64_owned(arr, 100);
    arr = hey_llvm_json_push_i64_owned(arr, 200);
    arr = hey_llvm_json_push_i64_owned(arr, 300);
    if (hey_llvm_container_length_i64(arr) != 3) return 64;
    hey_llvm_release_value_ptr(arr);

    if (stat_get("string_backings_live") != 0 || stat_get("boxes_live") != 0) return 65;

    hey_runtime_shutdown();
    printf("heystr_helpers_ok\n");
    return 0;
  }
C

out2, err2, st2 = run_bin(c_helpers_bin, sample_lines_path, boundary_path)
need(st2.success? && out2.include?('heystr_helpers_ok'), "HeyStr helpers C unit failed (exit #{st2.exitstatus}): #{out2} #{err2}")
results << 'c_runtime_stream_read_line_edges_and_heystr_helpers'

# ==============================================================================
# 3. MIR/LLVM End-to-End: Loop SDS Append Fast Path + Static Literal Negative Control
# ==============================================================================
ll_append, bin_append = compile_hey_program('mir_sds_append_and_static_ctrl', <<~'HEY')
  private fn build_repeated(n)
    let acc = ''
    let i = 0
    while i < n
      set acc = acc + 'abcd'
      set i = i + 1
    end
    return acc
  end

  private fn static_concat_control()
    let lit = 'abcdefghijklm'
    return lit + '?'
  end

  program
    let built = build_repeated(200)
    let ctrl = static_concat_control()
    says to_s(len(built)) + ':' + slice(built, 0, 8) + ':' + ctrl
  end
HEY

need(ll_append.include?('@hey_llvm_string_append_owned('), 'expected loop String accumulator to emit @hey_llvm_string_append_owned')
need(ll_append.include?('@hey_llvm_string_concat('), 'expected static >12B String literal concat to stay @hey_llvm_string_concat')

out3, err3, st3 = run_bin(bin_append)
need(st3.success? && out3.strip == '800:abcdabcd:abcdefghijklm?', "MIR SDS append native run failed: #{out3} #{err3}")
out3f, err3f, st3f = run_bin(bin_append, env: { 'HEY_RC_COW_FORCE_SHARED' => '1' })
need(st3f.success? && out3f.strip == '800:abcdabcd:abcdefghijklm?', "MIR SDS append force-shared run failed: #{out3f} #{err3f}")
results << 'mir_to_llvm_sds_append_loop_and_static_negative_control'

# ==============================================================================
# 4. MIR/LLVM + HeyMirC End-to-End: Unboxed HeyStr/i64 Specialization & COW Twin
# ==============================================================================
hey_map_src = <<~'HEY'
  import 'stdlib:Files'
  import 'stdlib:Streams'
  import 'stdlib:Text'

  fn ingest_str_key(m, k, delta)
    if !has?(m, k)
      return put(m, k, delta)
    end
    let prev = m[k]
    return put(m, k, prev + delta)
  end

  private fn parse_and_format(raw_line, sep)
    let parts = Text.split(raw_line, sep)
    let v = Text.parse_fixed(parts[1], 1)
    let direct_v = Text.parse_fixed('-2.5', 1)
    return {key: to_s(parts[0]), total: v + direct_v, rendered: format_fixed(v, 1)}
  end

  program
    let fpath = argv()[0]
    let opened = Files.open(fpath, 'read')
    let fh = opened.value
    let m = {}
    let snap = nil
    let step = 0
    let reading = true
    while reading
      let ln = Streams.read_line(fh, 256)
      if ln.value.count > 0
        let dyn_parts = Text.split(ln.value.data, ';')
        let parsed = parse_and_format(to_s(Text.trim(ln.value.data)), ';')
        if step == 1
          # Retain a live snapshot of m BEFORE calling ingest_str_key so COW MUST preserve snap!
          set snap = m
        end
        set m = ingest_str_key(m, to_s(parsed.key), Text.parse_fixed(dyn_parts[1], 1) + parsed.total - Text.parse_fixed(dyn_parts[1], 1))
        set step = step + 1
      end
      if ln.value.eof
        set reading = false
      end
    end
    Files.close(fh)
    says format_fixed(m['Oslo'], 1) + '|' + format_fixed(m['Åbo'], 1) + '|snap_has_abo=' + to_s(has?(snap, 'Åbo'))
  end
HEY

utf8_input = File.join(OUT, 'utf8_rows.txt')
File.write(utf8_input, " Oslo;12.5\nÅbo;-3.0\r\nOslo;0.5\n")

ll_map, bin_map = compile_hey_program('mir_heystr_map_split_fixed', hey_map_src)

%w[
  @hey_llvm_json_has_str_i64(
  @hey_llvm_index_read_str_value(
  @hey_llvm_json_put_str_value_take_receiver(
  @hey_llvm_split_str_value(
  @hey_llvm_split_value_str_value(
  @hey_llvm_stream_read_line_i64_value(
  @hey_llvm_parse_fixed_str_i64(
  @hey_llvm_parse_fixed_value_i64(
  @hey_llvm_format_fixed_str(
].each do |sym|
  need(ll_map.include?(sym), "expected specialized LLVM IR to contain #{sym}")
end

out4, err4, st4 = run_bin(bin_map, utf8_input)
need(st4.success? && out4.strip == '8.0|-5.5|snap_has_abo=false', "MIR HeyStr map/split/fixed run failed (exit #{st4.exitstatus}): #{out4} #{err4}")
out4f, err4f, st4f = run_bin(bin_map, utf8_input, env: { 'HEY_RC_COW_FORCE_SHARED' => '1' })
need(st4f.success? && out4f.strip == '8.0|-5.5|snap_has_abo=false', "MIR HeyStr map/split/fixed force-shared failed: #{out4f} #{err4f}")
results << 'mir_to_llvm_heystr_stream_map_split_fixed_and_cow_snapshot'

# 5. Verified MIR C emitter (HeyMirC) parity on the exact same program!
c_map, cbin_map = compile_hey_c_program('mir_c_heystr_map_split_fixed', hey_map_src)
need(c_map.include?('hey_llvm_json_put_str_value_take_receiver('), 'expected HeyMirC output to contain hey_llvm_json_put_str_value_take_receiver')
out5, err5, st5 = run_bin(cbin_map, utf8_input)
need(st5.success? && out5.strip == '8.0|-5.5|snap_has_abo=false', "HeyMirC run failed (exit #{st5.exitstatus}): #{out5} #{err5}")
results << 'mir_to_c_heystr_parity'

FileUtils.rm_rf(OUT) unless ENV.key?('OUT')
puts "PASS sds_cow_and_heystr_fastpath_test cases=#{results.length} (#{results.join(', ')})"
