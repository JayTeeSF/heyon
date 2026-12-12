#include "../../../runtime/jyt_runtime_bundle.c"
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "mixed_return_symbols.h"
extern JytValue *CALL_STRING(int64_t,JytStr);
extern JytValue *CALL_BOOL(int64_t,JytStr);
extern JytValue *CALL_INT(int64_t,JytStr);
extern JytValue *CALL_ONCE(int64_t,JytStr);
static int failed;
static void expect(int ok,const char *why){if(!ok){fprintf(stderr,"mixed return: %s\n",why);failed=1;}}
static void text(JytValue *box,const char *bytes,size_t n){expect(box&&box->kind==JYT_STRING&&jyt_string_value_length(box)==n&&!memcmp(jyt_string_value_data(box),bytes,n),"boxed return lost bytes/owner");jyt_llvm_release_value_ptr(box);}
int main(void){
 jyt_runtime_init();const size_t lengths[]={0,1,12,13,97};char original[97];for(size_t i=0;i<sizeof original;i++)original[i]=(char)('a'+i%20);original[0]=0;original[8]=0;
 for(size_t i=0;i<sizeof lengths/sizeof *lengths;i++){
  size_t n=lengths[i];JytStr input=jyt_str_from_bytes(original,n);JytValue *a=CALL_STRING(0,input),*b=CALL_BOOL(0,input),*c=CALL_INT(0,input);jyt_str_release(&input);text(a,original,n);text(b,original,n);text(c,original,n);
  char mutable_bytes[97];memcpy(mutable_bytes,original,n);JytStr borrowed=jyt_str_borrow_bytes(mutable_bytes,n);JytValue *escaped=CALL_STRING(0,borrowed);memset(mutable_bytes,'X',n);text(escaped,original,n);
 }
 JytStr owned=jyt_str_from_bytes(original,sizeof original);JytValue *boolean=CALL_BOOL(1,owned),*integer=CALL_INT(1,owned);expect(boolean&&boolean->kind==JYT_BOOL&&boolean->as.bool_value==1,"Bool Value return changed");expect(integer&&integer->kind==JYT_INT&&integer->as.int_value==7,"Int Value return changed");jyt_llvm_release_value_ptr(boolean);jyt_llvm_release_value_ptr(integer);
 JytValue *doubled=CALL_STRING(1,owned);expect(doubled&&doubled->kind==JYT_STRING&&jyt_string_value_length(doubled)==2*sizeof original&&!memcmp(jyt_string_value_data(doubled),original,sizeof original)&&!memcmp(jyt_string_value_data(doubled)+sizeof original,original,sizeof original),"already boxed return changed");jyt_llvm_release_value_ptr(doubled);
 JytValue *once=CALL_ONCE(0,owned);jyt_str_release(&owned);text(once,original,sizeof original);
 jyt_runtime_shutdown();puts(failed?"mixed Value returns FAIL":"mixed Value returns PASS");return failed?91:0;
}
