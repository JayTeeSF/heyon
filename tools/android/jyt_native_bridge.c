#include <jni.h>
#include <stddef.h>
#include <stdint.h>

/* The Hey functions are called through the boxed export ABI under the symbols the build published in its
 * exports file (ledger L-CLI-24): every argument is a JytValue the caller makes, keeps and releases, and every
 * result is a new JytValue the caller owns. A String crosses as its bytes and stored byte length, never as a
 * NUL-terminated C string. The build substitutes the two symbols from that file. */
typedef struct JytValue JytValue;
extern void jyt_runtime_init(void);
extern JytValue *jyt_llvm_int_value(int64_t value);
extern long jyt_llvm_value_to_i64(JytValue *value);
extern const char *jyt_host_string_view(JytValue *value, size_t *length);
extern void jyt_llvm_release_value_ptr(JytValue *value);
extern JytValue *JYT_MANIFEST_SYMBOL(void);
extern JytValue *JYT_ACTION_SYMBOL(JytValue *action_id);

static jstring jyt_native_manifest(JNIEnv *env, jclass type) {
  (void)type;
  JytValue *result = JYT_MANIFEST_SYMBOL();
  size_t length = 0;
  const char *bytes = jyt_host_string_view(result, &length);
  /* Java Strings are UTF-16: decode the counted UTF-8 bytes through a byte array, never NewStringUTF (which
   * stops at NUL and reads modified UTF-8). */
  jbyteArray utf8 = (*env)->NewByteArray(env, (jsize)length);
  if (utf8 && length) (*env)->SetByteArrayRegion(env, utf8, 0, (jsize)length, (const jbyte *)bytes);
  jyt_llvm_release_value_ptr(result);
  if (!utf8) return NULL;
  jclass string_class = (*env)->FindClass(env, "java/lang/String");
  jmethodID init = (*env)->GetMethodID(env, string_class, "<init>", "([BLjava/lang/String;)V");
  jstring charset = (*env)->NewStringUTF(env, "UTF-8");
  jstring text = (jstring)(*env)->NewObject(env, string_class, init, utf8, charset);
  (*env)->DeleteLocalRef(env, charset);
  (*env)->DeleteLocalRef(env, utf8);
  (*env)->DeleteLocalRef(env, string_class);
  return text;
}

static jlong jyt_native_action(JNIEnv *env, jclass type, jlong action_id) {
  (void)env;
  (void)type;
  JytValue *argument = jyt_llvm_int_value((int64_t)action_id);
  JytValue *result = JYT_ACTION_SYMBOL(argument);
  jlong code = (jlong)jyt_llvm_value_to_i64(result);
  jyt_llvm_release_value_ptr(result);
  jyt_llvm_release_value_ptr(argument);
  return code;
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
  (void)reserved;
  JNIEnv *env = NULL;
  jyt_runtime_init();
  if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
  jclass activity = (*env)->FindClass(env, "JYT_JAVA_CLASS_PATH");
  if (!activity) return JNI_ERR;
  JNINativeMethod methods[] = {
    {"nativeManifest", "()Ljava/lang/String;", (void *)jyt_native_manifest},
    {"nativeAction", "(J)J", (void *)jyt_native_action}
  };
  if ((*env)->RegisterNatives(env, activity, methods, 2) != JNI_OK) return JNI_ERR;
  return JNI_VERSION_1_6;
}
