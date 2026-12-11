/* Test witness only: LLVM-C owns IR/bitcode parsing, verification, intrinsic IDs, and declaration ABI facts. */
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_json_escaped_len(const char *s, size_t len) {
  putchar('"');
  for (size_t i = 0; i < len; ++i) {
    unsigned char c = (unsigned char)s[i];
    if (c == '"') {
      fputs("\\\"", stdout);
    } else if (c == '\\') {
      fputs("\\\\", stdout);
    } else if (c == '\n') {
      fputs("\\n", stdout);
    } else if (c == '\r') {
      fputs("\\r", stdout);
    } else if (c == '\t') {
      fputs("\\t", stdout);
    } else if (c < 0x20) {
      printf("\\u%04x", (unsigned)c);
    } else {
      putchar((int)c);
    }
  }
  putchar('"');
}

static void print_json_cstr(const char *s) {
  if (!s) {
    fputs("\"\"", stdout);
    return;
  }
  print_json_escaped_len(s, strlen(s));
}

static void print_type_json(LLVMTypeRef ty) {
  char *str = LLVMPrintTypeToString(ty);
  print_json_cstr(str);
  LLVMDisposeMessage(str);
}

typedef struct {
  unsigned noundef_kind;
  unsigned captures_kind;
  unsigned memory_kind;
  unsigned kinds[32];
  const char *names[32];
  size_t count;
} AttrCatalog;

static void init_attr_catalog(AttrCatalog *cat) {
  static const char *const KNOWN_NAMES[] = {
    "align", "byval", "captures", "cold", "inreg", "memory", "naked",
    "noalias", "nocapture", "nofree", "noinline", "nonnull", "noreturn",
    "nounwind", "noundef", "optnone", "readnone", "readonly", "returned",
    "signext", "sret", "uwtable", "willreturn", "writeonly", "zeroext"
  };
  memset(cat, 0, sizeof(*cat));
  cat->noundef_kind = LLVMGetEnumAttributeKindForName("noundef", 7);
  cat->captures_kind = LLVMGetEnumAttributeKindForName("captures", 8);
  cat->memory_kind = LLVMGetEnumAttributeKindForName("memory", 6);
  size_t n = sizeof(KNOWN_NAMES) / sizeof(KNOWN_NAMES[0]);
  for (size_t i = 0; i < n && cat->count < 32; ++i) {
    const char *nm = KNOWN_NAMES[i];
    unsigned k = LLVMGetEnumAttributeKindForName(nm, strlen(nm));
    if (k != 0) {
      cat->kinds[cat->count] = k;
      cat->names[cat->count] = nm;
      cat->count++;
    }
  }
}

static const char *lookup_attr_name(const AttrCatalog *cat, unsigned kind, unsigned long long val) {
  if (kind == 0) return "";
  if (kind == cat->captures_kind && val == 0) return "nocapture";
  for (size_t i = 0; i < cat->count; ++i) {
    if (cat->kinds[i] == kind) return cat->names[i];
  }
  return "";
}

static const char *memory_mode_name(unsigned long long val) {
  if (val == 0) return "none";
  if ((val & 0xAAAAAAAAAAAAAAAAULL) == 0) return "read";
  if ((val & 0x5555555555555555ULL) == 0) return "write";
  return "readwrite";
}

