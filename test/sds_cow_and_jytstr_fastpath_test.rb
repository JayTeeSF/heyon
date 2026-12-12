# Focused regression gate for general-purpose SDS slack/COW String append,
# buffered Streams.read_line fast path (UTF-8, CRLF/LF, NUL bytes, 64KB boundary, empty lines),
# unboxed JytStr/i64 Map/Stream/Text helpers, one-block small literal storage,
# and cross-unit MIR worker specialization (LLVM + verified C emitter).
require 'json'
require 'open3'
require 'fileutils'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
ENV['XDG_CACHE_HOME'] ||= File.join(ROOT, 'build', 'cache')
ENV['TMPDIR'] ||= Dir.tmpdir
ENV['JYT_ROOT'] ||= ROOT
ENV['JYT_STDLIB_PATH'] ||= File.join(ROOT, 'stdlib')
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

OPENSSL_CFLAGS = `#{File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags')} cflags`.strip.split
OPENSSL_LIBS   = `#{File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags')} libs`.strip.split
DEAD_STRIP_FLAG = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'

RUNTIME_OBJ = if ENV['RUNTIME_OBJ'] && File.exist?(ENV['RUNTIME_OBJ'])
                File.expand_path(ENV['RUNTIME_OBJ'])
              else
                obj = File.join(OUT, 'hey_runtime_hooks.o')
                cmd = [
                  'clang', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                  '-fno-common', '-ffunction-sections', '-fdata-sections',
                  '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
                  '-c', File.join(ROOT, 'runtime/jyt_runtime_bundle.c'), '-o', obj
                ]
                out_c, err_c, st_c = Open3.capture3(*cmd)
                raise "failed to compile jyt_runtime_bundle.c:\n#{out_c}\n#{err_c}" unless st_c.success?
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
  hey_path = File.join(OUT, "#{name}.jyt")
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
  hey_path = File.join(OUT, "#{name}.jyt")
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
  need(st_c.success?, "#{name} JytMirC clang compile failed:\n#{out_c}\n#{err_c}")
  [File.read(c_out), bin]
end

def run_bin(bin_path, *args, env: {})
  base_env = { 'JYT_RC_ASSERT' => '1', 'JYT_ALLOC_STATS' => '1' }.merge(env)
  Open3.capture3(base_env, bin_path, *args)
end

results = []

