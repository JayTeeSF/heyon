// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_NATIVE_ABI_H
#define JYT_NATIVE_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JYT_NATIVE_ABI_VERSION 2u
#define JYT_NATIVE_FUNCTION_BLOCKING 0x00000001u
#define JYT_NATIVE_FUNCTION_THREAD_SAFE 0x00000002u
#define JYT_NATIVE_RETURN_OWNED 0x00000004u
#define JYT_NATIVE_RETURN_NULLABLE 0x00000008u
/* A function the Jayotee compiler emitted into a Jayotee-compiled library (a compiled REPL entry). Only such a
 * function may use JYT_NATIVE_VALUE_JYT, and a library with one is resident: it is never closed. The
 * generator (jayotee native) never writes this flag, so package C cannot see a Jayotee value. */
#define JYT_NATIVE_FUNCTION_JYT_ABI 0x00000010u

#ifndef JYT_NATIVE_EXPORT
#if defined(_WIN32)
#define JYT_NATIVE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define JYT_NATIVE_EXPORT __attribute__((visibility("default")))
#else
#define JYT_NATIVE_EXPORT
#endif
#endif

typedef uint8_t JytNativeBool;
typedef uintptr_t JytNativeHandle;
#ifndef JYT_NATIVE_HANDLE_FINALIZER_DEFINED
#define JYT_NATIVE_HANDLE_FINALIZER_DEFINED
typedef void (*JytNativeHandleFinalizer)(void *ptr);
#endif

typedef struct JytNativeUtf8View {
  const char *data;
  size_t length;
} JytNativeUtf8View;

typedef struct JytNativeBytesView {
  const uint8_t *data;
  size_t length;
} JytNativeBytesView;

typedef struct JytNativeOwnedBytes {
  uint8_t *data;
  size_t length;
  void (*release)(void *context, uint8_t *data, size_t length);
  void *context;
} JytNativeOwnedBytes;

typedef struct JytNativeErrorV1 {
  int32_t code;
  const char *message;
  size_t message_length;
} JytNativeErrorV1;

typedef enum JytNativeValueTagV1 {
  JYT_NATIVE_VALUE_NIL = 0,
  JYT_NATIVE_VALUE_BOOL = 1,
  JYT_NATIVE_VALUE_I64 = 2,
  JYT_NATIVE_VALUE_U64 = 3,
  JYT_NATIVE_VALUE_F64 = 4,
  JYT_NATIVE_VALUE_UTF8 = 5,
  JYT_NATIVE_VALUE_BYTES = 6,
  JYT_NATIVE_VALUE_OWNED_BYTES = 7,
  JYT_NATIVE_VALUE_HANDLE = 8,
  /* A Jayotee value, legal only on a JYT_NATIVE_FUNCTION_JYT_ABI function. `as.jyt` is the runtime's own value cell,
   * opaque here. As an argument it is borrowed for the call; as a result the callee stores a cell it owns and
   * the caller takes it unchanged. */
  JYT_NATIVE_VALUE_JYT = 9
} JytNativeValueTagV1;

typedef struct JytNativeValueV1 {
  uint32_t tag;
  uint32_t flags;
  union {
    JytNativeBool boolean;
    int64_t i64;
    uint64_t u64;
    double f64;
    JytNativeUtf8View utf8;
    JytNativeBytesView bytes;
    JytNativeOwnedBytes owned_bytes;
    JytNativeHandle handle;
    void *jyt;
  } as;
} JytNativeValueV1;

typedef int (*JytNativeInvokeV1)(
  size_t function_index,
  const JytNativeValueV1 *arguments,
  size_t argument_count,
  JytNativeValueV1 *result,
  JytNativeErrorV1 *error
);

typedef struct JytNativeFunctionV1 {
  const char *name;
  const char *symbol;
  const char *signature;
  uint32_t flags;
  const uint32_t *argument_tags;
  size_t argument_count;
  uint32_t return_tag;
} JytNativeFunctionV1;

typedef struct JytNativeExtensionV1 {
  uint32_t abi_version;
  const char *package_name;
  const char *package_version;
  const char *target;
  const char *manifest_sha256;
  const JytNativeFunctionV1 *functions;
  size_t function_count;
  JytNativeInvokeV1 invoke;
  void (*shutdown)(void);
} JytNativeExtensionV1;