static void print_attr_array_json(const LLVMAttributeRef *attrs, unsigned count, const AttrCatalog *cat) {
  putchar('[');
  for (unsigned i = 0; i < count; ++i) {
    if (i > 0) putchar(',');
    LLVMAttributeRef a = attrs[i];
    if (LLVMIsEnumAttribute(a)) {
      unsigned kind = LLVMGetEnumAttributeKind(a);
      unsigned long long val = (unsigned long long)LLVMGetEnumAttributeValue(a);
      const char *nm = lookup_attr_name(cat, kind, val);
      printf("{\"kind\":\"enum\",\"id\":%u,\"name\":", kind);
      print_json_cstr(nm);
      printf(",\"value\":%llu,\"noundef\":%s",
             val, (kind != 0 && kind == cat->noundef_kind) ? "true" : "false");
      if (kind != 0 && kind == cat->memory_kind) {
        fputs(",\"memory_mode\":", stdout);
        print_json_cstr(memory_mode_name(val));
      }
      putchar('}');
    } else if (LLVMIsTypeAttribute(a)) {
      unsigned kind = LLVMGetEnumAttributeKind(a);
      const char *nm = lookup_attr_name(cat, kind, 0);
      printf("{\"kind\":\"type\",\"id\":%u,\"name\":", kind);
      print_json_cstr(nm);
      fputs(",\"type\":", stdout);
      print_type_json(LLVMGetTypeAttributeValue(a));
      putchar('}');
    } else if (LLVMIsStringAttribute(a)) {
      unsigned kl = 0, vl = 0;
      const char *k = LLVMGetStringAttributeKind(a, &kl);
      const char *v = LLVMGetStringAttributeValue(a, &vl);
      fputs("{\"kind\":\"string\",\"key\":", stdout);
      print_json_escaped_len(k ? k : "", (size_t)kl);
      fputs(",\"value\":", stdout);
      print_json_escaped_len(v ? v : "", (size_t)vl);
      putchar('}');
    } else {
      printf("{\"kind\":\"other\",\"id\":%u}", LLVMGetEnumAttributeKind(a));
    }
  }
  putchar(']');
}

static void print_attributes_json(LLVMValueRef fn, LLVMAttributeIndex idx, const AttrCatalog *cat) {
  unsigned count = LLVMGetAttributeCountAtIndex(fn, idx);
  if (count == 0) {
    fputs("[]", stdout);
    return;
  }
  LLVMAttributeRef *attrs = (LLVMAttributeRef *)calloc(count, sizeof(LLVMAttributeRef));
  if (!attrs) exit(70);
  LLVMGetAttributesAtIndex(fn, idx, attrs);
  print_attr_array_json(attrs, count, cat);
  free(attrs);
}

static void print_callsite_attributes_json(LLVMValueRef call, LLVMAttributeIndex idx, const AttrCatalog *cat) {
  unsigned count = LLVMGetCallSiteAttributeCount(call, idx);
  if (count == 0) {
    fputs("[]", stdout);
    return;
  }
  LLVMAttributeRef *attrs = (LLVMAttributeRef *)calloc(count, sizeof(LLVMAttributeRef));
  if (!attrs) exit(70);
  LLVMGetCallSiteAttributes(call, idx, attrs);
  print_attr_array_json(attrs, count, cat);
  free(attrs);
}

static void print_params_json(LLVMValueRef fn, LLVMTypeRef fn_ty, const AttrCatalog *cat) {
  unsigned param_count = LLVMCountParamTypes(fn_ty);
  putchar('[');
  if (param_count > 0) {
    LLVMTypeRef *param_tys = (LLVMTypeRef *)calloc(param_count, sizeof(LLVMTypeRef));
    if (!param_tys) exit(70);
    LLVMGetParamTypes(fn_ty, param_tys);
    for (unsigned p = 0; p < param_count; ++p) {
      if (p > 0) putchar(',');
      fputs("{\"type\":", stdout);
      print_type_json(param_tys[p]);
      fputs(",\"attributes\":", stdout);
      print_attributes_json(fn, (LLVMAttributeIndex)(p + 1), cat);
      putchar('}');
    }
    free(param_tys);
  }
  putchar(']');
}

static const char *linkage_name(LLVMLinkage linkage) {
  switch (linkage) {
    case LLVMExternalLinkage: return "external";
    case LLVMAvailableExternallyLinkage: return "available_externally";
    case LLVMLinkOnceAnyLinkage: return "linkonce";
    case LLVMLinkOnceODRLinkage: return "linkonce_odr";
    case LLVMWeakAnyLinkage: return "weak";
    case LLVMWeakODRLinkage: return "weak_odr";
    case LLVMAppendingLinkage: return "appending";
    case LLVMInternalLinkage: return "internal";
    case LLVMPrivateLinkage: return "private";
    case LLVMExternalWeakLinkage: return "extern_weak";
    case LLVMCommonLinkage: return "common";
    default: return "other";
  }
}

