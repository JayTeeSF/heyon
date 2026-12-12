#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

static JytValue *owned, *borrowed;
static long created, discharged;
static char *raw[16];
static long raw_created, raw_discharged;

extern char *hey_llvm_value_to_raw_string_cstr(JytValue *);
extern void jyt_llvm_release_string_ptr(char *);
static char *copy_track_raw(char *text) {
  for (int i = 0; i < 16; ++i) if (!raw[i]) {
    raw[i] = text; ++raw_created; return text;
  }
  fprintf(stderr, "RED: raw copy allocations remain live\n"); exit(1);
}
char *copy_observe_raw(JytValue *value) {
  return copy_track_raw(hey_llvm_value_to_raw_string_cstr(value));
}
extern char *hey_llvm_trim_string(const char *);
char *copy_observe_trim(const char *text) {
  return copy_track_raw(hey_llvm_trim_string(text));
}
JytValue *copy_observe_index(JytValue *items, long index) {
  if (owned) { fprintf(stderr, "RED: previous index carrier leaked\n"); exit(1); }
  owned = jyt_llvm_json_get_index_value(items, index); ++created; return owned;
}
extern JytValue *jyt_llvm_json_get_key_value(JytValue *, const char *);
JytValue *copy_observe_field(JytValue *fields, const char *key) {
  if (owned) { fprintf(stderr, "RED: previous field carrier leaked\n"); exit(1); }
  owned=jyt_llvm_json_get_key_value(fields,key); ++created; return owned;
}
extern JytValue *jyt_llvm_slice_value(JytValue *, long, long);
extern char *hey_llvm_slice_string(const char *, long, long);
JytValue *copy_observe_slice(JytValue *input, long start, long count) {
  if (owned) { fputs("RED: previous slice carrier leaked\n",stderr); exit(1); }
  owned=jyt_llvm_slice_value(input,start,count); ++created; return owned;
}
JytValue *copy_observe_slice_string(const char *input, long start, long count) {
  if (owned) { fputs("RED: previous slice carrier leaked\n",stderr); exit(1); }
  owned=hey_llvm_slice_string_value(input,start,count); ++created; return owned;
}
JytValue *copy_observe_trim_boxed(JytValue *input) {
  if (owned) { fputs("RED: previous trim carrier leaked\n",stderr); exit(1); }
  owned=hey_llvm_trim_boxed_value(input); ++created; return owned;
}
char *copy_observe_raw_slice(const char *input, long start, long count) {
  return copy_track_raw(hey_llvm_slice_string(input,start,count));
}
void copy_observe_raw_release(char *text) {
  for (int i = 0; i < 16; ++i) if (raw[i] == text) {
    raw[i] = NULL; ++raw_discharged;
    jyt_llvm_release_string_ptr(text); return;
  }
  fprintf(stderr, "RED: unowned raw string released\n"); exit(1);
}

JytValue *copy_provider(void) {
  if (owned) { fprintf(stderr, "RED: previous owned String carrier leaked\n"); exit(1); }
  owned = hey_llvm_string_value(HEY_SDS_ARG("snow 雪 \"quoted\" café"));
  ++created;
  return owned;
}

/* Observe real release calls, then delegate to the real runtime. */
void copy_observe_release(JytValue *value) {
  if (value == borrowed) { fprintf(stderr, "RED: borrowed local was released\n"); exit(1); }
  if (value == owned) { owned = NULL; ++discharged; }
  jyt_llvm_release_value_ptr(value);
}

long copy_consumer(const char *text) {
  if (strcmp(text, "snow 雪 \"quoted\" café")) { fprintf(stderr, "RED: copy lost String content\n"); exit(1); }
  return (long)strlen(text);
}

const char *copy_echo(const char *text) { return text; }
JytValue *copy_text_consumer(const char *text) {
  copy_consumer(text);
  if (owned) { fprintf(stderr, "RED: child result not discharged before parent\n"); exit(1); }
  owned = hey_llvm_string_value((JytSds){text}); ++created; return owned;
}

/* Definitions and the independently derived cell list are generated from the
   real emitter result. The harness frees only raw results it owns. */
#include "copy_cells.h"

int main(int argc, char **argv) {
  long count = argc > 1 ? strtol(argv[1], NULL, 10) : 10000;
  if (count <= 0) return 2;
  borrowed = hey_llvm_string_value(HEY_SDS_ARG("snow 雪 \"quoted\" café"));
  JytValue item = jyt_string("snow 雪 \"quoted\" café");
  /* new_values takes each element; the array, not this stack alias, owns it. */
  JytValue items = jyt_json_array_new_values(1, &item);
  JytValue fields=jyt_json_put_key(jyt_nil(),"initializer_expression",jyt_string("snow 雪 \"quoted\" café"));
  for (long i = 0; i < count; ++i) {
    if (copy_run_cells(borrowed, &items, &fields)) return 1;
    if (owned || created != discharged) {
      fprintf(stderr, "RED: owned boxed String copy leaked created=%ld discharged=%ld\n", created, discharged);
      return 1;
    }
    if (strcmp(borrowed->as.string_value, "snow 雪 \"quoted\" café")) return 1;
  }
  jyt_llvm_release_value_ptr(borrowed);
  jyt_value_release(items);
  jyt_value_release(fields);
  printf("boxed_string_copy=PASS created=%ld discharged=%ld borrowed-live UTF8\n", created, discharged);
  printf("raw_string_copy=PASS created=%ld discharged=%ld\n", raw_created, raw_discharged);
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage)) return 2;
  long rss = usage.ru_maxrss;
#ifndef __APPLE__
  rss *= 1024;
#endif
  printf("string_copy_memory iterations=%ld max_rss=%ld\n", count, rss);
  return 0;
}