# ==============================================================================
# 1. C Runtime: SDS Geometric Slack Promotion, In-Place Append, COW, NUL & UTF-8
# ==============================================================================
c_sds_bin = build_c_harness('sds_slack_cow_unit', <<~'C')
  #include <stdio.h>
  #include <string.h>
  #include "jyt_runtime.h"

  static long stat_get(const char *key) {
    JytValue *a = jyt_llvm_allocations_value();
    JytStr k = jyt_str_from_bytes(key, strlen(key));
    JytValue *gv = jyt_llvm_json_get_str_value(a, &k);
    long v = jyt_llvm_checked_int_i64(gv);
    jyt_llvm_release_value_ptr(gv);
    jyt_llvm_string_release(&k);
    jyt_llvm_release_value_ptr(a);
    return v;
  }

  int main(int argc, char **argv) {
    int force_shared_mode = (argc > 1 && strcmp(argv[1], "force_shared") == 0);
    jyt_runtime_init();
    jyt_allocations_reset();

    /* 1a. <= 12B stays inline JYT_STR_SHORT with 0 heap string backings */
    JytStr s = jyt_str_empty();
    JytStr piece4 = jyt_str_from_bytes("abcd", 4);
    s = jyt_llvm_string_append_owned(&s, &piece4);
    s = jyt_llvm_string_append_owned(&s, &piece4);
    jyt_str_append(&s, "abcd", 4);
    if (jyt_str_class(&s) != JYT_STR_SHORT || jyt_str_length(&s) != 12) return 11;
    if (memcmp(jyt_str_data(&s), "abcdabcdabcd", 12) != 0) return 12;
    if (!force_shared_mode && stat_get("string_backings_made") != 0) return 13;

    /* 1b. Crossing 12B allocates 1 slack-bearing SDS backing; next 16 1-byte appends reuse in-place! */
    jyt_allocations_reset();
    s = jyt_llvm_string_append_owned(&s, &piece4); /* 16 bytes -> capacity >= 32 */
    if (jyt_str_class(&s) != JYT_STR_OWNED || jyt_str_length(&s) != 16) return 14;
    if (!force_shared_mode && stat_get("string_backings_made") != 1) return 14;
    const char *base_after_promote = jyt_str_data(&s);
    JytStr one_x = jyt_str_from_bytes("x", 1);
    jyt_allocations_reset();
    for (int i = 0; i < 16; i++) {
      s = jyt_llvm_string_append_owned(&s, &one_x);
    }
    if (jyt_str_length(&s) != 32) return 15;
    if (!force_shared_mode) {
      if (jyt_str_data(&s) != base_after_promote) return 16;
      if (stat_get("string_backings_made") != 0) return 17;
    } else {
      if (stat_get("string_backings_made") != 16) return 18;
    }

    /* 1c. Shared COW: retaining bumps refs to 2, so appending copies without mutating snapshot */
    JytStr snap = s;
    jyt_llvm_string_retain(&snap);
    JytStr tail = jyt_str_from_bytes("!TAIL", 5);
    s = jyt_llvm_string_append_owned(&s, &tail);
    if (jyt_str_length(&snap) != 32 || memcmp(jyt_str_data(&snap), "abcdabcdabcdabcdxxxxxxxxxxxxxxxx", 32) != 0) return 19;
    if (jyt_str_length(&s) != 37 || memcmp(jyt_str_data(&s) + 32, "!TAIL", 5) != 0) return 20;
    jyt_llvm_string_release(&snap);

    /* 1d. Self-append and aliased slice-append preserve exact bytes */
    JytStr sub = jyt_str_slice(&s, 12, 8); /* "abcdxxxx" */
    s = jyt_llvm_string_append_owned(&s, &sub);
    if (jyt_str_length(&s) != 45 || memcmp(jyt_str_data(&s) + 37, "abcdxxxx", 8) != 0) return 21;
    JytStr self_dup = jyt_str_from_bytes("0123456789abcdef", 16);
    self_dup = jyt_llvm_string_append_owned(&self_dup, &self_dup);
    if (jyt_str_length(&self_dup) != 32 || memcmp(jyt_str_data(&self_dup), "0123456789abcdef0123456789abcdef", 32) != 0) return 22;

    /* 1e. Embedded NUL bytes & multi-byte UTF-8 across 12B inline-to-SDS promotion */
    JytStr nul_a = jyt_str_from_bytes("a\0b\0c\0d\0", 8);
    JytStr nul_b = jyt_str_from_bytes("\xC3\x85" "bo\0xyz", 8); /* UTF-8 Åbo + NUL */
    JytStr nul_joined = jyt_llvm_string_append_owned(&nul_a, &nul_b);
    if (jyt_str_length(&nul_joined) != 16) return 24;
    if (memcmp(jyt_str_data(&nul_joined), "a\0b\0c\0d\0\xC3\x85" "bo\0xyz", 16) != 0) return 25;
    jyt_llvm_string_release(&nul_joined);

    jyt_llvm_string_release(&self_dup);
    jyt_llvm_string_release(&s);
    if (stat_get("string_backings_live") != 0) return 23;

    jyt_runtime_shutdown();
    printf("sds_slack_cow_ok mode=%s\n", force_shared_mode ? "force_shared" : "unique");
    return 0;
  }
C

