/* Minimal entry point for the INV-1 link-assert fixture. Kept separate from
   abi_id_link_consumer.c so the consumer object stays shaped like an archive
   member (no main), exactly as a future libhey_stdlib.a member will be. */
int hey_abi_id_link_fixture_customer(void);

int main(void) {
  return hey_abi_id_link_fixture_customer();
}
