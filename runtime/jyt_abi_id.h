/* GENERATED FILE -- do not edit by hand.
 *
 * Regenerate with:
 *   ./bin/jayotee tools/jyt_abi_id.jyt --emit
 *
 * The runtime ABI identity (INV-1, item A tribunal decision). The
 * id is a sha256 over the JytKind enum text, compile-time-probed JytValue
 * layout facts, the referenced runtime signature list, and Version.current().
 * tools/jyt_abi_id.jyt --verify recomputes it and requires this file to
 * match byte for byte, so any ABI input drift fails a gate.
 *
 * The signature list is every runtime export ABI declared by source-owned
 * extern fn declarations across stdlib/, so adding, removing or re-signing
 * a runtime export changes the id.
 */
#ifndef JYT_ABI_ID_H
#define JYT_ABI_ID_H

#define JYT_STDLIB_ARCHIVE_ABI_ID "6a78393a8ab1db0155f697f5d43e7379b334ad712acf8a6b0499ab076038aa3f"
#define JYT_ABI_ID_SYMBOL jyt_abi_id_6a78393a8ab1db0155f697f5d43e7379b334ad712acf8a6b0499ab076038aa3f
#define JYT_ABI_ID_SYMBOL_NAME "jyt_abi_id_6a78393a8ab1db0155f697f5d43e7379b334ad712acf8a6b0499ab076038aa3f"

#endif /* JYT_ABI_ID_H */
