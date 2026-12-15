#ifndef HEY_GOLDEN_ARCHIVE_EXPORTS_H
#define HEY_GOLDEN_ARCHIVE_EXPORTS_H
#include "hey_runtime.h"
/* Independent test ABI: item_a_abi_decision.md (borrowed boxed arguments,
 * owned boxed result), and the ordinary source declarations in sources.json.
 * No prototype here is derived from an emitter or the C seed monolith. */
extern HeyValue *hey_fn_Crypto__sha256_text(HeyValue *);
extern HeyValue *hey_fn_Env__default(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Files__join(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Json__encode_canonical(HeyValue *);
extern HeyValue *hey_fn_Text__replace_all(HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Text__trim(HeyValue *);
extern HeyValue *hey_fn_Version__current(void);
extern HeyValue *hey_fn_Web__get(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Web__path(HeyValue *);
extern HeyValue *hey_fn_Web__routes(HeyValue *);
extern HeyValue *hey_fn_Web__serve(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Web__text(HeyValue *);
extern HeyValue *hey_fn_Files__append_text(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Files__entries(HeyValue *);
extern HeyValue *hey_fn_Files__hey_files(HeyValue *);
/* Explicitly typed ->String export: MIRstr is owned SDS data, not HeyValue*. */
extern char *hey_fn_Cache__parser_dir(void);
#endif