static const char *tail_call_kind_name(LLVMTailCallKind kind) {
  switch (kind) {
    case LLVMTailCallKindNone: return "none";
    case LLVMTailCallKindTail: return "tail";
    case LLVMTailCallKindMustTail: return "musttail";
    case LLVMTailCallKindNoTail: return "notail";
    default: return "none";
  }
}

static const char *icmp_predicate_name(LLVMIntPredicate pred) {
  switch (pred) {
    case LLVMIntEQ: return "eq";
    case LLVMIntNE: return "ne";
    case LLVMIntUGT: return "ugt";
    case LLVMIntUGE: return "uge";
    case LLVMIntULT: return "ult";
    case LLVMIntULE: return "ule";
    case LLVMIntSGT: return "sgt";
    case LLVMIntSGE: return "sge";
    case LLVMIntSLT: return "slt";
    case LLVMIntSLE: return "sle";
    default: return "other";
  }
}

static const char *arith_opcode_name(LLVMOpcode op) {
  switch (op) {
    case LLVMAdd: return "add";
    case LLVMSub: return "sub";
    case LLVMMul: return "mul";
    case LLVMSRem: return "srem";
    case LLVMAnd: return "and";
    case LLVMOr: return "or";
    case LLVMXor: return "xor";
    case LLVMFAdd: return "fadd";
    case LLVMFSub: return "fsub";
    case LLVMFMul: return "fmul";
    case LLVMFDiv: return "fdiv";
    default: return NULL;
  }
}

static const char *cast_opcode_name(LLVMOpcode op) {
  switch (op) {
    case LLVMTrunc: return "trunc";
    case LLVMSExt: return "sext";
    case LLVMZExt: return "zext";
    default: return NULL;
  }
}

static int is_bitcode_magic(const unsigned char *buf, size_t len) {
  if (len < 4) return 0;
  return (buf[0] == 'B' && buf[1] == 'C' && buf[2] == 0xC0 && buf[3] == 0xDE) ||
         (buf[0] == 0xDE && buf[1] == 0xC0 && buf[2] == 0x17 && buf[3] == 0x0B);
}

static int is_llvm_ident_char(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$' || c == '-';
}

static int verify_no_upgraded_llvm_symbols(LLVMModuleRef module, const char *src, size_t len) {
  if (!src || is_bitcode_magic((const unsigned char *)src, len)) return 1;
  int in_quote = 0;
  for (size_t i = 0; i < len; ++i) {
    unsigned char c = (unsigned char)src[i];
    if (in_quote) {
      if (c == '\\' && i + 1 < len) {
        ++i;
      } else if (c == '"') {
        in_quote = 0;
      }
      continue;
    }
    if (c == ';') {
      while (i < len && src[i] != '\n') ++i;
      continue;
    }
    if (c == '"') {
      in_quote = 1;
      continue;
    }
    if (c == '@' && i + 6 <= len && memcmp(src + i + 1, "llvm.", 5) == 0) {
      size_t start = i + 1;
      size_t end = start + 5;
      while (end < len && is_llvm_ident_char((unsigned char)src[end])) ++end;
      size_t slen = end - start;
      char *sym = (char *)malloc(slen + 1);
      if (!sym) exit(70);
      memcpy(sym, src + start, slen);
      sym[slen] = '\0';
      int present = LLVMGetNamedFunction(module, sym) != NULL ||
                    LLVMGetNamedGlobal(module, sym) != NULL ||
                    LLVMGetNamedGlobalAlias(module, sym, slen) != NULL;
      if (!present) {
        fprintf(stderr, "LLVM auto-upgraded or rewrote intrinsic symbol: %s\n", sym);
        free(sym);
        return 0;
      }
      free(sym);
      i = end - 1;
    }
  }
  return 1;
}

