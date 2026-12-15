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

#define HEY_STDLIB_ARCHIVE_ABI_ID "16de95d3f12e84a82c7632afce4073ec5d3f715f35b80b5f9ef476dec106122e"
#define HEY_ABI_ID_SYMBOL hey_abi_id_16de95d3f12e84a82c7632afce4073ec5d3f715f35b80b5f9ef476dec106122e
#define HEY_ABI_ID_SYMBOL_NAME "hey_abi_id_16de95d3f12e84a82c7632afce4073ec5d3f715f35b80b5f9ef476dec106122e"

#endif /* HEY_ABI_ID_H */
