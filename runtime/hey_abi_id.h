/* GENERATED FILE -- do not edit by hand.
 *
 * Regenerate with:
 *   ./bin/hey tools/hey_abi_id.hey --emit
 *
 * The runtime ABI identity (INV-1, item A tribunal decision). The
 * id is a sha256 over the HeyKind enum text, compile-time-probed HeyValue
 * layout facts, the referenced runtime signature list, and Version.current().
 * tools/hey_abi_id.hey --verify recomputes it and requires this file to
 * match byte for byte, so any ABI input drift fails a gate.
 *
 * The signature list is every runtime export ABI declared by source-owned
 * extern fn declarations across stdlib/, so adding, removing or re-signing
 * a runtime export changes the id.
 */
#ifndef HEY_ABI_ID_H
#define HEY_ABI_ID_H

#define HEY_STDLIB_ARCHIVE_ABI_ID "63f86f347f0e2f938123fde0369c51d0ade90da8539cd6262e4831de43c203c9"
#define HEY_ABI_ID_SYMBOL hey_abi_id_63f86f347f0e2f938123fde0369c51d0ade90da8539cd6262e4831de43c203c9
#define HEY_ABI_ID_SYMBOL_NAME "hey_abi_id_63f86f347f0e2f938123fde0369c51d0ade90da8539cd6262e4831de43c203c9"

#endif /* HEY_ABI_ID_H */