static LLVMModuleRef parse_ir_module(LLVMContextRef context, const char *path, char **raw_out, size_t *len_out) {
  LLVMMemoryBufferRef buffer = NULL;
  char *message = NULL;
  if (LLVMCreateMemoryBufferWithContentsOfFile(path, &buffer, &message)) {
    fprintf(stderr, "LLVM IR read failed: %s\n", message ? message : "unknown");
    LLVMDisposeMessage(message);
    return NULL;
  }
  if (raw_out && len_out) {
    size_t sz = LLVMGetBufferSize(buffer);
    char *copy = (char *)malloc(sz + 1);
    if (!copy) exit(70);
    if (sz > 0) memcpy(copy, LLVMGetBufferStart(buffer), sz);
    copy[sz] = '\0';
    *raw_out = copy;
    *len_out = sz;
  }
  LLVMModuleRef module = NULL;
  /* This stable API consumes the memory buffer, including on failure. */
  if (LLVMParseIRInContext(context, buffer, &module, &message)) {
    fprintf(stderr, "LLVM IR parse failed: %s\n", message ? message : "unknown");
    LLVMDisposeMessage(message);
    if (raw_out && *raw_out) { free(*raw_out); *raw_out = NULL; }
    return NULL;
  }
  LLVMDisposeMessage(message);
  return module;
}

static LLVMModuleRef load_and_verify_module(LLVMContextRef context, const char *path) {
  char *raw = NULL;
  size_t raw_len = 0;
  LLVMModuleRef module = parse_ir_module(context, path, &raw, &raw_len);
  if (!module) return NULL;
  if (!verify_no_upgraded_llvm_symbols(module, raw, raw_len)) {
    free(raw);
    LLVMDisposeModule(module);
    return NULL;
  }
  free(raw);
  char *message = NULL;
  if (LLVMVerifyModule(module, LLVMReturnStatusAction, &message)) {
    fprintf(stderr, "LLVM verifier refused module: %s\n", message ? message : "unknown");
    LLVMDisposeMessage(message);
    LLVMDisposeModule(module);
    return NULL;
  }
  LLVMDisposeMessage(message);
  return module;
}

static int emit_referenced_ir(const char *path) {
  LLVMContextRef context = LLVMContextCreate();
  LLVMModuleRef module = parse_ir_module(context, path, NULL, NULL);
  if (!module) {
    LLVMContextDispose(context);
    return 70;
  }
  for (LLVMValueRef fn = LLVMGetFirstFunction(module); fn;) {
    LLVMValueRef next = LLVMGetNextFunction(fn);
    if (LLVMIsDeclaration(fn) && LLVMGetFirstUse(fn) == NULL) {
      LLVMDeleteFunction(fn);
    }
    fn = next;
  }
  LLVMSetModuleIdentifier(module, "", 0);
  LLVMSetSourceFileName(module, "", 0);
  char *printed = LLVMPrintModuleToString(module);
  fputs(printed, stdout);
  LLVMDisposeMessage(printed);
  LLVMDisposeModule(module);
  LLVMContextDispose(context);
  return 0;
}

