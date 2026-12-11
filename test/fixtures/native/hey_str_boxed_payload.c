#include "hey_runtime.h"
#include "hey_str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "FAIL boxed HeyStr: %s\n", message); exit(3); }
}

/* Observe the actual public payload, not an alternate test-only constructor. */
static void check_payload(const HeyValue *value, const char *bytes, size_t length) {
  HeyStr stored;
  require(sizeof(value->as.str) == sizeof stored,
          "canonical boxed String payload is still larger than 16 bytes");
  memcpy(&stored, &value->as.str, sizeof stored);
  require(hey_str_length(&stored) == length, "stored length differs from bytes");
  require(!memcmp(hey_str_data(&stored), bytes, length), "stored carrier loses counted bytes");
  require(hey_str_is_short(&stored) == (length <= HEY_STR_INLINE_MAX), "wrong inline boundary");
  require(hey_str_class(&stored) != HEY_STR_BORROWED, "borrowed String escaped into a box");
  if (length <= HEY_STR_INLINE_MAX)
    require(hey_string_value_data(value) == (const char *)&value->as.str + 4,
            "short String data is not inside its stable owner");
}

int main(void) {
  static const size_t lengths[] = {0, 1, 12, 13, 96};
  char bytes[96];
  memset(bytes, 'q', sizeof bytes); bytes[0] = 0; bytes[8] = 0;
  hey_runtime_init();
  for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
    size_t length = lengths[i];
    HeyValue value = hey_string_from_range(bytes, length);
    check_payload(&value, bytes, length);
    HeyValue clone = hey_value_clone(value);
    hey_value_release(value);
    check_payload(&clone, bytes, length);
    HeyValue *box = hey_llvm_string_range_value(bytes, length);
    check_payload(box, bytes, length);
    hey_llvm_release_value_ptr(box);
    hey_value_release(clone);
  }
  HeyStr parent = hey_str_from_bytes(bytes, sizeof bytes);
  HeyStr view = hey_str_slice(&parent, 3, 40);
  HeyValue *escaped = hey_llvm_string_box(&view);
  hey_str_release(&parent);
  check_payload(escaped, bytes + 3, 40);
  hey_llvm_release_value_ptr(escaped);
  hey_runtime_shutdown();
  puts("Boxed HeyStr PASS: one 16-byte payload, inline boundary, counted bytes, clone and borrowed escape");
  return 0;
}
