// SPDX-License-Identifier: Apache-2.0
/* Build-only INV-1 abi_id probe, never linked into a product binary: layout facts must be compiler-computed, never text-extracted from the struct. */
#include <stdio.h>
#include <stddef.h>

#include "jyt_runtime.h"
#include "jyt_str.h"

/* as/as.bytes_value are anonymous types, so _Alignof must use an expression (GNU ext); naming them in jyt_runtime.h would edit the ABI being measured. */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wgnu-alignof-expression"
#endif

#define JYT_ABI_PROBE_FACT(name, value) \
  printf("%s=%llu\n", (name), (unsigned long long)(value))

int main(void) {
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_NIL", JYT_NIL);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_STRING", JYT_STRING);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_INT", JYT_INT);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_BOOL", JYT_BOOL);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_ACTOR", JYT_ACTOR);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_STOP", JYT_STOP);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_JSON", JYT_JSON);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_ARRAY", JYT_ARRAY);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_FLOAT", JYT_FLOAT);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_BYTES", JYT_BYTES);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_IO_HANDLE", JYT_IO_HANDLE);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_CALLABLE", JYT_CALLABLE);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_ACTOR_DEFINITION", JYT_ACTOR_DEFINITION);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_BIGINT", JYT_BIGINT);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_SECRET", JYT_SECRET);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_TENSOR", JYT_TENSOR);
  JYT_ABI_PROBE_FACT("enum.JytKind.JYT_NATIVE_HANDLE", JYT_NATIVE_HANDLE);

  /* The ptr -> ptr archive ABI passes JytValue *, so both the value and the pointer facts are ABI-relevant. */
  JYT_ABI_PROBE_FACT("sizeof.JytValue", sizeof(JytValue));
  JYT_ABI_PROBE_FACT("alignof.JytValue", _Alignof(JytValue));
  JYT_ABI_PROBE_FACT("sizeof.JytValuePtr", sizeof(JytValue *));
  JYT_ABI_PROBE_FACT("alignof.JytValuePtr", _Alignof(JytValue *));

  JYT_ABI_PROBE_FACT("sizeof.JytKind", sizeof(JytKind));
  JYT_ABI_PROBE_FACT("alignof.JytKind", _Alignof(JytKind));
  JYT_ABI_PROBE_FACT("offsetof.JytValue.kind", offsetof(JytValue, kind));
  JYT_ABI_PROBE_FACT("offsetof.JytValue.as", offsetof(JytValue, as));

  JYT_ABI_PROBE_FACT("sizeof.JytValue.as", sizeof(((JytValue *)0)->as));
  JYT_ABI_PROBE_FACT("alignof.JytValue.as", _Alignof(((JytValue *)0)->as));

  /* A widened or narrowed union arm changes payload layout even when the total size is unchanged. */
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  JYT_ABI_PROBE_FACT("layout.compact16", 1);
  JYT_ABI_PROBE_FACT("sizeof.as.str_compact", sizeof(((JytValue *)0)->as.str_compact));
  JYT_ABI_PROBE_FACT("sizeof.as.bytes_box", sizeof(((JytValue *)0)->as.bytes_box));
#else
  JYT_ABI_PROBE_FACT("sizeof.as.str", sizeof(((JytValue *)0)->as.str));
  JYT_ABI_PROBE_FACT("alignof.as.str", _Alignof(((JytValue *)0)->as.str));
#endif
  JYT_ABI_PROBE_FACT("sizeof.JytStr", sizeof(JytStr));
  JYT_ABI_PROBE_FACT("alignof.JytStr", _Alignof(JytStr));
  JYT_ABI_PROBE_FACT("offsetof.JytStr.length", offsetof(JytStr, length));
  JYT_ABI_PROBE_FACT("offsetof.JytStr.prefix", offsetof(JytStr, bytes));
  JYT_ABI_PROBE_FACT("offsetof.JytStr.word", offsetof(JytStr, bytes) + sizeof(uint32_t));
  JYT_ABI_PROBE_FACT("sizeof.as.int_value", sizeof(((JytValue *)0)->as.int_value));
  JYT_ABI_PROBE_FACT("sizeof.as.float_value", sizeof(((JytValue *)0)->as.float_value));
  JYT_ABI_PROBE_FACT("sizeof.as.bool_value", sizeof(((JytValue *)0)->as.bool_value));
  JYT_ABI_PROBE_FACT("sizeof.as.actor_value", sizeof(((JytValue *)0)->as.actor_value));
  JYT_ABI_PROBE_FACT("sizeof.as.json_value", sizeof(((JytValue *)0)->as.json_value));
  JYT_ABI_PROBE_FACT("sizeof.as.array_value", sizeof(((JytValue *)0)->as.array_value));
#ifndef JYT_VALUE_LAYOUT_COMPACT16
  JYT_ABI_PROBE_FACT("sizeof.as.bytes_value", sizeof(((JytValue *)0)->as.bytes_value));
  JYT_ABI_PROBE_FACT("alignof.as.bytes_value", _Alignof(((JytValue *)0)->as.bytes_value));
#endif
  JYT_ABI_PROBE_FACT("sizeof.as.io_handle_value", sizeof(((JytValue *)0)->as.io_handle_value));
  JYT_ABI_PROBE_FACT("sizeof.as.callable_value", sizeof(((JytValue *)0)->as.callable_value));

  /* Bytes retain their independent counted native-view layout. Boxed String
     bytes are accessed through a live value borrow, never an old pointer alias. */
#ifndef JYT_VALUE_LAYOUT_COMPACT16
  JYT_ABI_PROBE_FACT("offsetof.as.bytes_value.data", offsetof(JytValue, as.bytes_value.data));
  JYT_ABI_PROBE_FACT("offsetof.as.bytes_value.length", offsetof(JytValue, as.bytes_value.length));
  JYT_ABI_PROBE_FACT("offsetof.as.bytes_value.backing", offsetof(JytValue, as.bytes_value.backing));
  JYT_ABI_PROBE_FACT("offsetof.as.str", offsetof(JytValue, as.str));
#endif

  JYT_ABI_PROBE_FACT("sizeof.c.void_ptr", sizeof(void *));
  JYT_ABI_PROBE_FACT("sizeof.c.char_ptr", sizeof(char *));
  JYT_ABI_PROBE_FACT("sizeof.c.int", sizeof(int));
  JYT_ABI_PROBE_FACT("sizeof.c.long", sizeof(long));
  JYT_ABI_PROBE_FACT("sizeof.c.size_t", sizeof(size_t));
  JYT_ABI_PROBE_FACT("sizeof.c.double", sizeof(double));
  JYT_ABI_PROBE_FACT("alignof.c.void_ptr", _Alignof(void *));
  JYT_ABI_PROBE_FACT("alignof.c.long", _Alignof(long));
  JYT_ABI_PROBE_FACT("alignof.c.double", _Alignof(double));

  {
    /* Byte order is an ABI fact a cross-target archive must not ignore. */
    unsigned long probe_word = 1UL;
    unsigned char first_byte = *(const unsigned char *)&probe_word;
    JYT_ABI_PROBE_FACT("byte_order.little_endian", first_byte == 1u ? 1u : 0u);
  }

  return 0;
}
