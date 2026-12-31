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

#define HEY_STDLIB_ARCHIVE_ABI_ID "e4f8df812cc9103f98337c6c51b32188a7b53bd8b42cf70c5db8b4a629887949"
#define HEY_ABI_ID_SYMBOL hey_abi_id_e4f8df812cc9103f98337c6c51b32188a7b53bd8b42cf70c5db8b4a629887949
#define HEY_ABI_ID_SYMBOL_NAME "hey_abi_id_e4f8df812cc9103f98337c6c51b32188a7b53bd8b42cf70c5db8b4a629887949"

#endif /* HEY_ABI_ID_H */