static void print_defined_fn_body_facts(LLVMValueRef fn, const AttrCatalog *cat) {
  fputs(",\"calls\":[", stdout);
  int first_call = 1;
  for (LLVMBasicBlockRef bb = LLVMGetFirstBasicBlock(fn); bb; bb = LLVMGetNextBasicBlock(bb)) {
    for (LLVMValueRef inst = LLVMGetFirstInstruction(bb); inst; inst = LLVMGetNextInstruction(inst)) {
      LLVMOpcode op = LLVMGetInstructionOpcode(inst);
      if (op != LLVMCall && op != LLVMInvoke) continue;
      if (!first_call) putchar(',');
      first_call = 0;
      LLVMValueRef called = LLVMGetCalledValue(inst);
      const char *callee = "";
      size_t clen = 0;
      if (called && LLVMIsAGlobalValue(called)) {
        callee = LLVMGetValueName2(called, &clen);
        if (!callee) { callee = ""; clen = 0; }
      }
      const char *tail_str = (op == LLVMCall) ? tail_call_kind_name(LLVMGetTailCallKind(inst)) : "none";
      fputs("{\"callee\":", stdout);
      print_json_escaped_len(callee, clen);
      fputs(",\"tail\":", stdout);
      print_json_cstr(tail_str);
      fputs(",\"return_type\":", stdout);
      print_type_json(LLVMTypeOf(inst));
      fputs(",\"param0_attributes\":", stdout);
      if (LLVMGetNumArgOperands(inst) > 0) {
        print_callsite_attributes_json(inst, (LLVMAttributeIndex)1, cat);
      } else {
        fputs("[]", stdout);
      }
      putchar('}');
    }
  }
  fputs("],\"icmps\":[", stdout);
  int first_icmp = 1;
  for (LLVMBasicBlockRef bb = LLVMGetFirstBasicBlock(fn); bb; bb = LLVMGetNextBasicBlock(bb)) {
    for (LLVMValueRef inst = LLVMGetFirstInstruction(bb); inst; inst = LLVMGetNextInstruction(inst)) {
      if (LLVMGetInstructionOpcode(inst) != LLVMICmp) continue;
      if (!first_icmp) putchar(',');
      first_icmp = 0;
      fputs("{\"predicate\":", stdout);
      print_json_cstr(icmp_predicate_name(LLVMGetICmpPredicate(inst)));
      fputs(",\"type\":", stdout);
      print_type_json(LLVMTypeOf(LLVMGetOperand(inst, 0)));
      putchar('}');
    }
  }
  fputs("],\"insts\":[", stdout);
  int first_inst = 1;
  for (LLVMBasicBlockRef bb = LLVMGetFirstBasicBlock(fn); bb; bb = LLVMGetNextBasicBlock(bb)) {
    for (LLVMValueRef inst = LLVMGetFirstInstruction(bb); inst; inst = LLVMGetNextInstruction(inst)) {
      LLVMOpcode op = LLVMGetInstructionOpcode(inst);
      const char *arith = arith_opcode_name(op);
      const char *cast = cast_opcode_name(op);
      if (arith) {
        if (!first_inst) putchar(',');
        first_inst = 0;
        fputs("{\"op\":", stdout);
        print_json_cstr(arith);
        fputs(",\"type\":", stdout);
        print_type_json(LLVMTypeOf(inst));
        putchar('}');
      } else if (cast) {
        if (!first_inst) putchar(',');
        first_inst = 0;
        fputs("{\"op\":", stdout);
        print_json_cstr(cast);
        fputs(",\"from\":", stdout);
        print_type_json(LLVMTypeOf(LLVMGetOperand(inst, 0)));
        fputs(",\"to\":", stdout);
        print_type_json(LLVMTypeOf(inst));
        putchar('}');
      } else if (op == LLVMAlloca) {
        if (!first_inst) putchar(',');
        first_inst = 0;
        fputs("{\"op\":\"alloca\",\"allocated_type\":", stdout);
        print_type_json(LLVMGetAllocatedType(inst));
        printf(",\"align\":%u}", LLVMGetAlignment(inst));
      } else if (op == LLVMLoad) {
        if (!first_inst) putchar(',');
        first_inst = 0;
        fputs("{\"op\":\"load\",\"type\":", stdout);
        print_type_json(LLVMTypeOf(inst));
        printf(",\"align\":%u}", LLVMGetAlignment(inst));
      }
    }
  }
  putchar(']');
}

