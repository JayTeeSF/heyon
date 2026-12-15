// SPDX-License-Identifier: Apache-2.0
/* Build-only INV-1 abi_id probe, never linked into a product binary: layout facts must be compiler-computed, never text-extracted from the struct. */
#include <stdio.h>
#include <stddef.h>

#include "hey_runtime.h"
#include "hey_str.h"

/* as/as.bytes_value are anonymous types, so _Alignof must use an expression (GNU ext); naming them in hey_runtime.h would edit the ABI being measured. */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wgnu-alignof-expression"
#endif

#define HEY_ABI_PROBE_FACT(name, value) \
  printf("%s=%llu\n", (name), (unsigned long long)(value))

int main(void) {
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_NIL", HEY_NIL);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_STRING", HEY_STRING);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_INT", HEY_INT);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_BOOL", HEY_BOOL);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_ACTOR", HEY_ACTOR);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_STOP", HEY_STOP);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_JSON", HEY_JSON);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_ARRAY", HEY_ARRAY);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_FLOAT", HEY_FLOAT);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_BYTES", HEY_BYTES);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_IO_HANDLE", HEY_IO_HANDLE);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_CALLABLE", HEY_CALLABLE);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_ACTOR_DEFINITION", HEY_ACTOR_DEFINITION);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_BIGINT", HEY_BIGINT);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_SECRET", HEY_SECRET);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_TENSOR", HEY_TENSOR);
  HEY_ABI_PROBE_FACT("enum.HeyKind.HEY_NATIVE_HANDLE", HEY_NATIVE_HANDLE);

  /* The ptr -> ptr archive ABI passes HeyValue *, so both the value and the pointer facts are ABI-relevant. */
  HEY_ABI_PROBE_FACT("sizeof.HeyValue", sizeof(HeyValue));
  HEY_ABI_PROBE_FACT("alignof.HeyValue", _Alignof(HeyValue));
  HEY_ABI_PROBE_FACT("sizeof.HeyValuePtr", sizeof(HeyValue *));
  HEY_ABI_PROBE_FACT("alignof.HeyValuePtr", _Alignof(HeyValue *));

  HEY_ABI_PROBE_FACT("sizeof.HeyKind", sizeof(HeyKind));
  HEY_ABI_PROBE_FACT("alignof.HeyKind", _Alignof(HeyKind));
  HEY_ABI_PROBE_FACT("offsetof.HeyValue.kind", offsetof(HeyValue, kind));
  HEY_ABI_PROBE_FACT("offsetof.HeyValue.as", offsetof(HeyValue, as));

  HEY_ABI_PROBE_FACT("sizeof.HeyValue.as", sizeof(((HeyValue *)0)->as));
  HEY_ABI_PROBE_FACT("alignof.HeyValue.as", _Alignof(((HeyValue *)0)->as));

  /* A widened or narrowed union arm changes payload layout even when the total size is unchanged. */
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  HEY_ABI_PROBE_FACT("layout.compact16", 1);
  HEY_ABI_PROBE_FACT("sizeof.as.str_compact", sizeof(((HeyValue *)0)->as.str_compact));
  HEY_ABI_PROBE_FACT("sizeof.as.bytes_box", sizeof(((HeyValue *)0)->as.bytes_box));
#else
  HEY_ABI_PROBE_FACT("sizeof.as.str", sizeof(((HeyValue *)0)->as.str));
  HEY_ABI_PROBE_FACT("alignof.as.str", _Alignof(((HeyValue *)0)->as.str));
#endif
  HEY_ABI_PROBE_FACT("sizeof.HeyStr", sizeof(HeyStr));
  HEY_ABI_PROBE_FACT("alignof.HeyStr", _Alignof(HeyStr));
  HEY_ABI_PROBE_FACT("offsetof.HeyStr.length", offsetof(HeyStr, length));
  HEY_ABI_PROBE_FACT("offsetof.HeyStr.prefix", offsetof(HeyStr, bytes));
  HEY_ABI_PROBE_FACT("offsetof.HeyStr.word", offsetof(HeyStr, bytes) + sizeof(uint32_t));
  HEY_ABI_PROBE_FACT("sizeof.as.int_value", sizeof(((HeyValue *)0)->as.int_value));
  HEY_ABI_PROBE_FACT("sizeof.as.float_value", sizeof(((HeyValue *)0)->as.float_value));
  HEY_ABI_PROBE_FACT("sizeof.as.bool_value", sizeof(((HeyValue *)0)->as.bool_value));
  HEY_ABI_PROBE_FACT("sizeof.as.actor_value", sizeof(((HeyValue *)0)->as.actor_value));
  HEY_ABI_PROBE_FACT("sizeof.as.json_value", sizeof(((HeyValue *)0)->as.json_value));
  HEY_ABI_PROBE_FACT("sizeof.as.array_value", sizeof(((HeyValue *)0)->as.array_value));
#ifndef HEY_VALUE_LAYOUT_COMPACT16
  HEY_ABI_PROBE_FACT("sizeof.as.bytes_value", sizeof(((HeyValue *)0)->as.bytes_value));
  HEY_ABI_PROBE_FACT("alignof.as.bytes_value", _Alignof(((HeyValue *)0)->as.bytes_value));
#endif
  HEY_ABI_PROBE_FACT("sizeof.as.io_handle_value", sizeof(((HeyValue *)0)->as.io_handle_value));
  HEY_ABI_PROBE_FACT("sizeof.as.callable_value", sizeof(((HeyValue *)0)->as.callable_value));

  /* Bytes retain their independent counted native-view layout. Boxed String
     bytes are accessed through a live value borrow, never an old pointer alias. */
#ifndef HEY_VALUE_LAYOUT_COMPACT16
  HEY_ABI_PROBE_FACT("offsetof.as.bytes_value.data", offsetof(HeyValue, as.bytes_value.data));
  HEY_ABI_PROBE_FACT("offsetof.as.bytes_value.length", offsetof(HeyValue, as.bytes_value.length));
  HEY_ABI_PROBE_FACT("offsetof.as.bytes_value.backing", offsetof(HeyValue, as.bytes_value.backing));
  HEY_ABI_PROBE_FACT("offsetof.as.str", offsetof(HeyValue, as.str));
#endif

  HEY_ABI_PROBE_FACT("sizeof.c.void_ptr", sizeof(void *));
  HEY_ABI_PROBE_FACT("sizeof.c.char_ptr", sizeof(char *));
  HEY_ABI_PROBE_FACT("sizeof.c.int", sizeof(int));
  HEY_ABI_PROBE_FACT("sizeof.c.long", sizeof(long));
  HEY_ABI_PROBE_FACT("sizeof.c.size_t", sizeof(size_t));
  HEY_ABI_PROBE_FACT("sizeof.c.double", sizeof(double));
  HEY_ABI_PROBE_FACT("alignof.c.void_ptr", _Alignof(void *));
  HEY_ABI_PROBE_FACT("alignof.c.long", _Alignof(long));
  HEY_ABI_PROBE_FACT("alignof.c.double", _Alignof(double));

  {
    /* Byte order is an ABI fact a cross-target archive must not ignore. */
    unsigned long probe_word = 1UL;
    unsigned char first_byte = *(const unsigned char *)&probe_word;
    HEY_ABI_PROBE_FACT("byte_order.little_endian", first_byte == 1u ? 1u : 0u);
  }

  return 0;
}
