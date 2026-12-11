#include "hey_runtime.h"
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/core_names.h>
#include <openssl/params.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
static HeyValue password(const char *bytes,size_t length) {return hey_string_from_range(bytes,length);}
static HeyValue salt(void) {return hey_bytes_from_parts((const unsigned char*)"0123456789abcdef",16);}
static int check_hash(void) {
 const char *inputs[]={"a\0b","a\0c","a",""}; size_t lengths[]={3,3,1,0};
 for(int i=0;i<4;i++) {
  unsigned char hash[32];unsigned int n=0;char expected[65];
  if(!EVP_Digest(inputs[i],lengths[i],hash,&n,EVP_sha256(),NULL) || n!=32) return 12;
  for(int j=0;j<32;j++) snprintf(expected+j*2,3,"%02x",hash[j]);
  HeyValue actual=hey_crypto_sha256_text_builtin(password(inputs[i],lengths[i]));
  if(actual.kind!=HEY_STRING || actual.as.str.length!=64 || memcmp(actual.as.str.data,expected,64)) {fprintf(stderr,"sha256 counted vector %d mismatch\n",i);return 17;}
  hey_value_release(actual);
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
static HeyValue actual_kdf(const char *mode,HeyValue p,HeyValue s) {
 if(!strcmp(mode,"scrypt"))return hey_crypto_scrypt_builtin(p,s);
 if(!strcmp(mode,"pbkdf2"))return hey_crypto_pbkdf2_builtin(p,s);
 return hey_crypto_argon2id_builtin(p,s);
}
static int check_kdf(const char *mode) {
 const char *inputs[]={"a\0b","a\0c","a"};size_t lengths[]={3,3,1};
 for(int i=0;i<3;i++) {
  unsigned char expected[32];if(!derive(mode,inputs[i],lengths[i],expected))return 13;
  HeyValue result=actual_kdf(mode,password(inputs[i],lengths[i]),salt());
  HeyValue ok=hey_json_get(hey_value_clone(result),hey_string("ok"));
  HeyValue value=hey_json_get(hey_value_clone(result),hey_string("value"));
  if(ok.kind!=HEY_BOOL || !ok.as.bool_value || value.kind!=HEY_BYTES || value.as.bytes_value.length!=32 || memcmp(value.as.bytes_value.data,expected,32)) {fprintf(stderr,"%s counted vector %d mismatch\n",mode,i);return 18;}
  hey_value_release(ok);hey_value_release(value);hey_value_release(result);
 }
 HeyValue invalid=actual_kdf(mode,hey_int(5),salt());
 HeyValue code=hey_json_get(hey_value_clone(invalid),hey_string("code"));
 if(code.kind!=HEY_STRING || strcmp(code.as.str.data,"crypto_kdf_invalid"))return 19;
 hey_value_release(code);hey_value_release(invalid);
 return 0;
}
#include "boxed_tests.inc"
int main(int argc,char **argv) {
#if OPENSSL_VERSION_NUMBER < 0x30200000L
 if(argc==2&&!strcmp(argv[1],"argon2id")) {
  hey_runtime_init();HeyValue pass=password("a\0b",3),s=salt();
  HeyValue result=hey_crypto_argon2id_builtin(hey_value_clone(pass),hey_value_clone(s));
  HeyValue code=hey_json_get(hey_value_clone(result),hey_string("code"));
  int ok=code.kind==HEY_STRING&&!strcmp(code.as.string_value,"crypto_kdf_unavailable");
  hey_value_release(code);hey_value_release(result);
  HeyValue *boxed=hey_llvm_crypto_argon2id_boxed_value(&pass,&s);
  code=hey_json_get(hey_value_clone(*boxed),hey_string("code"));
  ok=ok&&code.kind==HEY_STRING&&!strcmp(code.as.string_value,"crypto_kdf_unavailable");
  hey_value_release(code);hey_llvm_release_value_ptr(boxed);hey_value_release(pass);hey_value_release(s);hey_runtime_shutdown();
  if(ok)puts("crypto-counted=argon2id unavailable-platform-contract PASS");return ok?0:32;
 }
#endif
 if(argc!=2)return 2;hey_runtime_init();int status=!strcmp(argv[1],"sha256")?check_hash():check_kdf(argv[1]);
#ifdef TEST_BOXED_WRAPPERS
 if(!status)status=check_boxed(argv[1]);
#endif
hey_runtime_shutdown();if(!status)printf("crypto-counted=%s PASS\n",argv[1]);return status;
}