static int emit_module_facts_json(const char *path) {
  LLVMContextRef context = LLVMContextCreate();
  LLVMModuleRef module = load_and_verify_module(context, path);
  if (!module) {
    LLVMContextDispose(context);
    return 70;
  }
  AttrCatalog cat;
  init_attr_catalog(&cat);
  fputs("{\"verified\":true,\"target_triple\":", stdout);
  print_json_cstr(LLVMGetTarget(module));
  fputs(",\"data_layout\":", stdout);
  print_json_cstr(LLVMGetDataLayoutStr(module));
  fputs(",\"intrinsics\":[", stdout);
  int first_intr = 1;
  for (LLVMValueRef fn = LLVMGetFirstFunction(module); fn; fn = LLVMGetNextFunction(fn)) {
    unsigned id = LLVMGetIntrinsicID(fn);
    if (!id) continue;
    size_t len = 0;
    const char *name = LLVMGetValueName2(fn, &len);
    unsigned lookup = LLVMLookupIntrinsicID(name, len);
    if (!first_intr) putchar(',');
    first_intr = 0;
    fputs("{\"name\":", stdout);
    print_json_escaped_len(name ? name : "", len);
    printf(",\"id\":%u,\"lookup_id\":%u,\"used\":%s}",
           id, lookup, LLVMGetFirstUse(fn) != NULL ? "true" : "false");
  }
  fputs("],\"declarations\":[", stdout);
  int first_decl = 1;
  for (LLVMValueRef fn = LLVMGetFirstFunction(module); fn; fn = LLVMGetNextFunction(fn)) {
    if (!LLVMIsDeclaration(fn)) continue;
    if (!first_decl) putchar(',');
    first_decl = 0;
    size_t len = 0;
    const char *name = LLVMGetValueName2(fn, &len);
    LLVMTypeRef fn_ty = LLVMGlobalGetValueType(fn);
    fputs("{\"name\":", stdout);
    print_json_escaped_len(name ? name : "", len);
    printf(",\"intrinsic_id\":%u,\"used\":%s,\"call_conv\":%u,\"vararg\":%s,\"return_type\":",
           LLVMGetIntrinsicID(fn),
           LLVMGetFirstUse(fn) != NULL ? "true" : "false",
           LLVMGetFunctionCallConv(fn),
           LLVMIsFunctionVarArg(fn_ty) ? "true" : "false");
    print_type_json(LLVMGetReturnType(fn_ty));
    fputs(",\"return_attributes\":", stdout);
    print_attributes_json(fn, LLVMAttributeReturnIndex, &cat);
    fputs(",\"params\":", stdout);
    print_params_json(fn, fn_ty, &cat);
    fputs(",\"fn_attributes\":", stdout);
    print_attributes_json(fn, (LLVMAttributeIndex)LLVMAttributeFunctionIndex, &cat);
    putchar('}');
  }
  fputs("],\"definitions\":[", stdout);
  int first_def = 1;
  for (LLVMValueRef fn = LLVMGetFirstFunction(module); fn; fn = LLVMGetNextFunction(fn)) {
    if (LLVMIsDeclaration(fn)) continue;
    if (!first_def) putchar(',');
    first_def = 0;
    size_t len = 0;
    const char *name = LLVMGetValueName2(fn, &len);
    LLVMTypeRef fn_ty = LLVMGlobalGetValueType(fn);
    fputs("{\"name\":", stdout);
    print_json_escaped_len(name ? name : "", len);
    fputs(",\"linkage\":", stdout);
    print_json_cstr(linkage_name(LLVMGetLinkage(fn)));
    printf(",\"call_conv\":%u,\"vararg\":%s,\"return_type\":",
           LLVMGetFunctionCallConv(fn),
           LLVMIsFunctionVarArg(fn_ty) ? "true" : "false");
    print_type_json(LLVMGetReturnType(fn_ty));
    fputs(",\"return_attributes\":", stdout);
    print_attributes_json(fn, LLVMAttributeReturnIndex, &cat);
    fputs(",\"params\":", stdout);
    print_params_json(fn, fn_ty, &cat);
    fputs(",\"fn_attributes\":", stdout);
    print_attributes_json(fn, (LLVMAttributeIndex)LLVMAttributeFunctionIndex, &cat);
    print_defined_fn_body_facts(fn, &cat);
    putchar('}');
  }
  fputs("],\"globals\":[", stdout);
  int first_glob = 1;
  for (LLVMValueRef g = LLVMGetFirstGlobal(module); g; g = LLVMGetNextGlobal(g)) {
    size_t len = 0;
    const char *name = LLVMGetValueName2(g, &len);
    if (!first_glob) putchar(',');
    first_glob = 0;
    print_json_escaped_len(name ? name : "", len);
  }
  for (LLVMValueRef a = LLVMGetFirstGlobalAlias(module); a; a = LLVMGetNextGlobalAlias(a)) {
    size_t len = 0;
    const char *name = LLVMGetValueName2(a, &len);
    if (!first_glob) putchar(',');
    first_glob = 0;
    print_json_escaped_len(name ? name : "", len);
  }
  fputs("]}\n", stdout);
  LLVMDisposeModule(module);
  LLVMContextDispose(context);
  return 0;
}

int main(int argc, char **argv) {
  if (argc == 3 && strcmp(argv[1], "--referenced-ir") == 0) {
    return emit_referenced_ir(argv[2]);
  }
  if (argc == 3 && strcmp(argv[1], "--json") == 0) {
    return emit_module_facts_json(argv[2]);
  }
  if (argc == 2) {
    return emit_module_facts_json(argv[1]);
  }
  return 2;
}
