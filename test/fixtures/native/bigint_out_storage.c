/* Actual public logical-out contract: fresh storage is not a pre-existing box. */
#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "This cohort requires the configured host OpenSSL headers"
#endif
static int failures;
static void success(const char *text,int base,int decimal,int large) {
  HeyValue out; memset(&out,0xa5,sizeof(out));
  int ok=decimal?hey_bigint_parse_decimal(text,strlen(text),&out):hey_bigint_parse_radix(text,strlen(text),base,&out);
  int good=ok&&hey_int_is_canonical(out)&&(large?out.kind==HEY_BIGINT:out.kind==HEY_INT);
  if(!ok){failures++;return;}
  HeyValue alias=hey_value_clone(out);
  good &= !large||atomic_load(&out.as.bigint_value->refs)==2;
  hey_value_release(out);
  good &= hey_int_is_canonical(alias)&&(!large||atomic_load(&alias.as.bigint_value->refs)==1);
  hey_value_release(alias);failures+=!good;
}
static void failure(const char *text,int base,int decimal) {
  HeyValue out;memset(&out,0xa5,sizeof(out));unsigned char before[sizeof(out)];memcpy(before,&out,sizeof(out));
  int ok=decimal?hey_bigint_parse_decimal(text,strlen(text),&out):hey_bigint_parse_radix(text,strlen(text),base,&out);
  failures+=ok||memcmp(before,&out,sizeof(out))!=0;
}
int main(void) {
  hey_runtime_init();
  success("42",10,1,0);success("-184467440737095516160000",10,1,1);
  success("ffffffffffffffffffffffff",16,0,1);success("17",8,0,0);
  failure("",10,1);failure("12x",10,1);failure("+",10,0);failure("12",1,0);
  hey_runtime_shutdown();printf("public-bigint-out=%s cases=8\n",failures?"FAIL":"PASS");return failures?1:0;
}
