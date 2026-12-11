#ifdef TEST_BOXED_WRAPPERS
static HeyValue *boxed_kdf(const char *mode,HeyValue *pass,HeyValue *salt) {
 if(!strcmp(mode,"scrypt"))return hey_llvm_crypto_scrypt_boxed_value(pass,salt);
 if(!strcmp(mode,"pbkdf2"))return hey_llvm_crypto_pbkdf2_boxed_value(pass,salt);
 return hey_llvm_crypto_argon2id_boxed_value(pass,salt);
}
static int check_boxed(const char *mode) {
 HeyValue *p=hey_llvm_string_range_value("a\0b",3);
 if(!strcmp(mode,"sha256")) {
  unsigned char digest[32];unsigned int n=0;char expected[65];
  EVP_Digest("a\0b",3,digest,&n,EVP_sha256(),NULL);
  for(int j=0;j<32;j++)snprintf(expected+j*2,3,"%02x",digest[j]);
  for(int i=0;i<2000;i++) {
   char *out=hey_llvm_sha256_text_boxed_string(p);
   if(!out || memcmp(out,expected,65) || p->kind!=HEY_STRING || p->as.str.length!=3 || memcmp(p->as.str.data,"a\0b",3))return 25;
   hey_llvm_release_string_ptr(out);
  }
  HeyValue *b=hey_llvm_bytes_value(p);char *bytes_hash=hey_llvm_sha256_text_boxed_string(b);
  if(!bytes_hash || memcmp(bytes_hash,expected,65) || b->kind!=HEY_BYTES || b->as.bytes_value.length!=3)return 26;
  hey_llvm_release_string_ptr(bytes_hash);hey_llvm_release_value_ptr(b);
  HeyValue *non=hey_llvm_int_value(5);char *empty_hash=hey_llvm_sha256_text_boxed_string(non);
  if(!empty_hash || strcmp(empty_hash,"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") || non->kind!=HEY_INT || non->as.int_value!=5)return 27;
  hey_llvm_release_value_ptr(non);hey_llvm_release_string_ptr(empty_hash);
 } else {
  HeyValue *raw_salt=hey_llvm_string_range_value("0123456789abcdef",16);
  HeyValue *s=hey_llvm_bytes_value(raw_salt);hey_llvm_release_value_ptr(raw_salt);
  HeyValue *out=boxed_kdf(mode,p,s);unsigned char expected[32];if(!derive(mode,"a\0b",3,expected))return 28;
  if(p->kind!=HEY_STRING || p->as.str.length!=3 || memcmp(p->as.str.data,"a\0b",3) || s->kind!=HEY_BYTES || s->as.bytes_value.length!=16 || memcmp(s->as.bytes_value.data,"0123456789abcdef",16))return 29;
  HeyValue *bad=hey_llvm_int_value(5);HeyValue *invalid=boxed_kdf(mode,bad,s);
  HeyValue code=hey_json_get(hey_value_clone(*invalid),hey_string("code"));
  if(code.kind!=HEY_STRING || strcmp(code.as.str.data,"crypto_kdf_invalid") || bad->kind!=HEY_INT || bad->as.int_value!=5)return 30;
  hey_value_release(code);hey_llvm_release_value_ptr(invalid);hey_llvm_release_value_ptr(bad);
  HeyValue *short_salt_string=hey_llvm_string_range_value("0123456789abcde",15);HeyValue *short_salt=hey_llvm_bytes_value(short_salt_string);hey_llvm_release_value_ptr(short_salt_string);
  invalid=boxed_kdf(mode,p,short_salt);code=hey_json_get(hey_value_clone(*invalid),hey_string("code"));
  if(code.kind!=HEY_STRING || strcmp(code.as.str.data,"crypto_kdf_invalid") || short_salt->kind!=HEY_BYTES || short_salt->as.bytes_value.length!=15)return 31;
  hey_value_release(code);hey_llvm_release_value_ptr(invalid);hey_llvm_release_value_ptr(short_salt);
  hey_llvm_release_value_ptr(s);hey_llvm_release_value_ptr(p);p=NULL;
  HeyValue value=hey_json_get(hey_value_clone(*out),hey_string("value"));
  if(value.kind!=HEY_BYTES || value.as.bytes_value.length!=32 || memcmp(value.as.bytes_value.data,expected,32))return 32;
  hey_value_release(value);hey_llvm_release_value_ptr(out);
 }
 if(p)hey_llvm_release_value_ptr(p);return 0;
}
#endif