typedef enum JytNativeRowCellTagV1 {
  JYT_NATIVE_ROW_CELL_NULL = 0,
  JYT_NATIVE_ROW_CELL_BOOL = 1,
  JYT_NATIVE_ROW_CELL_I64 = 2,
  JYT_NATIVE_ROW_CELL_F64 = 3,
  JYT_NATIVE_ROW_CELL_TEXT = 4,
  JYT_NATIVE_ROW_CELL_BYTES = 5
} JytNativeRowCellTagV1;

#define JYT_NATIVE_ROW_BATCH_MAGIC_0 'H'
#define JYT_NATIVE_ROW_BATCH_MAGIC_1 'R'
#define JYT_NATIVE_ROW_BATCH_MAGIC_2 'B'
#define JYT_NATIVE_ROW_BATCH_MAGIC_3 '1'

/* Static ABI v2 wrapper bridge helpers (opaque pointers only; never exposes runtime internals). */
JYT_NATIVE_EXPORT void jyt_native_v2_fail(const char *message);
JYT_NATIVE_EXPORT JytNativeUtf8View jyt_native_v2_utf8_view(const void *jyt_str_ptr);
JYT_NATIVE_EXPORT JytNativeUtf8View jyt_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable);
JYT_NATIVE_EXPORT void *jyt_native_v2_return_utf8(JytNativeUtf8View view, int nullable);
JYT_NATIVE_EXPORT JytNativeBytesView jyt_native_v2_bytes_view(const void *bytes_ptr);
JYT_NATIVE_EXPORT JytNativeBytesView jyt_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable);
JYT_NATIVE_EXPORT void *jyt_native_v2_return_bytes(JytNativeBytesView view, int nullable);
JYT_NATIVE_EXPORT void *jyt_native_v2_return_owned_bytes(JytNativeOwnedBytes owned, int nullable);
JYT_NATIVE_EXPORT JytNativeHandle jyt_native_v2_boxed_handle(const void *boxed_ptr, int nullable);
JYT_NATIVE_EXPORT void *jyt_native_v2_return_handle_nullable(JytNativeHandle handle);
/* Typed native FFI handle runtime tagging (L-TYP-08): opaque boundary helpers. */
JYT_NATIVE_EXPORT uint64_t jyt_native_v2_handle_type_id(const char *type_name);
JYT_NATIVE_EXPORT void *jyt_native_v2_handle_new_typed_boxed(const char *type_name, JytNativeHandle handle, JytNativeHandleFinalizer fin, int nullable);
JYT_NATIVE_EXPORT JytNativeHandle jyt_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
JYT_NATIVE_EXPORT JytNativeHandle jyt_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
JYT_NATIVE_EXPORT const char *jyt_native_v2_handle_type_name_boxed(const void *boxed_ptr);
JYT_NATIVE_EXPORT int jyt_native_v2_handle_close_boxed(const void *boxed_ptr);

