// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_NATIVE_ABI_H
#define HEY_NATIVE_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HEY_NATIVE_ABI_VERSION 2u
#define HEY_NATIVE_FUNCTION_BLOCKING 0x00000001u
#define HEY_NATIVE_FUNCTION_THREAD_SAFE 0x00000002u
#define HEY_NATIVE_RETURN_OWNED 0x00000004u
#define HEY_NATIVE_RETURN_NULLABLE 0x00000008u
/* A function the Heyon compiler emitted into a Heyon-compiled library (a compiled REPL entry). Only such a
 * function may use HEY_NATIVE_VALUE_HEY, and a library with one is resident: it is never closed. The
 * generator (heyon native) never writes this flag, so package C cannot see a Heyon value. */
#define HEY_NATIVE_FUNCTION_HEY_ABI 0x00000010u

#ifndef HEY_NATIVE_EXPORT
#if defined(_WIN32)
#define HEY_NATIVE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define HEY_NATIVE_EXPORT __attribute__((visibility("default")))
#else
#define HEY_NATIVE_EXPORT
#endif
#endif

typedef uint8_t HeyNativeBool;
typedef uintptr_t HeyNativeHandle;
#ifndef HEY_NATIVE_HANDLE_FINALIZER_DEFINED
#define HEY_NATIVE_HANDLE_FINALIZER_DEFINED
typedef void (*HeyNativeHandleFinalizer)(void *ptr);
#endif

typedef struct HeyNativeUtf8View {
  const char *data;
  size_t length;
} HeyNativeUtf8View;

typedef struct HeyNativeBytesView {
  const uint8_t *data;
  size_t length;
} HeyNativeBytesView;

typedef struct HeyNativeOwnedBytes {
  uint8_t *data;
  size_t length;
  void (*release)(void *context, uint8_t *data, size_t length);
  void *context;
} HeyNativeOwnedBytes;

typedef struct HeyNativeErrorV1 {
  int32_t code;
  const char *message;
  size_t message_length;
} HeyNativeErrorV1;

typedef enum HeyNativeValueTagV1 {
  HEY_NATIVE_VALUE_NIL = 0,
  HEY_NATIVE_VALUE_BOOL = 1,
  HEY_NATIVE_VALUE_I64 = 2,
  HEY_NATIVE_VALUE_U64 = 3,
  HEY_NATIVE_VALUE_F64 = 4,
  HEY_NATIVE_VALUE_UTF8 = 5,
  HEY_NATIVE_VALUE_BYTES = 6,
  HEY_NATIVE_VALUE_OWNED_BYTES = 7,
  HEY_NATIVE_VALUE_HANDLE = 8,
  /* A Heyon value, legal only on a HEY_NATIVE_FUNCTION_HEY_ABI function. `as.hey` is the runtime's own value cell,
   * opaque here. As an argument it is borrowed for the call; as a result the callee stores a cell it owns and
   * the caller takes it unchanged. */
  HEY_NATIVE_VALUE_HEY = 9
} HeyNativeValueTagV1;

typedef struct HeyNativeValueV1 {
  uint32_t tag;
  uint32_t flags;
  union {
    HeyNativeBool boolean;
    int64_t i64;
    uint64_t u64;
    double f64;
    HeyNativeUtf8View utf8;
    HeyNativeBytesView bytes;
    HeyNativeOwnedBytes owned_bytes;
    HeyNativeHandle handle;
    void *hey;
  } as;
} HeyNativeValueV1;

typedef int (*HeyNativeInvokeV1)(
  size_t function_index,
  const HeyNativeValueV1 *arguments,
  size_t argument_count,
  HeyNativeValueV1 *result,
  HeyNativeErrorV1 *error
);

typedef struct HeyNativeFunctionV1 {
  const char *name;
  const char *symbol;
  const char *signature;
  uint32_t flags;
  const uint32_t *argument_tags;
  size_t argument_count;
  uint32_t return_tag;
} HeyNativeFunctionV1;

typedef struct HeyNativeExtensionV1 {
  uint32_t abi_version;
  const char *package_name;
  const char *package_version;
  const char *target;
  const char *manifest_sha256;
  const HeyNativeFunctionV1 *functions;
  size_t function_count;
  HeyNativeInvokeV1 invoke;
  void (*shutdown)(void);
} HeyNativeExtensionV1;