out1, err1, st1 = run_bin(c_sds_bin)
need(st1.success? && out1.include?('sds_slack_cow_ok mode=unique'), "SDS unique test failed (exit #{st1.exitstatus}): #{out1} #{err1}")
out1f, err1f, st1f = run_bin(c_sds_bin, 'force_shared', env: { 'JYT_RC_COW_FORCE_SHARED' => '1' })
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
  #include "jyt_runtime.h"

  extern JytValue *jyt_llvm_file_open_value(JytValue *path, JytValue *mode);
  extern JytValue *jyt_llvm_stream_read_line_value(JytValue *handle, JytValue *limit);
  extern JytValue *jyt_llvm_stream_close_value(JytValue *handle);

  static long stat_get(const char *key) {
    JytValue *a = jyt_llvm_allocations_value();
    JytStr k = jyt_str_from_bytes(key, strlen(key));
    JytValue *gv = jyt_llvm_json_get_str_value(a, &k);
    long v = jyt_llvm_checked_int_i64(gv);
    jyt_llvm_release_value_ptr(gv);
    jyt_llvm_string_release(&k);
    jyt_llvm_release_value_ptr(a);
    return v;
  }

  int main(int argc, char **argv) {
    if (argc < 3) return 2;
    jyt_runtime_init();

    /* 2a. Buffered read_line: <=12B inline, >12B single-backing, region escape, UTF-8 + CRLF, embedded NUL, empty line */
    JytStr p_str = jyt_str_from_bytes(argv[1], strlen(argv[1]));
    JytValue *path_v = jyt_llvm_string_box(&p_str);
    jyt_llvm_string_release(&p_str);
    JytStr m_str = jyt_str_from_bytes("read", 4);
    JytValue *mode_v = jyt_llvm_string_box(&m_str);
    JytValue *opened = jyt_llvm_file_open_value(path_v, mode_v);
    jyt_llvm_release_value_ptr(path_v);
    jyt_llvm_release_value_ptr(mode_v);
    JytValue *handle = jyt_llvm_json_plain_property_borrowed_value(opened, "value");

    jyt_allocations_reset();
    /* Line 1: "Hamburg;12.0" (12 bytes -> inline JYT_STR_SHORT, 0 string_backings_made!) */
    JytValue *r1 = jyt_llvm_stream_read_line_i64_value(handle, 256);
    if (stat_get("string_backings_made") != 0) return 31;
    JytValue *v1 = jyt_llvm_json_plain_property_borrowed_value(r1, "value");
    JytValue *d1 = jyt_llvm_json_plain_property_borrowed_value(v1, "data");
    JytStr s1 = jyt_llvm_string_unbox(d1);
    if (jyt_str_class(&s1) != JYT_STR_SHORT || jyt_str_length(&s1) != 12) return 32;
    jyt_llvm_string_release(&s1);
    jyt_llvm_release_value_ptr(r1);

    /* Line 2 inside a region: "Constantinople;-4.5" (19 bytes -> 1 backing, survives region pop when cloned) */
    void *reg = jyt_region_push();
    jyt_allocations_reset();
    JytValue *r2 = jyt_llvm_stream_read_line_i64_value(handle, 256);
    if (stat_get("string_backings_made") != 1) return 33;
    JytValue *v2 = jyt_llvm_json_plain_property_borrowed_value(r2, "value");
    JytValue *d2 = jyt_llvm_json_plain_property_borrowed_value(v2, "data");
    JytStr escaped = jyt_llvm_string_unbox(d2);
    jyt_llvm_release_value_ptr(r2);
    jyt_region_pop(reg);
    if (jyt_str_length(&escaped) != 19 || memcmp(jyt_str_data(&escaped), "Constantinople;-4.5", 19) != 0) return 34;
    jyt_llvm_string_release(&escaped);

    /* Line 3: UTF-8 Åbo + CRLF ("Åbo;-2.0\r", 10 bytes) */
    JytValue *r3 = jyt_llvm_stream_read_line_i64_value(handle, 256);
    JytValue *d3 = jyt_llvm_json_plain_property_borrowed_value(jyt_llvm_json_plain_property_borrowed_value(r3, "value"), "data");
    JytStr s3 = jyt_llvm_string_unbox(d3);
    if (jyt_str_length(&s3) != 10 || memcmp(jyt_str_data(&s3), "\xC3\x85" "bo;-2.0\r", 10) != 0) return 35;
    jyt_llvm_string_release(&s3);
    jyt_llvm_release_value_ptr(r3);

    /* Line 4: Embedded NUL byte ("A\0B;3.5", 7 bytes) + split preserving NUL */
    JytValue *r4 = jyt_llvm_stream_read_line_i64_value(handle, 256);
    JytValue *d4 = jyt_llvm_json_plain_property_borrowed_value(jyt_llvm_json_plain_property_borrowed_value(r4, "value"), "data");
    JytStr semi = jyt_str_from_bytes(";", 1);
    JytValue *nul_parts = jyt_llvm_split_value_str_value(d4, &semi);
    JytValue *np0 = jyt_llvm_index_read_int_value(nul_parts, 0);
    JytStr np0_s = jyt_llvm_string_unbox(np0);
    if (jyt_str_length(&np0_s) != 3 || memcmp(jyt_str_data(&np0_s), "A\0B", 3) != 0) return 36;
    jyt_llvm_string_release(&np0_s);
    jyt_llvm_release_value_ptr(np0);
    jyt_llvm_release_value_ptr(nul_parts);
    jyt_llvm_release_value_ptr(r4);

    /* Line 5: Empty line ("\n" -> count == 0, eof == false) + Line 6: EOF */
    JytValue *r5 = jyt_llvm_stream_read_line_i64_value(handle, 256);
    JytValue *v5 = jyt_llvm_json_plain_property_borrowed_value(r5, "value");
    if (jyt_llvm_checked_int_i64(jyt_llvm_json_plain_property_borrowed_value(v5, "count")) != 0) return 37;
    if (jyt_llvm_truthy_i64(jyt_llvm_json_plain_property_borrowed_value(v5, "eof"))) return 38;
    jyt_llvm_release_value_ptr(r5);

    JytValue *r6 = jyt_llvm_stream_read_line_i64_value(handle, 256);
    JytValue *v6 = jyt_llvm_json_plain_property_borrowed_value(r6, "value");
    if (!jyt_llvm_truthy_i64(jyt_llvm_json_plain_property_borrowed_value(v6, "eof"))) return 39;
    jyt_llvm_release_value_ptr(r6);

    JytValue *closed = jyt_llvm_stream_close_value(handle);
    jyt_llvm_release_value_ptr(closed);
    jyt_llvm_release_value_ptr(opened);

    /* 2b. 64KB read-ahead boundary spanning line + unterminated final line */
    JytStr bp_str = jyt_str_from_bytes(argv[2], strlen(argv[2]));
    JytValue *bpath_v = jyt_llvm_string_box(&bp_str);
    jyt_llvm_string_release(&bp_str);
    JytValue *bmode_v = jyt_llvm_string_box(&m_str);
    JytValue *bopen = jyt_llvm_file_open_value(bpath_v, bmode_v);
    jyt_llvm_release_value_ptr(bpath_v);
    jyt_llvm_release_value_ptr(bmode_v);
    JytValue *bh = jyt_llvm_json_plain_property_borrowed_value(bopen, "value");
    for (int i = 0; i < 3854; i++) {
      JytValue *rl = jyt_llvm_stream_read_line_i64_value(bh, 256);
      jyt_llvm_release_value_ptr(rl);
    }
    JytValue *rspan = jyt_llvm_stream_read_line_i64_value(bh, 256);
    JytStr span_s = jyt_llvm_string_unbox(jyt_llvm_json_plain_property_borrowed_value(
        jyt_llvm_json_plain_property_borrowed_value(rspan, "value"), "data"));
    if (jyt_str_length(&span_s) != 49 ||
        memcmp(jyt_str_data(&span_s), "SpanningStationAcrossReadAheadBufferBoundary;42.1", 49) != 0) return 40;
    jyt_llvm_string_release(&span_s);
    jyt_llvm_release_value_ptr(rspan);

    JytValue *rtail = jyt_llvm_stream_read_line_i64_value(bh, 256);
    JytValue *vtail = jyt_llvm_json_plain_property_borrowed_value(rtail, "value");
    JytStr tail_s = jyt_llvm_string_unbox(jyt_llvm_json_plain_property_borrowed_value(vtail, "data"));
    if (jyt_str_length(&tail_s) != 22 || memcmp(jyt_str_data(&tail_s), "TrailingNoNewline;-0.5", 22) != 0) return 40;
    if (!jyt_llvm_truthy_i64(jyt_llvm_json_plain_property_borrowed_value(vtail, "eof"))) return 40;
    jyt_llvm_string_release(&tail_s);
    jyt_llvm_release_value_ptr(rtail);
    JytValue *bclosed = jyt_llvm_stream_close_value(bh);
    jyt_llvm_release_value_ptr(bclosed);
    jyt_llvm_release_value_ptr(bopen);

    /* 2c. Unboxed JytStr Map lookup & in-place update with borrowed JytStr slice key + UTF-8 key */
    JytValue *map = jyt_llvm_json_object_literal_seed_value(0);
    JytStr full = jyt_str_from_bytes("xx;\xC3\x85" "bo_Station;yy", 18);
    JytStr abo_slice = jyt_str_slice(&full, 3, 12);
    JytValue *v_ten = jyt_llvm_int_value(10);
    map = jyt_llvm_json_put_str_value_take_receiver(map, &abo_slice, v_ten);
    jyt_llvm_release_value_ptr(v_ten);

    jyt_allocations_reset();
    if (!jyt_llvm_json_has_str_i64(map, &abo_slice)) return 41;
    JytValue *got = jyt_llvm_index_read_str_value(map, &abo_slice);
    if (jyt_llvm_checked_int_i64(got) != 10) return 42;
    jyt_llvm_release_value_ptr(got);
    JytValue *v_twenty = jyt_llvm_int_value(20);
    map = jyt_llvm_json_put_str_value_take_receiver(map, &abo_slice, v_twenty);
    jyt_llvm_release_value_ptr(v_twenty);
    if (stat_get("string_backings_made") != 0) return 43;

    /* Shared map COW check */
    JytValue *map_clone = jyt_llvm_value_clone_ptr(map);
    JytValue *v_thirty = jyt_llvm_int_value(30);
    map = jyt_llvm_json_put_str_value_take_receiver(map, &abo_slice, v_thirty);
    jyt_llvm_release_value_ptr(v_thirty);
    JytValue *orig_got = jyt_llvm_json_get_str_value(map_clone, &abo_slice);
    JytValue *new_got = jyt_llvm_json_get_str_value(map, &abo_slice);
    if (jyt_llvm_checked_int_i64(orig_got) != 20 || jyt_llvm_checked_int_i64(new_got) != 30) return 44;
    jyt_llvm_release_value_ptr(orig_got);
    jyt_llvm_release_value_ptr(new_got);
    jyt_llvm_release_value_ptr(map_clone);
    jyt_llvm_release_value_ptr(map);
    jyt_llvm_string_release(&abo_slice);
    jyt_llvm_string_release(&full);

    /* 2d. Split (>4 pieces inline-to-heap growth) & Fixed-Point parse/format */
    JytStr csv = jyt_str_from_bytes("a;bb;ccc;dddd;eeeee;ffffff", 26);
    JytValue *parts = jyt_llvm_split_str_value(&csv, &semi);
    if (jyt_llvm_container_length_i64(parts) != 6) return 51;
    jyt_llvm_release_value_ptr(parts);
    jyt_llvm_string_release(&csv);
    jyt_llvm_string_release(&semi);

    JytStr neg_zero_one = jyt_str_from_bytes("-0.1", 4);
    if (jyt_llvm_parse_fixed_str_i64(&neg_zero_one, 1) != -1) return 52;
    JytStr fmt_neg = jyt_llvm_format_fixed_str(-1, 1);
    if (jyt_str_length(&fmt_neg) != 4 || memcmp(jyt_str_data(&fmt_neg), "-0.1", 4) != 0) return 53;
    JytStr fmt_min = jyt_llvm_format_fixed_str(INT64_MIN, 1);
    if (memcmp(jyt_str_data(&fmt_min), "-922337203685477580.8", 21) != 0) return 54;
    if (jyt_llvm_parse_fixed_str_i64(&fmt_min, 1) != INT64_MIN) return 55;
    jyt_llvm_string_release(&fmt_min);

    /* 2e. One-block inline object/array seed + growth beyond inline capacity */
    jyt_allocations_reset();
    long xm_base = stat_get("xmalloc_calls");
    jyt_allocations_reset();
    JytValue *rec = jyt_llvm_json_object_literal_seed_value(2);
    if (stat_get("xmalloc_calls") - xm_base != 2) return 61;
    rec = jyt_llvm_json_put_key_i64_owned(rec, "a", 1);
    rec = jyt_llvm_json_put_key_i64_owned(rec, "b", 2);
    rec = jyt_llvm_json_put_key_i64_owned(rec, "c", 3);
    if (jyt_llvm_json_get_key_i64(rec, JYT_SDS("c")) != 3) return 62;
    jyt_llvm_release_value_ptr(rec);

    jyt_allocations_reset();
    JytValue *arr = jyt_llvm_json_array_literal_seed_value(2);
    if (stat_get("xmalloc_calls") - xm_base != 2) return 63;
    arr = jyt_llvm_json_push_i64_owned(arr, 100);
    arr = jyt_llvm_json_push_i64_owned(arr, 200);
    arr = jyt_llvm_json_push_i64_owned(arr, 300);
    if (jyt_llvm_container_length_i64(arr) != 3) return 64;
    jyt_llvm_release_value_ptr(arr);

    if (stat_get("string_backings_live") != 0 || stat_get("boxes_live") != 0) return 65;

    jyt_runtime_shutdown();
    printf("heystr_helpers_ok\n");
    return 0;
  }
