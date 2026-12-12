#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "FAIL boxed JytStr: %s\n", message); exit(3); }
}

/* Observe the actual public payload, not an alternate test-only constructor. */
static void check_payload(const JytValue *value, const char *bytes, size_t length) {
  JytStr stored;
  require(sizeof(value->as.str) == sizeof stored,
          "canonical boxed String payload is still larger than 16 bytes");
  memcpy(&stored, &value->as.str, sizeof stored);
  require(jyt_str_length(&stored) == length, "stored length differs from bytes");
  require(!memcmp(jyt_str_data(&stored), bytes, length), "stored carrier loses counted bytes");
  require(jyt_str_is_short(&stored) == (length <= JYT_STR_INLINE_MAX), "wrong inline boundary");
  require(jyt_str_class(&stored) != JYT_STR_BORROWED, "borrowed String escaped into a box");
  if (length <= JYT_STR_INLINE_MAX)
    require(jyt_string_value_data(value) == (const char *)&value->as.str + 4,
            "short String data is not inside its stable owner");
}

int main(void) {
  static const size_t lengths[] = {0, 1, 12, 13, 96};
  char bytes[96];
  memset(bytes, 'q', sizeof bytes); bytes[0] = 0; bytes[8] = 0;
  jyt_runtime_init();
  for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
    size_t length = lengths[i];
    JytValue value = jyt_string_from_range(bytes, length);
    check_payload(&value, bytes, length);
    JytValue clone = jyt_value_clone(value);
    jyt_value_release(value);
    check_payload(&clone, bytes, length);
    JytValue *box = jyt_llvm_string_range_value(bytes, length);
    check_payload(box, bytes, length);
    jyt_llvm_release_value_ptr(box);
    jyt_value_release(clone);
  }
  JytStr parent = jyt_str_from_bytes(bytes, sizeof bytes);
  JytStr view = jyt_str_slice(&parent, 3, 40);
  JytValue *escaped = jyt_llvm_string_box(&view);
  jyt_str_release(&parent);
  check_payload(escaped, bytes + 3, 40);
  jyt_llvm_release_value_ptr(escaped);
  jyt_runtime_shutdown();
  puts("Boxed JytStr PASS: one 16-byte payload, inline boundary, counted bytes, clone and borrowed escape");
  return 0;
}
