/* JytStr unit cases (runtime/jyt_str.h, docs/agents/hey-str.md), driven by test/gate_hey_str.sh. Every check prints
 * nothing when it passes and a FAIL line when it does not; the last line is the pass and failure count. */
#define _POSIX_C_SOURCE 200809L
#include "jyt_str.h"
#include "jyt_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pthread.h>

static long passes = 0;
static long failures = 0;

#define CHECK(condition, ...) do { \
  if (condition) passes++; \
  else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static int sign(int x) { return (x > 0) - (x < 0); }

/* memcmp order with the shorter String first when it is a prefix of the longer. */
static int reference_order(const char *a, size_t a_length, const char *b, size_t b_length) {
  size_t shared = a_length < b_length ? a_length : b_length;
  int order = shared ? memcmp(a, b, shared) : 0;
  if (order) return sign(order);
  return (a_length > b_length) - (a_length < b_length);
}

static uint32_t reference_prefix(const char *bytes, size_t length) {
  unsigned char p[4] = {0, 0, 0, 0};
  memcpy(p, bytes, length < 4 ? length : 4);
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Deterministic bytes of every value, non-ASCII included. */
static void fill(char *out, size_t length, unsigned seed) {
  for (size_t i = 0; i < length; i++) out[i] = (char)(unsigned char)((i * 131u + seed * 17u + 7u) & 0xff);
}

static void check_value(const JytStr *s, const char *bytes, size_t length, const char *what) {
  CHECK(jyt_str_length(s) == length, "%s: length %zu, expected %zu", what, jyt_str_length(s), length);
  CHECK(length == 0 || memcmp(jyt_str_data(s), bytes, length) == 0, "%s: bytes differ (length %zu)", what, length);
  CHECK(jyt_str_prefix(s) == reference_prefix(bytes, length), "%s: prefix (length %zu)", what, length);
  CHECK((jyt_str_class(s) == JYT_STR_SHORT) == (length <= 12), "%s: short iff length <= 12 (length %zu)", what, length);
  if (length <= 12) {
    for (size_t i = length; i < 12; i++) CHECK(s->bytes[i] == 0, "%s: inline byte %zu after the end is not zero", what, i);
  }
  JytStr copy = jyt_str_from_bytes(bytes, length);
  CHECK(jyt_str_eq(s, &copy) && jyt_str_cmp(s, &copy) == 0, "%s: equals a fresh copy (length %zu)", what, length);
  jyt_str_release(&copy);
}

static const size_t LENGTHS[] = {0, 1, 2, 3, 4, 5, 7, 8, 11, 12, 13, 15, 16, 17, 31, 32, 33, 47, 48, 49, 96, 97, 4096};
#define LENGTH_COUNT (sizeof(LENGTHS) / sizeof(LENGTHS[0]))

static void test_layout(void) {
  CHECK(sizeof(JytStr) == 16, "JytStr is 16 bytes");
  JytValue box;
  memset(&box, 0, sizeof box);
  JytStr s = jyt_str_from_bytes("in a box payload", 16);
  memcpy(&box.as, &s, sizeof s);
  JytStr back;
  memcpy(&back, &box.as, sizeof back);
  CHECK(jyt_str_eq(&s, &back) && jyt_str_class(&back) == JYT_STR_OWNED, "a JytStr round-trips through a JytValue payload");
  jyt_str_release(&s);
  JytStr empty = jyt_str_empty();
  JytStr made = jyt_str_from_bytes("", 0);
  CHECK(memcmp(&empty, &made, sizeof empty) == 0 && jyt_str_length(&made) == 0, "the empty String is all zero");
}

static void test_constructors(void) {
  for (size_t li = 0; li < LENGTH_COUNT; li++) {
    size_t length = LENGTHS[li];
    char *bytes = malloc(length + 1);
    fill(bytes, length, (unsigned)li);
    bytes[length] = 'X';
    JytStr s = jyt_str_from_bytes(bytes, length);
    check_value(&s, bytes, length, "from_bytes");
    if (length > 12) {
      CHECK(jyt_str_class(&s) == JYT_STR_OWNED, "from_bytes: long is OWNED");
      CHECK(jyt_sds_length(jyt_str_data(&s)) == length && jyt_sds_refs(jyt_str_data(&s)) == 1, "from_bytes: a fresh SDS block, one reference");
      CHECK(jyt_str_data(&s)[length] == 0, "from_bytes: NUL after the bytes");
      CHECK(((uintptr_t)jyt_str_data(&s) & 15u) == 0, "from_bytes: 16-byte aligned block");
    }

    char *sds = jyt_sds_new(bytes, length);
    JytStr shared = jyt_str_from_sds(sds);
    check_value(&shared, bytes, length, "from_sds");
    if (length > 12) {
      CHECK(jyt_str_class(&shared) == JYT_STR_OWNED && jyt_str_data(&shared) == sds, "from_sds: long shares the block");
      CHECK(jyt_sds_refs(sds) == 2, "from_sds: takes a new reference (refs %zu)", jyt_sds_refs(sds));
    }
    jyt_str_release(&shared);
    if (length > 12) CHECK(jyt_sds_refs(sds) == 1, "from_sds: release gives the reference back");
    JytStr adopted = jyt_str_adopt_sds(sds); /* consumes the reference jyt_sds_new gave */
    check_value(&adopted, bytes, length, "adopt_sds");
    if (length > 12) CHECK(jyt_sds_refs(jyt_str_data(&adopted)) == 1, "adopt_sds: consumes the caller's reference");
    jyt_str_release(&adopted);
    jyt_str_release(&s);
    free(bytes);
  }
}

static void test_static(void) {
  const char *literal = JYT_SDS("a static literal, long enough");
  size_t length = strlen("a static literal, long enough");
  JytStr s = jyt_str_from_static(literal);
  check_value(&s, literal, length, "from_static");
  CHECK(jyt_str_class(&s) == JYT_STR_STATIC && jyt_str_data(&s) == literal, "from_static: STATIC over the literal");
  size_t before = jyt_sds_refs(literal);
  jyt_str_retain(&s);
  jyt_str_release(&s);
  jyt_str_release(&s);
  CHECK(jyt_sds_refs(literal) == before, "STATIC: retain and release do not touch the count");
  JytStr via_sds = jyt_str_from_sds(literal);
  CHECK(jyt_str_class(&via_sds) == JYT_STR_STATIC && jyt_sds_refs(literal) == before, "from_sds on a literal is STATIC, no count");
  JytStr owned = jyt_str_from_bytes(literal, length);
  CHECK(jyt_str_eq(&s, &owned), "STATIC equals OWNED with the same bytes");
  char *back = jyt_str_to_sds(&s);
  CHECK(back == literal, "to_sds of STATIC is the literal");
  JytStr owned_static = jyt_str_to_owned(&s);
  CHECK(jyt_str_class(&owned_static) == JYT_STR_STATIC, "to_owned keeps STATIC");
  jyt_str_release(&owned);
  JytStr short_literal = jyt_str_from_static(JYT_SDS("tiny"));
  CHECK(jyt_str_class(&short_literal) == JYT_STR_SHORT && jyt_str_length(&short_literal) == 4, "a short literal is inline");
}

static void test_embedded_nul_and_utf8(void) {
  const char short_nul[] = {'a', 0, 'b'};
  const char long_nul[] = {'s', 't', 'a', 't', 0, 'i', 'o', 'n', '-', 'w', 'i', 't', 'h', 0, 'n', 'u', 'l'};
  JytStr a = jyt_str_from_bytes(short_nul, sizeof short_nul);
  JytStr b = jyt_str_from_bytes(long_nul, sizeof long_nul);
  check_value(&a, short_nul, sizeof short_nul, "embedded NUL short");
  check_value(&b, long_nul, sizeof long_nul, "embedded NUL long");
  CHECK(jyt_str_has_nul(&a) && jyt_str_has_nul(&b), "has_nul finds embedded NUL");
  JytStr a_cut = jyt_str_from_bytes("a", 1);
  CHECK(!jyt_str_eq(&a, &a_cut) && jyt_str_cmp(&a_cut, &a) < 0, "\"a\" is less than \"a\\0b\"");
  JytStr a_nul = jyt_str_from_bytes("a\0", 2);
  CHECK(!jyt_str_eq(&a_cut, &a_nul) && jyt_str_cmp(&a_cut, &a_nul) < 0 && jyt_str_cmp(&a_nul, &a) < 0, "trailing NUL is data: \"a\" < \"a\\0\" < \"a\\0b\"");
  JytStr b_cut = jyt_str_from_bytes(long_nul, 13);
  CHECK(!jyt_str_eq(&b, &b_cut) && jyt_str_cmp(&b_cut, &b) < 0, "a long String ending in NUL differs from its piece");
  char scratch[64];
  char *heap = NULL;
  const char *c = jyt_str_cstr(&b, scratch, sizeof scratch, &heap);
  CHECK(c == jyt_str_data(&b) && heap == NULL && strlen(c) == 4, "cstr of OWNED with NUL: no copy; C sees up to the NUL");

  const char *utf8 = "h\xc3\xa9llo w\xc3\xb6rld \xe2\x82\xac \xf0\x9f\x98\x80";
  size_t utf8_length = strlen(utf8);
  JytStr u = jyt_str_from_bytes(utf8, utf8_length);
  check_value(&u, utf8, utf8_length, "non-ASCII UTF-8");
  CHECK(!jyt_str_has_nul(&u), "UTF-8 has no NUL");
  JytStr z = jyt_str_from_bytes("hz", 2);
  JytStr e_acute = jyt_str_from_bytes("h\xc3\xa9", 3);
  CHECK(jyt_str_cmp(&z, &e_acute) < 0 && jyt_str_cmp(&e_acute, &u) < 0, "bytes order as unsigned: 'z' (0x7a) < 0xc3");
  JytStr high = jyt_str_from_bytes("\xff\xff\xff\xff and more bytes", 19);
  JytStr low = jyt_str_from_bytes("\x7f\xff\xff\xff and more bytes", 19);
  CHECK(jyt_str_cmp(&low, &high) < 0 && jyt_str_cmp(&high, &low) > 0, "prefix compare is unsigned big-endian");
  jyt_str_release(&a); jyt_str_release(&b); jyt_str_release(&b_cut); jyt_str_release(&u); jyt_str_release(&high); jyt_str_release(&low);
}

static void test_prefix_cases(void) {
  /* Equal prefixes, different tails (long and short); equal lengths, different prefixes. */
  const char *pairs[][2] = {
    {"station-number-1-of-the-long-kind", "station-number-2-of-the-long-kind"},
    {"station-number-10-of-the-long-kind", "station-number-1-of-the-long-kindX"},
    {"stat", "stab"},
    {"station-numbe", "station-numbf"},
    {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
    {"zzzz-same-length-tail", "aaaa-same-length-tail"},
    {"abcdefghijkl", "abcdefghijkm"},
    {"abcdefghijklm", "abcdefghijkl"},
    {"abc", "abcd"},
  };
  for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
    size_t la = strlen(pairs[i][0]), lb = strlen(pairs[i][1]);
    JytStr a = jyt_str_from_bytes(pairs[i][0], la), b = jyt_str_from_bytes(pairs[i][1], lb);
    int expected = reference_order(pairs[i][0], la, pairs[i][1], lb);
    CHECK(jyt_str_cmp(&a, &b) == expected && jyt_str_cmp(&b, &a) == -expected, "order of pair %zu", i);
    CHECK(!jyt_str_eq(&a, &b) && !jyt_str_eq(&b, &a), "pair %zu unequal", i);
    jyt_str_release(&a); jyt_str_release(&b);
  }
}

/* Every pair from a set over a small alphabet (NUL, 0x7f, 0x80, 0xff included) and lengths 0..20 across the
 * short/long boundary: eq and cmp agree with memcmp, as OWNED and as BORROWED views. */
static void test_all_pairs(void) {
  enum { COUNT = 400 };
  static const unsigned char alphabet[] = {0x00, 'a', 'b', 0x7f, 0x80, 0xff};
  char *texts[COUNT];
  size_t lengths[COUNT];
  JytStr owned[COUNT];
  char *parents[COUNT];
  JytStr parent_values[COUNT];
  JytStr views[COUNT];
  unsigned state = 12345;
  for (int i = 0; i < COUNT; i++) {
    size_t length = (size_t)(i % 21);
    texts[i] = malloc(length + 1);
    for (size_t k = 0; k < length; k++) {
      state = state * 1103515245u + 12345u;
      /* Mostly the same leading bytes, so prefixes collide and the tails decide. */
      texts[i][k] = (char)(k < 3 && (state >> 16) % 4 ? 'a' : alphabet[(state >> 16) % sizeof alphabet]);
    }
    lengths[i] = length;
    owned[i] = jyt_str_from_bytes(texts[i], length);
    /* The same bytes inside a longer parent: a slice gives a BORROWED view (or short). */
    parents[i] = malloc(length + 8);
    memcpy(parents[i], "<<<", 3);
    memcpy(parents[i] + 3, texts[i], length);
    memcpy(parents[i] + 3 + length, ">>>>>", 5);
    parent_values[i] = jyt_str_from_bytes(parents[i], length + 8);
    views[i] = jyt_str_slice(&parent_values[i], 3, length);
  }
  long mismatches = 0;
  for (int i = 0; i < COUNT; i++) {
    for (int j = 0; j < COUNT; j++) {
      int expected = reference_order(texts[i], lengths[i], texts[j], lengths[j]);
      if (jyt_str_cmp(&owned[i], &owned[j]) != expected) mismatches++;
      if (jyt_str_cmp(&views[i], &owned[j]) != expected) mismatches++;
      if (jyt_str_eq(&owned[i], &views[j]) != (expected == 0)) mismatches++;
      if (jyt_str_eq(&views[i], &views[j]) != (expected == 0)) mismatches++;
    }
  }
  CHECK(mismatches == 0, "all pairs: %ld mismatches against memcmp order", mismatches);
  passes += (long)COUNT * COUNT * 4 - 1; /* each pair comparison above is a case */
  for (int i = 0; i < COUNT; i++) {
    CHECK(jyt_str_class(&views[i]) == (lengths[i] <= 12 ? JYT_STR_SHORT : JYT_STR_BORROWED), "all pairs: view %d class", i);
    jyt_str_release(&views[i]); /* a no-op for BORROWED; must not touch the parent */
    if (lengths[i] + 8 > 12) CHECK(jyt_sds_refs(jyt_str_data(&parent_values[i])) == 1, "all pairs: a view holds no reference");
    jyt_str_release(&parent_values[i]);
    jyt_str_release(&owned[i]);
    free(texts[i]);
    free(parents[i]);
  }
}

/* Every (start, length) of parents of several lengths, including 4096. */
static void test_slices(void) {
  static const size_t parent_lengths[] = {0, 5, 12, 13, 16, 40, 4096};
  for (size_t pi = 0; pi < sizeof parent_lengths / sizeof parent_lengths[0]; pi++) {
    size_t n = parent_lengths[pi];
    char *bytes = malloc(n + 1);
    fill(bytes, n, (unsigned)(pi + 3));
    JytStr parent = jyt_str_from_bytes(bytes, n);
    long bad = 0, cases = 0;
    /* Offsets to try: every offset of a parent up to 64 bytes; for 4096, both ends, the 12/13 boundary and every
     * 61st offset. Each (start, length) pair from them is a case, plus the piece that runs to the end. */
    size_t offsets[256];
    size_t offset_count = 0;
    for (size_t k = 0; k <= n; k++) {
      if (n <= 64 || k <= 17 || k + 17 >= n || k % 61 == 0) offsets[offset_count++] = k;
    }
    for (size_t si = 0; si < offset_count; si++) {
      size_t start = offsets[si];
      for (size_t li = 0; li <= offset_count; li++) {
        size_t length = li < offset_count ? offsets[li] : n - start;
        if (start + length > n) continue;
        JytStr piece = jyt_str_slice(&parent, start, length);
        cases++;
        if (jyt_str_length(&piece) != length) bad++;
        else if (length && memcmp(jyt_str_data(&piece), bytes + start, length) != 0) bad++;
        else if (jyt_str_class(&piece) != (length <= 12 ? JYT_STR_SHORT : JYT_STR_BORROWED)) bad++;
        else if (length > 12 && jyt_str_data(&piece) != jyt_str_data(&parent) + start) bad++;
        else if (jyt_str_prefix(&piece) != reference_prefix(bytes + start, length)) bad++;
        else {
          JytStr fresh = jyt_str_from_bytes(bytes + start, length);
          if (!jyt_str_eq(&piece, &fresh) || jyt_str_cmp(&piece, &fresh) != 0) bad++;
          /* A slice of the slice is the matching slice of the parent. */
          if (length >= 2) {
            JytStr inner = jyt_str_slice(&piece, 1, length - 2);
            JytStr direct = jyt_str_slice(&parent, start + 1, length - 2);
            if (!jyt_str_eq(&inner, &direct)) bad++;
          }
          JytStr kept = jyt_str_to_owned(&piece);
          if (!jyt_str_eq(&kept, &fresh)) bad++;
          if (length > 12 && (jyt_str_class(&kept) != JYT_STR_OWNED || jyt_str_data(&kept) == jyt_str_data(&piece) ||
                              jyt_sds_refs(jyt_str_data(&kept)) != 1)) bad++;
          jyt_str_release(&kept);
          jyt_str_release(&fresh);
        }
      }
    }
    CHECK(bad == 0, "slices of a %zu-byte parent: %ld bad of %ld", n, bad, cases);
    passes += cases - 1;
    if (n > 12) CHECK(jyt_sds_refs(jyt_str_data(&parent)) == 1, "slices of a %zu-byte parent: parent count unchanged", n);
    jyt_str_release(&parent);
    free(bytes);
  }
}

static void test_ownership(void) {
  JytStr s = jyt_str_from_bytes("a refcounted String body", 24);
  const char *data = jyt_str_data(&s);
  for (int i = 0; i < 1000; i++) jyt_str_retain(&s);
  CHECK(jyt_sds_refs(data) == 1001, "1000 retains (refs %zu)", jyt_sds_refs(data));
  for (int i = 0; i < 1000; i++) jyt_str_release(&s);
  CHECK(jyt_sds_refs(data) == 1, "1000 releases balance (refs %zu)", jyt_sds_refs(data));
  JytStr copy = jyt_str_to_owned(&s);
  CHECK(jyt_str_data(&copy) == data && jyt_sds_refs(data) == 2, "to_owned of OWNED shares and retains");
  char *as_sds = jyt_str_to_sds(&s);
  CHECK(as_sds == data && jyt_sds_refs(data) == 3, "to_sds of OWNED shares and retains");
  jyt_sds_release(as_sds);
  jyt_str_release(&copy);
  JytStr view = jyt_str_slice(&s, 2, 20);
  char *view_sds = jyt_str_to_sds(&view);
  CHECK(view_sds != data + 2 && jyt_sds_length(view_sds) == 20 && memcmp(view_sds, data + 2, 20) == 0, "to_sds of BORROWED copies");
  jyt_sds_release(view_sds);
  JytStr tiny = jyt_str_from_bytes("tiny", 4);
  char *tiny_sds = jyt_str_to_sds(&tiny);
  CHECK(jyt_sds_length(tiny_sds) == 4 && memcmp(tiny_sds, "tiny", 5) == 0, "to_sds of short copies");
  jyt_sds_release(tiny_sds);
  JytStr tiny_kept = jyt_str_to_owned(&tiny);
  CHECK(memcmp(&tiny_kept, &tiny, sizeof tiny) == 0, "to_owned of short is the same value");
  jyt_str_retain(&tiny);
  jyt_str_release(&tiny);
  CHECK(jyt_sds_refs(data) == 1, "ownership: back to one reference");
  jyt_str_release(&s); /* the last reference: the runtime frees the block (ASan / leaks see it) */
}

static void test_cstr(void) {
  char scratch[32];
  char *heap = (char *)1;
  JytStr owned = jyt_str_from_bytes("a long String for the C side", 28);
  const char *c = jyt_str_cstr(&owned, scratch, sizeof scratch, &heap);
  CHECK(c == jyt_str_data(&owned) && heap == NULL && strcmp(c, "a long String for the C side") == 0, "cstr OWNED: no copy");
  JytStr small = jyt_str_from_bytes("eleven char", 11);
  c = jyt_str_cstr(&small, scratch, sizeof scratch, &heap);
  CHECK(c == (const char *)small.bytes && heap == NULL && strcmp(c, "eleven char") == 0, "cstr short < 12: the value's own bytes");
  JytStr twelve = jyt_str_from_bytes("twelve bytes", 12);
  c = jyt_str_cstr(&twelve, scratch, sizeof scratch, &heap);
  CHECK(c == scratch && heap == NULL && strcmp(c, "twelve bytes") == 0, "cstr short of 12: scratch copy");
  JytStr view = jyt_str_slice(&owned, 2, 20);
  c = jyt_str_cstr(&view, scratch, sizeof scratch, &heap);
  CHECK(c == scratch && heap == NULL && strlen(c) == 20 && memcmp(c, "long String for the ", 20) == 0, "cstr BORROWED: scratch copy");
  c = jyt_str_cstr(&view, scratch, 20, &heap);
  CHECK(heap != NULL && c == heap && strlen(c) == 20, "cstr BORROWED, scratch too small: heap copy");
  free(heap);
  c = jyt_str_cstr(&twelve, NULL, 0, &heap);
  CHECK(heap != NULL && c == heap && strcmp(c, "twelve bytes") == 0, "cstr with no scratch: heap copy");
  free(heap);
  JytStr empty = jyt_str_empty();
  c = jyt_str_cstr(&empty, NULL, 0, &heap);
  CHECK(heap == NULL && c[0] == 0, "cstr of the empty String");
  jyt_str_release(&owned);
}

/* A call that must abort (fail fast): run it in a child. */
static int aborts(void (*fn)(void)) {
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    freopen("/dev/null", "w", stderr);
    fn();
    _exit(0);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  return WIFSIGNALED(status) || (WIFEXITED(status) && WEXITSTATUS(status) != 0);
}

static void slice_past_end(void) {
  JytStr s = jyt_str_from_bytes("0123456789abcdef", 16);
  (void)jyt_str_slice(&s, 10, 7);
}
static void slice_start_past_end(void) {
  JytStr s = jyt_str_from_bytes("0123", 4);
  (void)jyt_str_slice(&s, 5, 0);
}
static void too_long(void) { (void)jyt_str_from_bytes("x", (size_t)UINT32_MAX + 1); }
static void static_not_literal(void) {
  char *sds = jyt_sds_new("not an immortal literal at all", 30);
  (void)jyt_str_from_static(sds);
}

static void test_fail_fast(void) {
  CHECK(aborts(slice_past_end), "slice past the end aborts");
  CHECK(aborts(slice_start_past_end), "slice starting past the end aborts");
  CHECK(aborts(too_long), "a String over 4 GiB aborts");
  CHECK(aborts(static_not_literal), "from_static on a non-literal aborts");
}

/* An aborting call whose standard error must name the cause. */
static int aborts_saying(void (*fn)(void), const char *needle) {
  fflush(stdout);
  int fds[2];
  if (pipe(fds) != 0) return 0;
  pid_t pid = fork();
  if (pid == 0) {
    close(fds[0]);
    dup2(fds[1], 2);
    fn();
    _exit(0);
  }
  close(fds[1]);
  char text[2048];
  size_t used = 0;
  ssize_t got;
  while (used < sizeof text - 1 && (got = read(fds[0], text + used, sizeof text - 1 - used)) > 0) used += (size_t)got;
  text[used] = 0;
  close(fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  int died = WIFSIGNALED(status) || (WIFEXITED(status) && WEXITSTATUS(status) != 0);
  if (!died || !strstr(text, needle)) printf("  (child %s; stderr: %.300s)\n", died ? "died" : "exited 0", text);
  return died && strstr(text, needle) != NULL;
}

/* A call that must run to the end in a child (an abort in it would otherwise end the whole driver). The child's
 * own CHECK failures make it exit non-zero; its passes are not counted here. */
static int completes(void (*fn)(void)) {
  fflush(stdout);
  long before = failures;
  pid_t pid = fork();
  if (pid == 0) {
    fn();
    fflush(stdout);
    _exit(failures != before ? 1 : 0);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* ---- address metadata: the class bits leave the top byte alone ---- */

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(hwaddress_sanitizer)
#define HEY_STR_TEST_SANITIZED_ADDRESSES 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define HEY_STR_TEST_SANITIZED_ADDRESSES 1
#endif

static void reserved_bits_address(void) {
  /* Never dereferenced: construction refuses the address before reading the prefix. */
  (void)jyt_str_borrow_bytes((const char *)(uintptr_t)(((uint64_t)1 << 54) | 0x1000u), 20);
}

static void tagged_top_byte_views(void) {
  /* Android 11+ puts a tag in the top byte of every heap pointer (Arm top-byte-ignore); 0xB4 is a typical one.
   * A view over such a pointer keeps the whole address, top byte included, and reads through it. */
  char *buffer = malloc(64);
  fill(buffer, 64, 21);
  const char *tagged = (const char *)((uintptr_t)buffer | ((uintptr_t)0xB4 << 56));
  JytStr view = jyt_str_borrow_bytes(tagged, 40);
  CHECK(jyt_str_class(&view) == JYT_STR_BORROWED && jyt_str_data(&view) == tagged, "tagged view keeps the top byte");
  check_value(&view, buffer, 40, "tagged view");
  JytStr piece = jyt_str_slice(&view, 3, 30);
  CHECK(jyt_str_data(&piece) == tagged + 3 && jyt_str_class(&piece) == JYT_STR_BORROWED, "slice of a tagged view");
  JytStr kept = jyt_str_to_owned(&view);
  CHECK(jyt_str_eq(&kept, &view) && jyt_str_class(&kept) == JYT_STR_OWNED, "to_owned of a tagged view copies");
  char scratch[64];
  char *heap = NULL;
  const char *c = jyt_str_cstr(&view, scratch, sizeof scratch, &heap);
  CHECK(c == scratch && memcmp(c, buffer, 40) == 0 && c[40] == 0, "cstr of a tagged view");
  jyt_str_release(&kept);
  free(buffer);
}

static void test_address_metadata(void) {
  CHECK(JYT_STR_CLASS_SHIFT == 54, "the class bits are bits 54-55 (frozen contract)");
  /* Pack and unpack without dereferencing: every class, with top-byte tags and a 52-bit address. */
  static const uint64_t addresses[] = {0x1000u, 0x0000fffffffffff0ull, 0x000ffffffffffff0ull, 0xB400007fdeadbee0ull,
                                       0xFF0000123456789aull, 0x0F003fffffffffffull};
  int bad = 0;
  for (size_t i = 0; i < sizeof addresses / sizeof addresses[0]; i++) {
    for (unsigned k = 0; k < 4; k++) {
      uint64_t word = jyt_str_word_pack((uintptr_t)addresses[i], (JytStrClass)k);
      if (jyt_str_word_address(word) != addresses[i] || jyt_str_word_class(word) != (JytStrClass)k) bad++;
      if ((word >> 56) != (addresses[i] >> 56)) bad++;
    }
  }
  CHECK(bad == 0, "class bits pack and unpack around tagged and 52-bit addresses (%d bad)", bad);
  CHECK(aborts_saying(reserved_bits_address, "bits 54-55"), "an address using bits 54-55 is refused by name");
#if defined(__aarch64__) && !defined(HEY_STR_TEST_SANITIZED_ADDRESSES)
  CHECK(completes(tagged_top_byte_views), "views over top-byte-tagged addresses (arm64 top-byte-ignore)");
#else
  printf("skip tagged-address reads: needs arm64 top-byte-ignore without an address sanitizer\n");
#endif
}

/* ---- the 12/13-byte boundary through every constructor ---- */

static void check_boundary(const JytStr *s, const char *bytes, size_t length, const char *what) {
  check_value(s, bytes, length, what);
  if (length <= 12) {
    CHECK(jyt_str_class(s) == JYT_STR_SHORT && memcmp(s->bytes, bytes, length) == 0, "%s: %zu bytes inline", what, length);
  } else {
    CHECK(jyt_str_class(s) != JYT_STR_SHORT && memcmp(s->bytes, bytes, 4) == 0, "%s: %zu bytes long, prefix copied", what, length);
  }
}

static void test_inline_boundary(void) {
  char bytes[40];
  fill(bytes, sizeof bytes, 33);
  JytStr parent = jyt_str_from_bytes(bytes, sizeof bytes);
  for (size_t length = 11; length <= 14; length++) {
    JytStr a = jyt_str_from_bytes(bytes, length);
    check_boundary(&a, bytes, length, "from_bytes");
    char *sds = jyt_sds_new(bytes, length);
    JytStr b = jyt_str_from_sds(sds);
    check_boundary(&b, bytes, length, "from_sds");
    JytStr c = jyt_str_adopt_sds(sds);
    check_boundary(&c, bytes, length, "adopt_sds");
    JytStr d = jyt_str_borrow_bytes(bytes, length);
    check_boundary(&d, bytes, length, "borrow_bytes");
    JytStr e = jyt_str_slice(&parent, 0, length);
    check_boundary(&e, bytes, length, "slice");
    JytStr f = jyt_str_to_owned(&e);
    check_boundary(&f, bytes, length, "to_owned of a slice");
    JytStr g = jyt_str_from_bytes(bytes, 5);
    jyt_str_append(&g, bytes + 5, length - 5);
    check_boundary(&g, bytes, length, "append");
    jyt_str_release(&a); jyt_str_release(&b); jyt_str_release(&c); jyt_str_release(&f); jyt_str_release(&g);
  }
  JytStr twelve = jyt_str_from_static(JYT_SDS("twelve bytes"));
  JytStr thirteen = jyt_str_from_static(JYT_SDS("thirteen byte"));
  check_boundary(&twelve, "twelve bytes", 12, "from_static");
  check_boundary(&thirteen, "thirteen byte", 13, "from_static");
  CHECK(jyt_str_class(&thirteen) == JYT_STR_STATIC, "a 13-byte literal is STATIC");
  jyt_str_release(&parent);
}

/* ---- NUL at the edges ---- */

static void test_nul_edges(void) {
  static const size_t lengths[] = {1, 11, 12, 13, 40};
  for (size_t li = 0; li < sizeof lengths / sizeof lengths[0]; li++) {
    size_t length = lengths[li];
    size_t spots[3] = {0, length / 2, length - 1};
    for (int si = 0; si < 3; si++) {
      char bytes[40];
      memset(bytes, 'n', sizeof bytes);
      bytes[spots[si]] = 0;
      JytStr s = jyt_str_from_bytes(bytes, length);
      check_value(&s, bytes, length, "NUL edge");
      CHECK(jyt_str_has_nul(&s), "has_nul: NUL at %zu of %zu", spots[si], length);
      char scratch[64];
      char *heap = NULL;
      const char *c = jyt_str_cstr(&s, scratch, sizeof scratch, &heap);
      CHECK(memcmp(c, bytes, length) == 0 && c[length] == 0, "cstr keeps every byte, NUL included (%zu of %zu)", spots[si], length);
      free(heap);
      JytStr without = jyt_str_from_bytes(bytes, spots[si]);
      CHECK(!jyt_str_eq(&s, &without) && jyt_str_cmp(&without, &s) < 0, "a String is not cut at its NUL (%zu of %zu)", spots[si], length);
      jyt_str_release(&s); jyt_str_release(&without);
    }
  }
}

/* ---- the 12-byte short String at the C boundary (no room for a NUL in the value) ---- */

static void test_cstr_twelve(void) {
  const char *text = "abcdefghijkl";
  JytStr twelve = jyt_str_from_bytes(text, 12);
  CHECK(jyt_str_class(&twelve) == JYT_STR_SHORT && twelve.bytes[11] == 'l', "12 bytes fill the value: no NUL inside it");
  char scratch[13];
  memset(scratch, 'x', sizeof scratch);
  char *heap = (char *)1;
  const char *c = jyt_str_cstr(&twelve, scratch, 13, &heap);
  CHECK(c == scratch && heap == NULL && strcmp(c, text) == 0, "12 bytes, scratch of exactly 13: scratch copy, NUL-terminated");
  c = jyt_str_cstr(&twelve, scratch, 12, &heap);
  CHECK(heap != NULL && c == heap && strcmp(c, text) == 0, "12 bytes, scratch of 12: heap copy, NUL-terminated");
  free(heap);
  c = jyt_str_cstr(&twelve, NULL, 0, &heap);
  CHECK(heap != NULL && c == heap && strcmp(c, text) == 0, "12 bytes, no scratch: heap copy");
  free(heap);
  JytStr nul_twelve = jyt_str_from_bytes("abc\0efghijkl", 12);
  c = jyt_str_cstr(&nul_twelve, scratch, sizeof scratch, &heap);
  CHECK(c == scratch && memcmp(c, "abc\0efghijkl", 13) == 0 && jyt_str_has_nul(&nul_twelve), "12 bytes with NUL: all copied, has_nul says so");
}

/* ---- escape: a view promoted before its parent dies ---- */

static void test_escape(void) {
  char bytes[64];
  fill(bytes, sizeof bytes, 44);
  JytStr parent = jyt_str_from_bytes(bytes, sizeof bytes);
  JytStr view = jyt_str_slice(&parent, 7, 50);
  JytStr stored = jyt_str_to_owned(&view); /* what a store, return or send does first */
  JytStr short_view = jyt_str_slice(&parent, 1, 12);
  jyt_str_release(&parent); /* the parent's block is freed here (ASan sees any later read of it) */
  check_value(&stored, bytes + 7, 50, "promoted view after its parent died");
  check_value(&short_view, bytes + 1, 12, "short slice after its parent died (a copy)");
  CHECK(jyt_sds_refs(jyt_str_data(&stored)) == 1, "the promoted copy is its own block");
  jyt_str_release(&stored);
}

/* ---- copy-on-write append ---- */

static void test_append(void) {
  char bytes[8192];
  fill(bytes, sizeof bytes, 55);
  /* Unique OWNED: grows in place, one reference, the block's own length and NUL follow. */
  JytStr s = jyt_str_from_bytes(bytes, 20);
  size_t moves = 0;
  const char *last = jyt_str_data(&s);
  for (size_t n = 20; n < 4096; n++) {
    jyt_str_append(&s, bytes + n, 1);
    if (jyt_str_data(&s) != last) { moves++; last = jyt_str_data(&s); }
  }
  check_value(&s, bytes, 4096, "4076 one-byte appends");
  CHECK(jyt_str_class(&s) == JYT_STR_OWNED && jyt_sds_refs(jyt_str_data(&s)) == 1, "appends keep one OWNED reference");
  CHECK(jyt_sds_length(jyt_str_data(&s)) == 4096 && jyt_str_data(&s)[4096] == 0, "the block's length and NUL follow");
  CHECK(moves < 16, "growth is geometric: %zu moves for 4076 appends", moves);

  /* Shared OWNED: copies; the other reference keeps the old bytes. */
  JytStr other = s;
  jyt_str_retain(&other);
  jyt_str_append(&s, "!", 1);
  CHECK(jyt_str_data(&s) != jyt_str_data(&other), "append to a shared block copies");
  check_value(&other, bytes, 4096, "the other reference after a shared append");
  CHECK(jyt_sds_refs(jyt_str_data(&other)) == 1 && jyt_sds_refs(jyt_str_data(&s)) == 1, "each block back to one reference");
  jyt_str_release(&other);

  /* Appending a String to itself (the bytes live in the block that would grow): correct bytes. */
  JytStr self = jyt_str_from_bytes(bytes, 30);
  jyt_str_append(&self, jyt_str_data(&self), 30);
  char doubled[60];
  memcpy(doubled, bytes, 30);
  memcpy(doubled + 30, bytes, 30);
  check_value(&self, doubled, 60, "append to itself");

  /* STATIC and BORROWED are copied; the literal and the parent are untouched. */
  const char *literal = JYT_SDS("a static literal to extend");
  JytStr st = jyt_str_from_static(literal);
  jyt_str_append(&st, "!", 1);
  CHECK(jyt_str_class(&st) == JYT_STR_OWNED && strcmp(literal, "a static literal to extend") == 0, "append to STATIC copies");
  JytStr parent = jyt_str_from_bytes(bytes, 64);
  JytStr view = jyt_str_slice(&parent, 4, 30);
  jyt_str_append(&view, "?", 1);
  CHECK(jyt_str_class(&view) == JYT_STR_OWNED && memcmp(jyt_str_data(&parent), bytes, 64) == 0, "append to BORROWED copies");
  CHECK(jyt_sds_refs(jyt_str_data(&parent)) == 1, "the parent keeps one reference");

  /* Short stays short up to 12, then becomes OWNED. */
  JytStr tiny = jyt_str_from_bytes("abc", 3);
  jyt_str_append(&tiny, "defghijkl", 9);
  CHECK(jyt_str_class(&tiny) == JYT_STR_SHORT && jyt_str_length(&tiny) == 12, "3 + 9 bytes stay inline");
  jyt_str_append(&tiny, jyt_str_data(&tiny), 1); /* its own first byte: the copy reads the value before it changes */
  check_value(&tiny, "abcdefghijkla", 13, "short to long by appending its own byte");
  jyt_str_release(&s); jyt_str_release(&self); jyt_str_release(&st); jyt_str_release(&parent); jyt_str_release(&view);
  jyt_str_release(&tiny);
}

static void append_too_long(void) {
  JytStr s = jyt_str_from_bytes("0123456789abcdef", 16);
  s.length = UINT32_MAX - 1; /* a forged length: the check must come before any copy */
  jyt_str_append(&s, "xy", 2);
}

/* ---- actor transfer: values sent to other threads ---- */

enum { TRANSFER_THREADS = 8, TRANSFER_ROUNDS = 2000 };

typedef struct {
  JytStr owned;    /* a shared OWNED reference the receiver must release */
  JytStr promoted; /* a view the sender promoted before sending */
  JytStr tiny;     /* a short value, sent by copy */
  size_t owned_len, promoted_len, tiny_len;
  long bad;
} TransferMessage;

static void *transfer_receiver(void *raw) {
  TransferMessage *m = raw;
  for (int round = 0; round < TRANSFER_ROUNDS; round++) {
    JytStr extra = m->owned;
    jyt_str_retain(&extra);
    if (jyt_str_length(&extra) != m->owned_len) m->bad++;
    JytStr view = jyt_str_slice(&extra, 3, 40); /* a view inside this turn */
    JytStr kept = jyt_str_to_owned(&view);
    if (!jyt_str_eq(&kept, &view)) m->bad++;
    jyt_str_release(&kept);
    jyt_str_release(&extra);
    if (jyt_str_length(&m->promoted) != m->promoted_len || jyt_str_length(&m->tiny) != m->tiny_len) m->bad++;
  }
  jyt_str_release(&m->owned);
  jyt_str_release(&m->promoted);
  return NULL;
}

static void test_actor_transfer(void) {
  char bytes[256];
  fill(bytes, sizeof bytes, 66);
  JytStr shared = jyt_str_from_bytes(bytes, 200);
  JytStr parent = jyt_str_from_bytes(bytes, 120);
  static TransferMessage messages[TRANSFER_THREADS];
  pthread_t threads[TRANSFER_THREADS];
  for (int t = 0; t < TRANSFER_THREADS; t++) {
    TransferMessage *m = &messages[t];
    m->owned = shared;
    jyt_str_retain(&m->owned);
    JytStr view = jyt_str_slice(&parent, (size_t)t, 60);
    m->promoted = jyt_str_to_owned(&view); /* BORROWED never crosses: promoted first */
    m->tiny = jyt_str_from_bytes(bytes + t, 9);
    m->owned_len = jyt_str_length(&shared);
    m->promoted_len = jyt_str_length(&m->promoted);
    m->tiny_len = jyt_str_length(&m->tiny);
    m->bad = 0;
  }
  jyt_str_release(&parent); /* the views' parent dies before any receiver runs */
  for (int t = 0; t < TRANSFER_THREADS; t++) pthread_create(&threads[t], NULL, transfer_receiver, &messages[t]);
  /* While receivers hold references, the sender's append must copy, never write the shared block. */
  JytStr mine = shared;
  jyt_str_retain(&mine);
  jyt_str_append(&mine, "tail", 4);
  CHECK(jyt_str_data(&mine) != jyt_str_data(&shared), "append while receivers share the block copies");
  long bad = 0;
  for (int t = 0; t < TRANSFER_THREADS; t++) {
    pthread_join(threads[t], NULL);
    bad += messages[t].bad;
  }
  CHECK(bad == 0, "receivers saw the sent bytes in every round (%ld bad)", bad);
  CHECK(jyt_sds_refs(jyt_str_data(&shared)) == 1, "every receiver's reference came back (refs %zu)", jyt_sds_refs(jyt_str_data(&shared)));
  check_value(&shared, bytes, 200, "the shared String after the receivers");
  jyt_str_release(&mine);
  jyt_str_release(&shared);
}

int main(int argc, char **argv) {
  /* --no-fork skips the abort cases, which run in a forked child: macOS `leaks --atExit` waits forever on one. */
  int fork_cases = !(argc > 1 && strcmp(argv[1], "--no-fork") == 0);
  jyt_runtime_init();
  test_layout();
  test_constructors();
  test_static();
  test_embedded_nul_and_utf8();
  test_prefix_cases();
  test_all_pairs();
  test_slices();
  test_ownership();
  test_cstr();
  test_inline_boundary();
  test_nul_edges();
  test_cstr_twelve();
  test_escape();
  test_append();
  test_actor_transfer();
  if (fork_cases) test_fail_fast();
  if (fork_cases) test_address_metadata();
  if (fork_cases) CHECK(aborts_saying(append_too_long, "4 GiB"), "an append past 4 GiB is refused by name");
  printf("jyt_str: %s (%ld passed, %ld failed)\n", failures ? "FAIL" : "PASS", passes, failures);
  return failures ? 1 : 0;
}