/* Public ABI v2 compatibility aliases for existing jyt_* native packages. */
#ifndef HEY_NATIVE_ABI_H
#define HEY_NATIVE_ABI_H
#endif
#define HEY_NATIVE_ABI_VERSION JYT_NATIVE_ABI_VERSION
#define HEY_NATIVE_FUNCTION_BLOCKING JYT_NATIVE_FUNCTION_BLOCKING
#define HEY_NATIVE_FUNCTION_THREAD_SAFE JYT_NATIVE_FUNCTION_THREAD_SAFE
#define HEY_NATIVE_RETURN_OWNED JYT_NATIVE_RETURN_OWNED
#define HEY_NATIVE_RETURN_NULLABLE JYT_NATIVE_RETURN_NULLABLE
#define HEY_NATIVE_FUNCTION_HEY_ABI JYT_NATIVE_FUNCTION_JYT_ABI
#ifndef HEY_NATIVE_EXPORT
#define HEY_NATIVE_EXPORT JYT_NATIVE_EXPORT
#endif
#ifndef HEY_NATIVE_HANDLE_FINALIZER_DEFINED
#define HEY_NATIVE_HANDLE_FINALIZER_DEFINED
#endif
typedef JytNativeBool HeyNativeBool;
typedef JytNativeHandle HeyNativeHandle;
typedef JytNativeHandleFinalizer HeyNativeHandleFinalizer;
typedef JytNativeUtf8View HeyNativeUtf8View;
typedef JytNativeBytesView HeyNativeBytesView;
typedef JytNativeOwnedBytes HeyNativeOwnedBytes;
typedef JytNativeErrorV1 HeyNativeErrorV1;
typedef JytNativeValueTagV1 HeyNativeValueTagV1;
typedef JytNativeValueV1 HeyNativeValueV1;
typedef JytNativeInvokeV1 HeyNativeInvokeV1;
typedef JytNativeFunctionV1 HeyNativeFunctionV1;
typedef JytNativeExtensionV1 HeyNativeExtensionV1;
typedef JytNativeRowCellTagV1 HeyNativeRowCellTagV1;
#define HEY_NATIVE_VALUE_NIL JYT_NATIVE_VALUE_NIL
#define HEY_NATIVE_VALUE_BOOL JYT_NATIVE_VALUE_BOOL
#define HEY_NATIVE_VALUE_I64 JYT_NATIVE_VALUE_I64
#define HEY_NATIVE_VALUE_U64 JYT_NATIVE_VALUE_U64
#define HEY_NATIVE_VALUE_F64 JYT_NATIVE_VALUE_F64
#define HEY_NATIVE_VALUE_UTF8 JYT_NATIVE_VALUE_UTF8
#define HEY_NATIVE_VALUE_BYTES JYT_NATIVE_VALUE_BYTES
#define HEY_NATIVE_VALUE_OWNED_BYTES JYT_NATIVE_VALUE_OWNED_BYTES
#define HEY_NATIVE_VALUE_HANDLE JYT_NATIVE_VALUE_HANDLE
#define HEY_NATIVE_VALUE_HEY JYT_NATIVE_VALUE_JYT
#define HEY_NATIVE_ROW_CELL_NULL JYT_NATIVE_ROW_CELL_NULL
#define HEY_NATIVE_ROW_CELL_BOOL JYT_NATIVE_ROW_CELL_BOOL
#define HEY_NATIVE_ROW_CELL_I64 JYT_NATIVE_ROW_CELL_I64
#define HEY_NATIVE_ROW_CELL_F64 JYT_NATIVE_ROW_CELL_F64
#define HEY_NATIVE_ROW_CELL_TEXT JYT_NATIVE_ROW_CELL_TEXT
#define HEY_NATIVE_ROW_CELL_BYTES JYT_NATIVE_ROW_CELL_BYTES
#define HEY_NATIVE_ROW_BATCH_MAGIC_0 JYT_NATIVE_ROW_BATCH_MAGIC_0
#define HEY_NATIVE_ROW_BATCH_MAGIC_1 JYT_NATIVE_ROW_BATCH_MAGIC_1
#define HEY_NATIVE_ROW_BATCH_MAGIC_2 JYT_NATIVE_ROW_BATCH_MAGIC_2
#define HEY_NATIVE_ROW_BATCH_MAGIC_3 JYT_NATIVE_ROW_BATCH_MAGIC_3

JYT_NATIVE_EXPORT void hey_native_v2_fail(const char *message);
JYT_NATIVE_EXPORT JytNativeUtf8View hey_native_v2_utf8_view(const void *jyt_str_ptr);
JYT_NATIVE_EXPORT JytNativeUtf8View hey_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable);
JYT_NATIVE_EXPORT void *hey_native_v2_return_utf8(JytNativeUtf8View view, int nullable);
JYT_NATIVE_EXPORT JytNativeBytesView hey_native_v2_bytes_view(const void *bytes_ptr);
JYT_NATIVE_EXPORT JytNativeBytesView hey_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable);
JYT_NATIVE_EXPORT void *hey_native_v2_return_bytes(JytNativeBytesView view, int nullable);
JYT_NATIVE_EXPORT void *hey_native_v2_return_owned_bytes(JytNativeOwnedBytes owned, int nullable);
JYT_NATIVE_EXPORT JytNativeHandle hey_native_v2_boxed_handle(const void *boxed_ptr, int nullable);
JYT_NATIVE_EXPORT void *hey_native_v2_return_handle_nullable(JytNativeHandle handle);
JYT_NATIVE_EXPORT uint64_t hey_native_v2_handle_type_id(const char *type_name);
JYT_NATIVE_EXPORT void *hey_native_v2_handle_new_typed_boxed(const char *type_name, JytNativeHandle handle, JytNativeHandleFinalizer fin, int nullable);
JYT_NATIVE_EXPORT JytNativeHandle hey_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
JYT_NATIVE_EXPORT JytNativeHandle hey_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable);
JYT_NATIVE_EXPORT const char *hey_native_v2_handle_type_name_boxed(const void *boxed_ptr);
JYT_NATIVE_EXPORT int hey_native_v2_handle_close_boxed(const void *boxed_ptr);

#ifdef __cplusplus
}
#endif

#endif
