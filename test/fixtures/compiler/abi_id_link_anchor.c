/* INV-1 link-assert fixture: the RUNTIME side, in isolation.
 *
 * The production anchor lives in runtime/jyt_rt_errors.c. Linking the whole
 * runtime object into the minimal bare-object fixture would drag in pthreads,
 * OpenSSL and the entire runtime closure, which buries the one thing shape (i)
 * exists to prove: that the abi_id is carried by a SYMBOL NAME, so a consumer
 * built against a different id cannot link.
 *
 * This translation unit therefore issues the IDENTICAL macro invocations that
 * runtime/jyt_rt_errors.c does. test/regression_abi_id_link_gate.sh asserts that
 * both lines are still present verbatim in runtime/jyt_rt_errors.c, so this
 * stand-in cannot silently drift away from the real runtime; and the same gate
 * separately runs `nm` over the REAL production runtime object (compiled by
 * heyc at -O3 -DNDEBUG) to prove it exports the same anchor.
 */
#include "jyt_abi_assert.h"

JYT_ABI_ID_DEFINE_ANCHOR(JYT_ABI_ID_SYMBOL)
JYT_ABI_ID_KEEP const char jyt_stdlib_archive_abi_id[] = JYT_STDLIB_ARCHIVE_ABI_ID;
