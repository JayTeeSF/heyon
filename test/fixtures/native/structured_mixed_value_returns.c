#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "mixed_return_symbols.h"
extern HeyValue *CALL_STRING(int64_t,HeyStr);
extern HeyValue *CALL_BOOL(int64_t,HeyStr);
extern HeyValue *CALL_INT(int64_t,HeyStr);
extern HeyValue *CALL_ONCE(int64_t,HeyStr);
static int failed;
static void expect(int ok,const char *why){if(!ok){fprintf(stderr,"mixed return: %s\n",why);failed=1;}}
static void text(HeyValue *box,const char *bytes,size_t n){expect(box&&box->kind==HEY_STRING&&hey_string_value_length(box)==n&&!memcmp(hey_string_value_data(box),bytes,n),"boxed return lost bytes/owner");hey_llvm_release_value_ptr(box);}
int main(void){
 hey_runtime_init();const size_t lengths[]={0,1,12,13,97};char original[97];for(size_t i=0;i<sizeof original;i++)original[i]=(char)('a'+i%20);original[0]=0;original[8]=0;
 for(size_t i=0;i<sizeof lengths/sizeof *lengths;i++){
  size_t n=lengths[i];HeyStr input=hey_str_from_bytes(original,n);HeyValue *a=CALL_STRING(0,input),*b=CALL_BOOL(0,input),*c=CALL_INT(0,input);hey_str_release(&input);text(a,original,n);text(b,original,n);text(c,original,n);
  char mutable_bytes[97];memcpy(mutable_bytes,original,n);HeyStr borrowed=hey_str_borrow_bytes(mutable_bytes,n);HeyValue *escaped=CALL_STRING(0,borrowed);memset(mutable_bytes,'X',n);text(escaped,original,n);
 }
 HeyStr owned=hey_str_from_bytes(original,sizeof original);HeyValue *boolean=CALL_BOOL(1,owned),*integer=CALL_INT(1,owned);expect(boolean&&boolean->kind==HEY_BOOL&&boolean->as.bool_value==1,"Bool Value return changed");expect(integer&&integer->kind==HEY_INT&&integer->as.int_value==7,"Int Value return changed");hey_llvm_release_value_ptr(boolean);hey_llvm_release_value_ptr(integer);
 HeyValue *doubled=CALL_STRING(1,owned);expect(doubled&&doubled->kind==HEY_STRING&&hey_string_value_length(doubled)==2*sizeof original&&!memcmp(hey_string_value_data(doubled),original,sizeof original)&&!memcmp(hey_string_value_data(doubled)+sizeof original,original,sizeof original),"already boxed return changed");hey_llvm_release_value_ptr(doubled);
 HeyValue *once=CALL_ONCE(0,owned);hey_str_release(&owned);text(once,original,sizeof original);
 hey_runtime_shutdown();puts(failed?"mixed Value returns FAIL":"mixed Value returns PASS");return failed?91:0;
}
