#ifndef HEY_GOLDEN_ARCHIVE_EXPORTS_H
#define HEY_GOLDEN_ARCHIVE_EXPORTS_H
#include "jyt_runtime.h"
/* Independent test ABI: item_a_abi_decision.md (borrowed boxed arguments,
 * owned boxed result), and the ordinary source declarations in sources.json.
 * No prototype here is derived from an emitter or the C seed monolith. */
extern JytValue *hey_fn_Crypto__sha256_text(JytValue *);
extern JytValue *hey_fn_Env__default(JytValue *, JytValue *);
extern JytValue *hey_fn_Files__join(JytValue *, JytValue *);
extern JytValue *hey_fn_Json__encode_canonical(JytValue *);
extern JytValue *hey_fn_Text__replace_all(JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_Text__trim(JytValue *);
extern JytValue *hey_fn_Version__current(void);
extern JytValue *hey_fn_Web__get(JytValue *, JytValue *);
extern JytValue *hey_fn_Web__path(JytValue *);
extern JytValue *hey_fn_Web__routes(JytValue *);
extern JytValue *hey_fn_Web__serve(JytValue *, JytValue *);
extern JytValue *hey_fn_Web__text(JytValue *);
extern JytValue *hey_fn_Files__append_text(JytValue *, JytValue *);
extern JytValue *hey_fn_Files__entries(JytValue *);
extern JytValue *hey_fn_Files__hey_files(JytValue *);
/* Explicitly typed ->String export: MIRstr is owned SDS data, not JytValue*. */
extern char *hey_fn_Cache__parser_dir(void);
#endif