typedef enum HeyNativeRowCellTagV1 {
  HEY_NATIVE_ROW_CELL_NULL = 0,
  HEY_NATIVE_ROW_CELL_BOOL = 1,
  HEY_NATIVE_ROW_CELL_I64 = 2,
  HEY_NATIVE_ROW_CELL_F64 = 3,
  HEY_NATIVE_ROW_CELL_TEXT = 4,
  HEY_NATIVE_ROW_CELL_BYTES = 5
} HeyNativeRowCellTagV1;

#define HEY_NATIVE_ROW_BATCH_MAGIC_0 'H'
#define HEY_NATIVE_ROW_BATCH_MAGIC_1 'R'
#define HEY_NATIVE_ROW_BATCH_MAGIC_2 'B'
#define HEY_NATIVE_ROW_BATCH_MAGIC_3 '1'

/* Static ABI v2 wrapper bridge helpers (opaque pointers only; never exposes runtime internals). */
HEY_NATIVE_EXPORT void hey_native_v2_fail(const char *message);
HEY_NATIVE_EXPORT HeyNativeUtf8View hey_native_v2_utf8_view(const void *hey_str_ptr);
HEY_NATIVE_EXPORT HeyNativeUtf8View hey_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable);
HEY_NATIVE_EXPORT void *hey_native_v2_return_utf8(HeyNativeUtf8View view, int nullable);
HEY_NATIVE_EXPORT HeyNativeBytesView hey_native_v2_bytes_view(const void *bytes_ptr);
HEY_NATIVE_EXPORT HeyNativeBytesView hey_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable);
HEY_NATIVE_EXPORT void *hey_native_v2_return_bytes(HeyNativeBytesView view, int nullable);
HEY_NATIVE_EXPORT void *hey_native_v2_return_owned_bytes(HeyNativeOwnedBytes owned, int nullable);
HEY_NATIVE_EXPORT HeyNativeHandle hey_native_v2_boxed_handle(const void *boxed_ptr, int nullable);
HEY_NATIVE_EXPORT void *hey_native_v2_return_handle_nullable(HeyNativeHandle handle);
/* Typed native FFI handle runtime tagging (L-TYP-08): opaque boundary helpers. */
HEY_NATIVE_EXPORT uint64_t hey_native_v2_handle_type_id(const char *type_name);
HEY_NATIVE_EXPORT void *hey_native_v2_handle_new_typed_boxed(const char *type_name, HeyNativeHandle handle, HeyNativeHandleFinalizer fin, int nullable);
HEY_NATIVE_EXPORT HeyNativeHandle hey_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
HEY_NATIVE_EXPORT HeyNativeHandle hey_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
HEY_NATIVE_EXPORT const char *hey_native_v2_handle_type_name_boxed(const void *boxed_ptr);
HEY_NATIVE_EXPORT int hey_native_v2_handle_close_boxed(const void *boxed_ptr);

