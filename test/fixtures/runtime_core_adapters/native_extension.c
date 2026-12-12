/* A minimal native extension for the runtime core adapter fixture: one
 * nonblocking function and one declared blocking function. */
#include "jyt_native_abi.h"

static const uint32_t two_i64[] = {HEY_NATIVE_VALUE_I64, HEY_NATIVE_VALUE_I64};
static const HeyNativeFunctionV1 functions[] = {
  {"add", "core_adapter_add", "(i64,i64)->i64", HEY_NATIVE_FUNCTION_THREAD_SAFE, two_i64, 2, HEY_NATIVE_VALUE_I64},
  {"wait_add", "core_adapter_wait_add", "(i64,i64)->i64", HEY_NATIVE_FUNCTION_THREAD_SAFE | HEY_NATIVE_FUNCTION_BLOCKING, two_i64, 2, HEY_NATIVE_VALUE_I64},
};

static int invoke(size_t function_index, const HeyNativeValueV1 *arguments, size_t argument_count,
                  HeyNativeValueV1 *result, HeyNativeErrorV1 *error) {
  (void)error;
  if (function_index > 1 || argument_count != 2) return 0;
  result->tag = HEY_NATIVE_VALUE_I64;
  result->flags = 0;
  result->as.i64 = arguments[0].as.i64 + arguments[1].as.i64 + (function_index == 1 ? 100 : 0);
  return 1; /* nonzero: success */
}

HEY_NATIVE_EXPORT const HeyNativeExtensionV1 hey_core_adapter_extension = {
  HEY_NATIVE_ABI_VERSION, "core_adapter_fixture", "1.0.0", "test", "", functions, 2, invoke, 0,
};
