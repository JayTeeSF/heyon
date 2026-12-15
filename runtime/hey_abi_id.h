/* GENERATED FILE -- do not edit by hand.
 *
 * Regenerate with:
 *   ./bin/heyon tools/hey_abi_id.hey --emit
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

#define HEY_STDLIB_ARCHIVE_ABI_ID "f82431dfd62e17e85ffcc497f8fa0b56eca55d7e29cd33044b694c3b836eca55"
#define HEY_ABI_ID_SYMBOL hey_abi_id_f82431dfd62e17e85ffcc497f8fa0b56eca55d7e29cd33044b694c3b836eca55
#define HEY_ABI_ID_SYMBOL_NAME "hey_abi_id_f82431dfd62e17e85ffcc497f8fa0b56eca55d7e29cd33044b694c3b836eca55"

#endif /* HEY_ABI_ID_H */