/* Public ABI v2 compatibility aliases for existing jyt_* native packages. */
#ifndef JYT_NATIVE_ABI_H
#define JYT_NATIVE_ABI_H
#endif
#define JYT_NATIVE_ABI_VERSION HEY_NATIVE_ABI_VERSION
#define JYT_NATIVE_FUNCTION_BLOCKING HEY_NATIVE_FUNCTION_BLOCKING
#define JYT_NATIVE_FUNCTION_THREAD_SAFE HEY_NATIVE_FUNCTION_THREAD_SAFE
#define JYT_NATIVE_RETURN_OWNED HEY_NATIVE_RETURN_OWNED
#define JYT_NATIVE_RETURN_NULLABLE HEY_NATIVE_RETURN_NULLABLE
#define JYT_NATIVE_FUNCTION_JYT_ABI HEY_NATIVE_FUNCTION_HEY_ABI
#ifndef JYT_NATIVE_EXPORT
#define JYT_NATIVE_EXPORT HEY_NATIVE_EXPORT
#endif
#ifndef JYT_NATIVE_HANDLE_FINALIZER_DEFINED
#define JYT_NATIVE_HANDLE_FINALIZER_DEFINED
#endif
typedef HeyNativeBool JytNativeBool;
typedef HeyNativeHandle JytNativeHandle;
typedef HeyNativeHandleFinalizer JytNativeHandleFinalizer;
typedef HeyNativeUtf8View JytNativeUtf8View;
typedef HeyNativeBytesView JytNativeBytesView;
typedef HeyNativeOwnedBytes JytNativeOwnedBytes;
typedef HeyNativeErrorV1 JytNativeErrorV1;
typedef HeyNativeValueTagV1 JytNativeValueTagV1;
typedef HeyNativeValueV1 JytNativeValueV1;
typedef HeyNativeInvokeV1 JytNativeInvokeV1;
typedef HeyNativeFunctionV1 JytNativeFunctionV1;
typedef HeyNativeExtensionV1 JytNativeExtensionV1;
typedef HeyNativeRowCellTagV1 JytNativeRowCellTagV1;
#define JYT_NATIVE_VALUE_NIL HEY_NATIVE_VALUE_NIL
#define JYT_NATIVE_VALUE_BOOL HEY_NATIVE_VALUE_BOOL
#define JYT_NATIVE_VALUE_I64 HEY_NATIVE_VALUE_I64
#define JYT_NATIVE_VALUE_U64 HEY_NATIVE_VALUE_U64
#define JYT_NATIVE_VALUE_F64 HEY_NATIVE_VALUE_F64
#define JYT_NATIVE_VALUE_UTF8 HEY_NATIVE_VALUE_UTF8
#define JYT_NATIVE_VALUE_BYTES HEY_NATIVE_VALUE_BYTES
#define JYT_NATIVE_VALUE_OWNED_BYTES HEY_NATIVE_VALUE_OWNED_BYTES
#define JYT_NATIVE_VALUE_HANDLE HEY_NATIVE_VALUE_HANDLE
#define JYT_NATIVE_VALUE_JYT HEY_NATIVE_VALUE_HEY
#define JYT_NATIVE_ROW_CELL_NULL HEY_NATIVE_ROW_CELL_NULL
#define JYT_NATIVE_ROW_CELL_BOOL HEY_NATIVE_ROW_CELL_BOOL
#define JYT_NATIVE_ROW_CELL_I64 HEY_NATIVE_ROW_CELL_I64
#define JYT_NATIVE_ROW_CELL_F64 HEY_NATIVE_ROW_CELL_F64
#define JYT_NATIVE_ROW_CELL_TEXT HEY_NATIVE_ROW_CELL_TEXT
#define JYT_NATIVE_ROW_CELL_BYTES HEY_NATIVE_ROW_CELL_BYTES
#define JYT_NATIVE_ROW_BATCH_MAGIC_0 HEY_NATIVE_ROW_BATCH_MAGIC_0
#define JYT_NATIVE_ROW_BATCH_MAGIC_1 HEY_NATIVE_ROW_BATCH_MAGIC_1
#define JYT_NATIVE_ROW_BATCH_MAGIC_2 HEY_NATIVE_ROW_BATCH_MAGIC_2
#define JYT_NATIVE_ROW_BATCH_MAGIC_3 HEY_NATIVE_ROW_BATCH_MAGIC_3

HEY_NATIVE_EXPORT void jyt_native_v2_fail(const char *message);
HEY_NATIVE_EXPORT HeyNativeUtf8View jyt_native_v2_utf8_view(const void *hey_str_ptr);
HEY_NATIVE_EXPORT HeyNativeUtf8View jyt_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable);
HEY_NATIVE_EXPORT void *jyt_native_v2_return_utf8(HeyNativeUtf8View view, int nullable);
HEY_NATIVE_EXPORT HeyNativeBytesView jyt_native_v2_bytes_view(const void *bytes_ptr);
HEY_NATIVE_EXPORT HeyNativeBytesView jyt_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable);
HEY_NATIVE_EXPORT void *jyt_native_v2_return_bytes(HeyNativeBytesView view, int nullable);
HEY_NATIVE_EXPORT void *jyt_native_v2_return_owned_bytes(HeyNativeOwnedBytes owned, int nullable);
HEY_NATIVE_EXPORT HeyNativeHandle jyt_native_v2_boxed_handle(const void *boxed_ptr, int nullable);
HEY_NATIVE_EXPORT void *jyt_native_v2_return_handle_nullable(HeyNativeHandle handle);
HEY_NATIVE_EXPORT uint64_t jyt_native_v2_handle_type_id(const char *type_name);
HEY_NATIVE_EXPORT void *jyt_native_v2_handle_new_typed_boxed(const char *type_name, HeyNativeHandle handle, HeyNativeHandleFinalizer fin, int nullable);
HEY_NATIVE_EXPORT HeyNativeHandle jyt_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
HEY_NATIVE_EXPORT HeyNativeHandle jyt_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
HEY_NATIVE_EXPORT const char *jyt_native_v2_handle_type_name_boxed(const void *boxed_ptr);
HEY_NATIVE_EXPORT int jyt_native_v2_handle_close_boxed(const void *boxed_ptr);

#ifdef __cplusplus
}
#endif

#endif
