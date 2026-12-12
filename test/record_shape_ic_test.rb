# Focused verification gate for [000.93]: monotonic record shape_id transition table,
# per-call-site 64-bit _Atomic uint64_t inline caches (IC) for static field reads & writes,
# polymorphic call sites, missing-field nil caching, COW/functional spread shape preservation,
# delete/dynamic-put dictionary-mode fallback (shape_id = 0), multi-threaded IC safety,
# and JytMirLlvm + JytMirC backend parity (including ASan+UBSan and JYT_RC_ASSERT=1).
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
  File.join(ROOT, 'build', 'hey-selfc-pipeline'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-product'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-stage2'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-stage1')
].compact
DRIVER = File.expand_path(DEFAULT_DRIVERS.find { |p| File.executable?(p) } || DEFAULT_DRIVERS.first)

OUT = if ENV.key?('OUT')
        File.expand_path(ENV.fetch('OUT'))
      else
        File.join(Dir.tmpdir, "hey-record-shape-ic-test-#{Process.pid}")
      end
FileUtils.rm_rf(OUT)
FileUtils.mkdir_p(OUT)

def need(ok, message)
  raise message unless ok
end

OPENSSL_FLAGS_BIN = ENV.fetch('HEY_OPENSSL_FLAGS', File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags'))
OPENSSL_CFLAGS = `#{OPENSSL_FLAGS_BIN} cflags`.strip.split
OPENSSL_LIBS   = `#{OPENSSL_FLAGS_BIN} libs`.strip.split
DEAD_STRIP_FLAG = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'
LINUX_LOADER_LIBS = RUBY_PLATFORM.include?('linux') ? ['-ldl'] : []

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

ASAN_RUNTIME_OBJ = if ENV['ASAN_RUNTIME_OBJ'] && File.exist?(ENV['ASAN_RUNTIME_OBJ'])
                     File.expand_path(ENV['ASAN_RUNTIME_OBJ'])
                   else
                     nil
                   end

def build_c_harness(name, c_source, sanitize: false)
  c_path = File.join(OUT, "#{name}.c")
  bin_path = File.join(OUT, "#{name}.bin")
  File.write(c_path, c_source)
  san_flags = sanitize ? ['-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-O1', '-g'] : ['-O2']
  rt_obj = sanitize ? ASAN_RUNTIME_OBJ : RUNTIME_OBJ
  cmd = [
    'clang', '-std=c11', *san_flags, '-Wall', '-Wextra', '-Werror',
    '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
    c_path, rt_obj,
    DEAD_STRIP_FLAG, *OPENSSL_LIBS, *LINUX_LOADER_LIBS, '-lsqlite3', '-lm', '-lpthread', '-o', bin_path
  ]
  out, err, st = Open3.capture3(*cmd)
  need(st.success?, "#{name} C compile failed:\n#{out}\n#{err}")
  bin_path
end

def compile_hey_llvm(name, hey_source, sanitize: false)
  hey_path = File.join(OUT, "#{name}.jyt")
  ll  = File.join(OUT, "#{name}.ll")
  obj = File.join(OUT, "#{name}.o")
  bin = File.join(OUT, "#{name}.bin")
  File.write(hey_path, hey_source)

  out_p, err_p, st_p = Open3.capture3(DRIVER, 'compile-llvm', hey_path, ll)
  need(st_p.success?, "#{name} failed at compile-llvm:\n#{out_p}\n#{err_p}")

  san_flags = sanitize ? ['-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-O1', '-g'] : ['-O2']
  rt_obj = sanitize ? ASAN_RUNTIME_OBJ : RUNTIME_OBJ

  out_c, err_c, st_c = Open3.capture3('clang', '-x', 'ir', '-Werror', '-Wno-override-module', *san_flags, '-c', ll, '-o', obj)
  need(st_c.success?, "#{name} clang -x ir failed:\n#{out_c}\n#{err_c}")

  out_l, err_l, st_l = Open3.capture3(
    'clang', *san_flags, obj, rt_obj,
    DEAD_STRIP_FLAG, *OPENSSL_LIBS, *LINUX_LOADER_LIBS, '-lsqlite3', '-lm', '-lpthread', '-o', bin
  )
  need(st_l.success?, "#{name} link failed:\n#{out_l}\n#{err_l}")
  [File.read(ll), bin]
end

def compile_hey_c(name, hey_source, sanitize: false)
  hey_path = File.join(OUT, "#{name}.jyt")
  c_file = File.join(OUT, "#{name}.mir.c")
  obj = File.join(OUT, "#{name}.mir.o")
  bin = File.join(OUT, "#{name}.cbin")
  File.write(hey_path, hey_source)

  out_p, err_p, st_p = Open3.capture3(DRIVER, 'compile-c', hey_path, c_file)
  need(st_p.success?, "#{name} failed at compile-c:\n#{out_p}\n#{err_p}")

  san_flags = sanitize ? ['-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-O1', '-g'] : ['-O2']
  rt_obj = sanitize ? ASAN_RUNTIME_OBJ : RUNTIME_OBJ

  out_c, err_c, st_c = Open3.capture3(
    'clang', '-std=c11', *san_flags, '-Wall', '-Wextra', '-Werror',
    '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unused-label',
    '-Wno-unused-but-set-variable',
    '-c', c_file, '-o', obj
  )
  need(st_c.success?, "#{name} clang -std=c11 failed:\n#{out_c}\n#{err_c}")

  out_l, err_l, st_l = Open3.capture3(
    'clang', *san_flags, obj, rt_obj,
    DEAD_STRIP_FLAG, *OPENSSL_LIBS, *LINUX_LOADER_LIBS, '-lsqlite3', '-lm', '-lpthread', '-o', bin
  )
  need(st_l.success?, "#{name} C link failed:\n#{out_l}\n#{err_l}")
  [File.read(c_file), bin]
end

# ---------------------------------------------------------------------------
# 1. Native C Runtime + Multi-Threaded _Atomic uint64_t IC Stress Harness
# ---------------------------------------------------------------------------
c_harness_src = <<~'C'
  #define _POSIX_C_SOURCE 200809L
  #include <assert.h>
  #include <pthread.h>
  #include <stdatomic.h>
  #include <stdint.h>
  #include <stdio.h>
  #include <stdlib.h>
  #include <string.h>
  #include "jyt_runtime.h"
  #include "jyt_runtime_internal.h"

  extern JytValue *jyt_llvm_json_record_seed_value(const char *const *keys, long count);

  static const char *const k_shaped_abc[3] = { "a", "b", "c" };

  typedef struct {
    JytValue *shapes[4];
    _Atomic uint64_t *ic_borrow;
    _Atomic uint64_t *ic_dot_i64;
    _Atomic uint64_t *ic_get_key;
    int thread_index;
  } ThreadCtx;

  static void *ic_race_worker(void *arg) {
    ThreadCtx *ctx = (ThreadCtx *)arg;
    for (int iter = 0; iter < 40000; iter++) {
      int idx = (iter + ctx->thread_index) & 3;
      const JytValue *rec = ctx->shapes[idx];
      JytValue *borrowed = jyt_llvm_field_borrow_ic(rec, "target", 6, ctx->ic_borrow);
      long dot_v = jyt_llvm_field_dot_i64_ic(rec, "target", 6, ctx->ic_dot_i64);
      JytValue *key_box = jyt_llvm_field_get_ic(rec, "target", 6, ctx->ic_get_key);
      long key_v = (key_box && key_box->kind == JYT_INT) ? key_box->as.int_value : 0;
      jyt_llvm_release_value_ptr(key_box);
      if (idx == 0) {
        if (!borrowed || borrowed->kind != JYT_INT || borrowed->as.int_value != 101 || dot_v != 101 || key_v != 101) abort();
      } else if (idx == 1) {
        if (!borrowed || borrowed->kind != JYT_INT || borrowed->as.int_value != 202 || dot_v != 202 || key_v != 202) abort();
      } else if (idx == 2) {
        if (!borrowed || borrowed->kind != JYT_INT || borrowed->as.int_value != 303 || dot_v != 303 || key_v != 303) abort();
      } else {
        if (!borrowed || borrowed->kind != JYT_NIL || dot_v != 0 || key_v != 0) abort();
      }
    }
    return NULL;
  }

  int main(void) {
    jyt_runtime_init();

    /* A. Monotonic shape_id across distinct key pointers & order sensitivity */
    _Atomic uint64_t ic_put_a1 = 0, ic_put_b1 = 0, ic_put_c1 = 0;
    _Atomic uint64_t ic_put_a2 = 0, ic_put_b2 = 0, ic_put_c2 = 0;
    char *dup_a = strdup("a");
    char *dup_b = strdup("b");
    char *dup_c = strdup("c");

    JytValue *r1 = jyt_llvm_json_object_literal_seed_value(3);
    if (r1->as.json_value->shape_id == 0) return 10;
    r1 = jyt_llvm_json_put_key_i64_owned_ic(r1, "a", 1, 10, &ic_put_a1);
    r1 = jyt_llvm_json_put_key_i64_owned_ic(r1, "b", 1, 20, &ic_put_b1);
    r1 = jyt_llvm_json_put_key_i64_owned_ic(r1, "c", 1, 30, &ic_put_c1);

    /* Second construction hits the append-transition IC fast path */
    JytValue *r2 = jyt_llvm_json_object_literal_seed_value(3);
    r2 = jyt_llvm_json_put_key_i64_owned_ic(r2, "a", 1, 11, &ic_put_a1);
    r2 = jyt_llvm_json_put_key_i64_owned_ic(r2, "b", 1, 22, &ic_put_b1);
    r2 = jyt_llvm_json_put_key_i64_owned_ic(r2, "c", 1, 33, &ic_put_c1);

    /* Third construction with distinct char* pointers gets the EXACT same shape_id */
    JytValue *r3 = jyt_llvm_json_object_literal_seed_value(3);
    r3 = jyt_llvm_json_put_key_i64_owned_ic(r3, dup_a, 1, 100, &ic_put_a2);
    r3 = jyt_llvm_json_put_key_i64_owned_ic(r3, dup_b, 1, 200, &ic_put_b2);
    r3 = jyt_llvm_json_put_key_i64_owned_ic(r3, dup_c, 1, 300, &ic_put_c2);

    uint32_t sid_abc = r1->as.json_value->shape_id;
    if (sid_abc == 0) return 11;
    if (r2->as.json_value->shape_id != sid_abc) return 12;
    if (r3->as.json_value->shape_id != sid_abc) return 13;
    JytValue *sid_box = jyt_llvm_shape_id_value(r1);
    long sid_val = sid_box->as.int_value;
    jyt_llvm_release_value_ptr(sid_box);
    if ((uint32_t)sid_val != sid_abc) return 14;

    /* Different insertion order {b, a, c} gets a distinct shape_id */
    _Atomic uint64_t ic_ba0 = 0, ic_ba1 = 0, ic_ba2 = 0;
    JytValue *r_bac = jyt_llvm_json_object_literal_seed_value(3);
    r_bac = jyt_llvm_json_put_key_i64_owned_ic(r_bac, "b", 1, 20, &ic_ba0);
    r_bac = jyt_llvm_json_put_key_i64_owned_ic(r_bac, "a", 1, 10, &ic_ba1);
    r_bac = jyt_llvm_json_put_key_i64_owned_ic(r_bac, "c", 1, 30, &ic_ba2);
    if (r_bac->as.json_value->shape_id == 0 || r_bac->as.json_value->shape_id == sid_abc) return 15;

    /* Shaped record {a, b, c} gets the exact same shape_id, with shaped bit set in IC tag */
    JytValue *r_shaped = jyt_llvm_json_record_seed_value(k_shaped_abc, 3);
    _Atomic uint64_t ic_sh_a = 0, ic_sh_b = 0, ic_sh_c = 0;
    r_shaped = jyt_llvm_json_put_key_i64_owned_ic(r_shaped, k_shaped_abc[0], 1, 7, &ic_sh_a);
    r_shaped = jyt_llvm_json_put_key_i64_owned_ic(r_shaped, k_shaped_abc[1], 1, 8, &ic_sh_b);
    r_shaped = jyt_llvm_json_put_key_i64_owned_ic(r_shaped, k_shaped_abc[2], 1, 9, &ic_sh_c);
    if (r_shaped->as.json_value->shape_id != sid_abc) return 16;

    /* B. IC slot encoding & hit verification */
    _Atomic uint64_t ic_read_c = 0;
    JytValue *vc1 = jyt_llvm_field_borrow_ic(r1, "c", 1, &ic_read_c);
    if (!vc1 || vc1->kind != JYT_INT || vc1->as.int_value != 30) return 20;
    uint64_t raw_ic = atomic_load_explicit(&ic_read_c, memory_order_relaxed);
    if ((uint32_t)raw_ic != 2u) return 21; /* slot 2 */
    if ((uint32_t)(raw_ic >> 32) != (sid_abc << 1)) return 22;
    JytValue *vc2 = jyt_llvm_field_borrow_ic(r2, "c", 1, &ic_read_c);
    if (!vc2 || vc2->as.int_value != 33) return 23;
    /* Interleaved shaped record with same shape_id safely updates tag bit 0 without layout confusion */
    JytValue *vc_sh = jyt_llvm_field_borrow_ic(r_shaped, "c", 1, &ic_read_c);
    if (!vc_sh || vc_sh->as.int_value != 9) return 24;
    JytValue *vc3 = jyt_llvm_field_borrow_ic(r3, "c", 1, &ic_read_c);
    if (!vc3 || vc3->as.int_value != 300) return 25;

    /* Missing field caching & protocol fallback preservation */
    _Atomic uint64_t ic_missing = 0;
    JytValue *vmiss1 = jyt_llvm_field_borrow_ic(r1, "nope", 4, &ic_missing);
    if (!vmiss1 || vmiss1->kind != JYT_NIL) return 26;
    if ((uint32_t)atomic_load_explicit(&ic_missing, memory_order_relaxed) != 0xffffffffu) return 27;
    JytValue *vmiss2 = jyt_llvm_field_borrow_ic(r2, "nope", 4, &ic_missing);
    if (!vmiss2 || vmiss2->kind != JYT_NIL) return 28;

    _Atomic uint64_t ic_proto = 0;
    JytValue *vcount = jyt_llvm_field_get_ic(r1, "count", 5, &ic_proto);
    if (!vcount || vcount->kind != JYT_INT || vcount->as.int_value != 3) return 29;
    if (atomic_load_explicit(&ic_proto, memory_order_relaxed) != 0) return 30;
    jyt_llvm_release_value_ptr(vcount);

    /* C. COW clone, functional spread, owned_ic put transition, and delete/dynamic-put invalidation */
    _Atomic uint64_t ic_set_c = 0, ic_set_d = 0;
    JytValue *box99 = jyt_llvm_int_value(99);
    JytValue *r1_mod = jyt_llvm_json_put_key_value_owned_ic(jyt_llvm_value_clone_ptr(r1), "c", 1, box99, &ic_set_c);
    if (r1_mod->as.json_value->shape_id != sid_abc) return 31;
    if (jyt_llvm_field_dot_i64_ic(r1, "c", 1, &ic_read_c) != 30) return 32; /* COW kept r1 intact */
    if (jyt_llvm_field_dot_i64_ic(r1_mod, "c", 1, &ic_read_c) != 99) return 33;

    JytValue *r1_ext = jyt_llvm_json_put_key_i64_owned_ic(jyt_llvm_value_clone_ptr(r1_mod), "d", 1, 40, &ic_set_d);
    if (r1_ext->as.json_value->shape_id == 0 || r1_ext->as.json_value->shape_id == sid_abc) return 34;

    /* Delete transitions shape_id -> 0 (dictionary mode) and shifts 'c' from slot 2 to slot 1 */
    JytValue del_val = jyt_json_delete(jyt_value_clone(*r1_mod), jyt_string("b"));
    JytValue *r_del = jyt_runtime_box_value(del_val);
    if (r_del->as.json_value->shape_id != 0) return 35;
    /* Reading 'c' via ic_read_c (cached as slot 2 for sid_abc!) MUST miss IC and return 99 at slot 1! */
    JytValue *vc_del = jyt_llvm_field_borrow_ic(r_del, "c", 1, &ic_read_c);
    if (!vc_del || vc_del->kind != JYT_INT || vc_del->as.int_value != 99) return 36;

    /* Dynamic put on an indexed (>= 16 keys) shaped record MUST invalidate shape_id -> 0 */
    static const char *const k18[18] = {
      "k0","k1","k2","k3","k4","k5","k6","k7","k8","k9","k10","k11","k12","k13","k14","k15","k16","k17"
    };
    JytValue *big = jyt_llvm_json_object_literal_seed_value(18);
    for (int i = 0; i < 18; i++) {
      _Atomic uint64_t tmp_ic = 0;
      big = jyt_llvm_json_put_key_i64_owned_ic(big, k18[i], strlen(k18[i]), i + 1, &tmp_ic);
    }
    if (big->as.json_value->shape_id == 0) return 37;
    JytValue *dyn_k = jyt_llvm_string_range_value("dyn_extra", 9);
    JytValue *big_dyn = jyt_llvm_json_put_value(big, dyn_k, box99);
    if (big_dyn->as.json_value->shape_id != 0) return 38;

    /* D. Multi-threaded 8-thread concurrent _Atomic uint64_t IC stress test:
     * Each thread owns its own isolated records (matching Hey actor/worker isolation, since
     * JytJsonObject::refs is non-atomic) while ALL 8 threads hammer the SAME shared _Atomic uint64_t ICs! */
    _Atomic uint64_t shared_ic_borrow = 0, shared_ic_dot = 0, shared_ic_get = 0;
    pthread_t threads[8];
    ThreadCtx ctxs[8];
    for (int t = 0; t < 8; t++) {
      JytValue *ts0 = jyt_llvm_json_object_literal_seed_value(2);
      { _Atomic uint64_t i0 = 0, i1 = 0;
        ts0 = jyt_llvm_json_put_key_i64_owned_ic(ts0, "target", 6, 101, &i0);
        ts0 = jyt_llvm_json_put_key_i64_owned_ic(ts0, "pad", 3, t, &i1); }

      JytValue *ts1 = jyt_llvm_json_object_literal_seed_value(3);
      { _Atomic uint64_t i0 = 0, i1 = 0, i2 = 0;
        ts1 = jyt_llvm_json_put_key_i64_owned_ic(ts1, "x", 1, 1, &i0);
        ts1 = jyt_llvm_json_put_key_i64_owned_ic(ts1, "y", 1, 2, &i1);
        ts1 = jyt_llvm_json_put_key_i64_owned_ic(ts1, "target", 6, 202, &i2); }

      static const char *const k_s2[4] = { "p", "q", "r", "target" };
      JytValue *ts2 = jyt_llvm_json_record_seed_value(k_s2, 4);
      { _Atomic uint64_t i3 = 0;
        ts2 = jyt_llvm_json_put_key_i64_owned_ic(ts2, k_s2[3], 6, 303, &i3); }

      JytValue *ts3 = jyt_llvm_json_object_literal_seed_value(2);
      { _Atomic uint64_t i0 = 0, i1 = 0;
        ts3 = jyt_llvm_json_put_key_i64_owned_ic(ts3, "u", 1, 9, &i0);
        ts3 = jyt_llvm_json_put_key_i64_owned_ic(ts3, "v", 1, 8, &i1); }

      ctxs[t].shapes[0] = ts0;
      ctxs[t].shapes[1] = ts1;
      ctxs[t].shapes[2] = ts2;
      ctxs[t].shapes[3] = ts3;
      ctxs[t].ic_borrow = &shared_ic_borrow;
      ctxs[t].ic_dot_i64 = &shared_ic_dot;
      ctxs[t].ic_get_key = &shared_ic_get;
      ctxs[t].thread_index = t;
    }
    for (int t = 0; t < 8; t++) {
      if (pthread_create(&threads[t], NULL, ic_race_worker, &ctxs[t]) != 0) return 40;
    }
    for (int t = 0; t < 8; t++) {
      if (pthread_join(threads[t], NULL) != 0) return 41;
    }

    /* Release all boxes and verify 0 leaked boxes */
    for (int t = 0; t < 8; t++) {
      for (int k = 0; k < 4; k++) jyt_llvm_release_value_ptr(ctxs[t].shapes[k]);
    }
    jyt_llvm_release_value_ptr(big_dyn);
    jyt_llvm_release_value_ptr(dyn_k);
    jyt_llvm_release_value_ptr(big);
    jyt_llvm_release_value_ptr(r_del);
    jyt_llvm_release_value_ptr(r1_ext);
    jyt_llvm_release_value_ptr(r1_mod);
    jyt_llvm_release_value_ptr(box99);
    jyt_llvm_release_value_ptr(r_shaped);
    jyt_llvm_release_value_ptr(r_bac);
    jyt_llvm_release_value_ptr(r3);
    jyt_llvm_release_value_ptr(r2);
    jyt_llvm_release_value_ptr(r1);
    free(dup_a);
    free(dup_b);
    free(dup_c);

    JytValue *allocs = jyt_llvm_allocations_value();
    _Atomic uint64_t ic_boxes = 0;
    long boxes_live = jyt_llvm_field_dot_i64_ic(allocs, "boxes_live", 10, &ic_boxes);
    jyt_llvm_release_value_ptr(allocs);
    jyt_runtime_shutdown();
    if (boxes_live != 0) {
      fprintf(stderr, "leaked boxes_live=%ld\n", boxes_live);
      return 50;
    }
    printf("c_ic_harness=PASS\n");
    return 0;
  }
C

# ---------------------------------------------------------------------------
# 2. End-to-End Hey Program (Polymorphic shapes, spreads, COW, delete, actors)
# ---------------------------------------------------------------------------
hey_src = <<~'HEY'
  import 'stdlib:Result'

  fn read_poly(rec)
    let v = rec.target
    if v == nil
      return -1
    end
    return v
  end

  fn bump_unique(rec, delta)
    return {...rec, score: rec.score + delta, tag: 'updated'}
  end

  actor ic_worker
    receive msg
    let items = [
      {target: msg.base + 1, extra: 0},
      {a: 0, b: 0, target: msg.base + 2},
      {p: 1, q: 2, r: 3, s: 4, target: msg.base + 3},
      {no_target: 99}
    ]
    let acc = 0
    let r = 0
    while r < 250
      for item in items
        set acc = acc + read_poly(item)
      end
      set r = r + 1
    end
    send msg.reply, {worker_id: msg.id, sum: acc}
    exit
  end

  actor collector
    state seen = 0
    state total = 0
    receive msg
    set seen = seen + 1
    set total = total + msg.sum
    if seen == 4
      says 'actors_sum=' + to_s(total)
      exit
    end
  end

  program
    let shapes = [
      {target: 10, pad: 'a'},
      {x: 1, target: 20, pad: 'b'},
      {x: 1, y: 2, z: 3, target: 30},
      {only_x: 1}
    ]
    let poly_sum = 0
    let i = 0
    while i < 500
      for s in shapes
        set poly_sum = poly_sum + read_poly(s)
      end
      set i = i + 1
    end
    says 'poly_sum=' + to_s(poly_sum)

    # Unique Perceus reuse spread + shared COW spread
    let u = {id: 7, name: 'node', score: 100, tag: 'init'}
    let orig_sid = shape_id(u)
    set u = bump_unique(u, 5)
    set u = bump_unique(u, 15)
    let shared_base = u
    let branched = {...shared_base, score: 999}
    says 'unique_keep_shape=' + to_s(shape_id(u) == orig_sid)
    says 'shared_keep_shape=' + to_s(shape_id(branched) == orig_sid)
    says 'cow_scores=' + to_s(shared_base.score) + ',' + to_s(branched.score) + ',' + u.tag

    # Order sensitivity + static put transition + Result shaped record parity
    let ab = {a: 1, b: 2}
    let ba = {b: 2, a: 1}
    let abc_put = put(ab, 'c', 3)
    let abc_lit = {a: 9, b: 8, c: 7}
    says 'order_distinct=' + to_s(shape_id(ab) != shape_id(ba))
    says 'put_transition_matches_literal=' + to_s(shape_id(abc_put) == shape_id(abc_lit))
    says 'shape_name=' + shape(abc_put)['name']

    let ok_r = Result.ok(42)
    says 'result_ok=' + to_s(ok_r.ok) + ':' + to_s(ok_r.value)

    # Delete + dynamic put fallback when reading shifted slots
    let shrunk = delete(abc_put, 'a')
    let dyn_key = 'd' + 'yn'
    let grown = put(shrunk, dyn_key, 77)
    says 'after_del_dyn=' + to_s(shrunk.b) + ',' + to_s(shrunk.c) + ',' + to_s(grown['dyn']) + ',' + to_s(shrunk.a == nil)

    # Multi-actor concurrent reads hitting shared module-level _Atomic uint64_t ICs
    let col = spawn collector
    let w1 = spawn ic_worker
    let w2 = spawn ic_worker
    let w3 = spawn ic_worker
    let w4 = spawn ic_worker
    send w1, {id: 1, base: 10, reply: col}
    send w2, {id: 2, base: 20, reply: col}
    send w3, {id: 3, base: 30, reply: col}
    send w4, {id: 4, base: 40, reply: col}
    join w1
    join w2
    join w3
    join w4
    join col
  end
HEY

EXPECTED_HEY_OUT = <<~EXPECTED
  poly_sum=29500
  unique_keep_shape=true
  shared_keep_shape=true
  cow_scores=120,999,updated
  order_distinct=true
  put_transition_matches_literal=true
  shape_name={a,b,c}
  result_ok=true:42
  after_del_dyn=2,3,77,true
  actors_sum=80000
EXPECTED

c_bin = build_c_harness('record_shape_ic_c', c_harness_src)
['0', '1'].each do |rc_flag|
  out, err, st = Open3.capture3({ 'JYT_RC_ASSERT' => rc_flag }, c_bin)
  need(st.success? && out.strip == 'c_ic_harness=PASS', "C IC harness failed (JYT_RC_ASSERT=#{rc_flag}, exit=#{st.exitstatus}):\n#{out}\n#{err}")
end

ll_text, llvm_bin = compile_hey_llvm('record_shape_ic_hey', hey_src)
need(ll_text.include?('@.mir.ic.'), 'LLVM IR missing @.mir.ic. inline cache globals')
need(ll_text.include?('@jyt_llvm_field_borrow_ic(') || ll_text.include?('@jyt_llvm_field_borrow_flat_ic_into('),
     'LLVM IR missing @jyt_llvm_field_borrow_ic / @jyt_llvm_field_borrow_flat_ic_into calls')
need(ll_text.include?('@jyt_llvm_json_put_key_value_owned_ic(') || ll_text.include?('@jyt_llvm_json_put_key_i64_owned_ic('),
     'LLVM IR missing IC-enabled put_key_*_owned_ic calls')

c_text, mir_c_bin = compile_hey_c('record_shape_ic_hey_c', hey_src)
need(c_text.include?('_Atomic uint64_t __mir_ic_'), 'MirC output missing _Atomic uint64_t __mir_ic_ globals')
need(c_text.include?('jyt_llvm_field_borrow_ic('), 'MirC output missing jyt_llvm_field_borrow_ic calls')

[
  ['JytMirLlvm (normal)', llvm_bin, '0'],
  ['JytMirLlvm (JYT_RC_ASSERT=1)', llvm_bin, '1'],
  ['JytMirC (normal)', mir_c_bin, '0'],
  ['JytMirC (JYT_RC_ASSERT=1)', mir_c_bin, '1']
].each do |label, bin, rc_flag|
  out, err, st = Open3.capture3({ 'JYT_RC_ASSERT' => rc_flag }, bin)
  need(st.success?, "#{label} exited #{st.exitstatus}:\n#{out}\n#{err}")
  need(out == EXPECTED_HEY_OUT, "#{label} output mismatch:\n--- expected ---\n#{EXPECTED_HEY_OUT}--- got ---\n#{out}")
end

if ASAN_RUNTIME_OBJ
  asan_c_bin = build_c_harness('record_shape_ic_c_asan', c_harness_src, sanitize: true)
  out_ac, err_ac, st_ac = Open3.capture3({ 'ASAN_OPTIONS' => 'detect_leaks=0', 'JYT_RC_ASSERT' => '1' }, asan_c_bin)
  need(st_ac.success? && out_ac.strip == 'c_ic_harness=PASS', "ASan+UBSan C IC harness failed:\n#{out_ac}\n#{err_ac}")

  _, asan_llvm_bin = compile_hey_llvm('record_shape_ic_hey_asan', hey_src, sanitize: true)
  out_al, err_al, st_al = Open3.capture3({ 'ASAN_OPTIONS' => 'detect_leaks=0', 'JYT_RC_ASSERT' => '1' }, asan_llvm_bin)
  need(st_al.success? && out_al == EXPECTED_HEY_OUT, "ASan+UBSan JytMirLlvm failed:\n#{out_al}\n#{err_al}")

  _, asan_mirc_bin = compile_hey_c('record_shape_ic_hey_c_asan', hey_src, sanitize: true)
  out_am, err_am, st_am = Open3.capture3({ 'ASAN_OPTIONS' => 'detect_leaks=0', 'JYT_RC_ASSERT' => '1' }, asan_mirc_bin)
  need(st_am.success? && out_am == EXPECTED_HEY_OUT, "ASan+UBSan JytMirC failed:\n#{out_am}\n#{err_am}")
  puts 'record_shape_ic_asan_ubsan=PASS'
end

FileUtils.rm_rf(OUT) unless ENV.key?('OUT')
puts 'record_shape_ic_test: PASS'