C

out2, err2, st2 = run_bin(c_helpers_bin, sample_lines_path, boundary_path)
need(st2.success? && out2.include?('heystr_helpers_ok'), "JytStr helpers C unit failed (exit #{st2.exitstatus}): #{out2} #{err2}")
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

need(ll_append.include?('@jyt_llvm_string_append_owned('), 'expected loop String accumulator to emit @jyt_llvm_string_append_owned')
need(ll_append.include?('@jyt_llvm_string_concat('), 'expected static >12B String literal concat to stay @jyt_llvm_string_concat')

out3, err3, st3 = run_bin(bin_append)
need(st3.success? && out3.strip == '800:abcdabcd:abcdefghijklm?', "MIR SDS append native run failed: #{out3} #{err3}")
out3f, err3f, st3f = run_bin(bin_append, env: { 'JYT_RC_COW_FORCE_SHARED' => '1' })
need(st3f.success? && out3f.strip == '800:abcdabcd:abcdefghijklm?', "MIR SDS append force-shared run failed: #{out3f} #{err3f}")
results << 'mir_to_llvm_sds_append_loop_and_static_negative_control'

# ==============================================================================
# 4. MIR/LLVM + JytMirC End-to-End: Unboxed JytStr/i64 Specialization & COW Twin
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
  @jyt_llvm_json_has_str_i64(
  @jyt_llvm_index_read_str_value(
  @jyt_llvm_json_put_str_value_take_receiver(
  @jyt_llvm_split_str_value(
  @jyt_llvm_split_value_str_value(
  @jyt_llvm_stream_read_line_i64_value(
  @jyt_llvm_parse_fixed_str_i64(
  @jyt_llvm_parse_fixed_value_i64(
  @jyt_llvm_format_fixed_str(
].each do |sym|
  need(ll_map.include?(sym), "expected specialized LLVM IR to contain #{sym}")
end

out4, err4, st4 = run_bin(bin_map, utf8_input)
need(st4.success? && out4.strip == '8.0|-5.5|snap_has_abo=false', "MIR JytStr map/split/fixed run failed (exit #{st4.exitstatus}): #{out4} #{err4}")
out4f, err4f, st4f = run_bin(bin_map, utf8_input, env: { 'JYT_RC_COW_FORCE_SHARED' => '1' })
need(st4f.success? && out4f.strip == '8.0|-5.5|snap_has_abo=false', "MIR JytStr map/split/fixed force-shared failed: #{out4f} #{err4f}")
results << 'mir_to_llvm_heystr_stream_map_split_fixed_and_cow_snapshot'

# 5. Verified MIR C emitter (JytMirC) parity on the exact same program!
c_map, cbin_map = compile_hey_c_program('mir_c_heystr_map_split_fixed', hey_map_src)
need(c_map.include?('jyt_llvm_json_put_str_value_take_receiver('), 'expected JytMirC output to contain jyt_llvm_json_put_str_value_take_receiver')
out5, err5, st5 = run_bin(cbin_map, utf8_input)
need(st5.success? && out5.strip == '8.0|-5.5|snap_has_abo=false', "JytMirC run failed (exit #{st5.exitstatus}): #{out5} #{err5}")
results << 'mir_to_c_heystr_parity'

FileUtils.rm_rf(OUT) unless ENV.key?('OUT')
puts "PASS sds_cow_and_heystr_fastpath_test cases=#{results.length} (#{results.join(', ')})"
