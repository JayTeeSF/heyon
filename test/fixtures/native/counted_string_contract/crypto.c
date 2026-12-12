#include "jyt_runtime.h"
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/core_names.h>
#include <openssl/params.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
static JytValue password(const char *bytes,size_t length) {return jyt_string_from_range(bytes,length);}
static JytValue salt(void) {return jyt_bytes_from_parts((const unsigned char*)"0123456789abcdef",16);}
static int check_hash(void) {
 const char *inputs[]={"a\0b","a\0c","a",""}; size_t lengths[]={3,3,1,0};
 for(int i=0;i<4;i++) {
  unsigned char hash[32];unsigned int n=0;char expected[65];
  if(!EVP_Digest(inputs[i],lengths[i],hash,&n,EVP_sha256(),NULL) || n!=32) return 12;
  for(int j=0;j<32;j++) snprintf(expected+j*2,3,"%02x",hash[j]);
  JytValue actual=jyt_crypto_sha256_text_builtin(password(inputs[i],lengths[i]));
  if(actual.kind!=JYT_STRING || actual.as.str.length!=64 || memcmp(actual.as.str.data,expected,64)) {fprintf(stderr,"sha256 counted vector %d mismatch\n",i);return 17;}
  jyt_value_release(actual);
 }
 return 0;
}
static int derive(const char *mode,const char *password,size_t size,unsigned char output[32]) {
 if(!strcmp(mode,"scrypt")) return EVP_PBE_scrypt(password,size,(const unsigned char*)"0123456789abcdef",16,32768,8,1,64ULL*1024*1024,output,32)==1;
 if(!strcmp(mode,"pbkdf2")) return PKCS5_PBKDF2_HMAC(password,(int)size,(const unsigned char*)"0123456789abcdef",16,600000,EVP_sha256(),32,output)==1;
#if OPENSSL_VERSION_NUMBER >= 0x30200000L
 uint32_t iterations=2,lanes=1,memcost=19456;
 OSSL_PARAM params[]={OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER,&iterations),OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES,&lanes),OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST,&memcost),OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT,(void*)"0123456789abcdef",16),OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD,(void*)password,size),OSSL_PARAM_construct_end()};
 EVP_KDF *kdf=EVP_KDF_fetch(NULL,"ARGON2ID",NULL);EVP_KDF_CTX *ctx=kdf ? EVP_KDF_CTX_new(kdf):NULL;
 int ok=ctx&&EVP_KDF_derive(ctx,output,32,params)==1;EVP_KDF_CTX_free(ctx);EVP_KDF_free(kdf);return ok;
#else
 return 0;
#endif
}
static JytValue actual_kdf(const char *mode,JytValue p,JytValue s) {
 if(!strcmp(mode,"scrypt"))return jyt_crypto_scrypt_builtin(p,s);
 if(!strcmp(mode,"pbkdf2"))return jyt_crypto_pbkdf2_builtin(p,s);
 return jyt_crypto_argon2id_builtin(p,s);
}
static int check_kdf(const char *mode) {
 const char *inputs[]={"a\0b","a\0c","a"};size_t lengths[]={3,3,1};
 for(int i=0;i<3;i++) {
  unsigned char expected[32];if(!derive(mode,inputs[i],lengths[i],expected))return 13;
  JytValue result=actual_kdf(mode,password(inputs[i],lengths[i]),salt());
  JytValue ok=jyt_json_get(jyt_value_clone(result),jyt_string("ok"));
  JytValue value=jyt_json_get(jyt_value_clone(result),jyt_string("value"));
  if(ok.kind!=JYT_BOOL || !ok.as.bool_value || value.kind!=JYT_BYTES || value.as.bytes_value.length!=32 || memcmp(value.as.bytes_value.data,expected,32)) {fprintf(stderr,"%s counted vector %d mismatch\n",mode,i);return 18;}
  jyt_value_release(ok);jyt_value_release(value);jyt_value_release(result);
 }
 JytValue invalid=actual_kdf(mode,jyt_int(5),salt());
 JytValue code=jyt_json_get(jyt_value_clone(invalid),jyt_string("code"));
 if(code.kind!=JYT_STRING || strcmp(code.as.str.data,"crypto_kdf_invalid"))return 19;
 jyt_value_release(code);jyt_value_release(invalid);
 return 0;
}
#include "boxed_tests.inc"
int main(int argc,char **argv) {
#if OPENSSL_VERSION_NUMBER < 0x30200000L
 if(argc==2&&!strcmp(argv[1],"argon2id")) {
  jyt_runtime_init();JytValue pass=password("a\0b",3),s=salt();
  JytValue result=jyt_crypto_argon2id_builtin(jyt_value_clone(pass),jyt_value_clone(s));
  JytValue code=jyt_json_get(jyt_value_clone(result),jyt_string("code"));
  int ok=code.kind==JYT_STRING&&!strcmp(code.as.string_value,"crypto_kdf_unavailable");
  jyt_value_release(code);jyt_value_release(result);
  JytValue *boxed=jyt_llvm_crypto_argon2id_boxed_value(&pass,&s);
  code=jyt_json_get(jyt_value_clone(*boxed),jyt_string("code"));
  ok=ok&&code.kind==JYT_STRING&&!strcmp(code.as.string_value,"crypto_kdf_unavailable");
  jyt_value_release(code);jyt_llvm_release_value_ptr(boxed);jyt_value_release(pass);jyt_value_release(s);jyt_runtime_shutdown();
  if(ok)puts("crypto-counted=argon2id unavailable-platform-contract PASS");return ok?0:32;
 }
#endif
 if(argc!=2)return 2;jyt_runtime_init();int status=!strcmp(argv[1],"sha256")?check_hash():check_kdf(argv[1]);
#ifdef TEST_BOXED_WRAPPERS
 if(!status)status=check_boxed(argv[1]);
#endif
jyt_runtime_shutdown();if(!status)printf("crypto-counted=%s PASS\n",argv[1]);return status;
}
