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

#define JYT_STDLIB_ARCHIVE_ABI_ID "e9ffdaa5b6b17447ad3e6827fa61004e5784baac497b66218e2e2d2400afa4ec"
#define JYT_ABI_ID_SYMBOL jyt_abi_id_e9ffdaa5b6b17447ad3e6827fa61004e5784baac497b66218e2e2d2400afa4ec
#define JYT_ABI_ID_SYMBOL_NAME "jyt_abi_id_e9ffdaa5b6b17447ad3e6827fa61004e5784baac497b66218e2e2d2400afa4ec"

#endif /* JYT_ABI_ID_H */
