/* INV-1 link-assert fixture: a stand-in for a future libhey_stdlib.a member.
 *
 * A consuming object emits an UNDEFINED reference to the anchor symbol whose
 * NAME encodes the abi_id it was built against. Linked against a runtime that
 * defines the same anchor, the link succeeds; against any other abi_id it
 * fails with `undefined symbol: hey_abi_id_<hex>`.
 *
 * test/regression_abi_id_link_gate.sh drives this file twice:
 *
 *   positive  (no override)                      -> must LINK
 *   negative  -DHEY_ABI_ID_CONSUMER_SYMBOL=...   -> must FAIL to link, and the
 *                                                   raw diagnostic must NAME
 *                                                   the mismatched anchor.
 *
 * The negative id is DERIVED at test time by flipping one hex digit of the
 * computed id -- never hardcoded. A hardcoded expected id would silently flip
 * meaning at the next version bump (the v0.99.398a landmine: abi_id includes
 * Version.current()).
 */
#include "hey_abi_assert.h"

#ifdef HEY_ABI_ID_CONSUMER_SYMBOL
HEY_ABI_ID_REQUIRE_ANCHOR(HEY_ABI_ID_CONSUMER_SYMBOL)
#else
HEY_ABI_ID_REQUIRE_ANCHOR(HEY_ABI_ID_SYMBOL)
#endif

/* A live entry point, so nothing in this object is dead by construction and
   the -dead_strip / --gc-sections lanes are testing symbol retention rather
   than an object the linker never had a reason to keep. */
int hey_abi_id_link_fixture_customer(void);

int hey_abi_id_link_fixture_customer(void) {
  return 0;
}
