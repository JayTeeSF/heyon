/* Test-only callers of the real cache owner; never part of the runtime ABI. */
static void *hey_test_cache_thread(void *argument) {
  const char *mode = (const char *)argument;
  if (!strcmp(mode, "large_spill")) {
    HeyMessage *first = NULL, *last = NULL;
    for (unsigned int i = 0; i < 512; i++) {
      HeyMessage *node = hey_message_alloc();
      if (last) last->next = node; else first = node;
      last = node;
    }
    hey_message_recycle_chain(first, last, 512);
    HeyMessage *held[5];
    for (unsigned int i = 0; i < 5; i++) held[i] = hey_message_alloc();
    if (!hey_message_cache || hey_message_cache->count != 507) abort();
    for (unsigned int i = 0; i < 3; i++) held[i]->next = held[i + 1];
    held[3]->next = NULL;
    hey_message_recycle_chain(held[0], held[3], 4);
    if (hey_message_cache->count != 507) abort();
    hey_message_recycle(held[4]);
    if (hey_message_cache->count != HEY_MESSAGE_CACHE_LIMIT / 2 + 1) abort();
    hey_message_cache = NULL;
    return NULL;
  }
  HeyMessage *nodes[300];
  unsigned int count = !strcmp(mode, "spill") ? 300 : 4;
  for (unsigned int i = 0; i < count; i++) nodes[i] = hey_message_alloc();
  if (!strcmp(mode, "chain")) {
    for (unsigned int i = 0; i + 1 < count; i++) nodes[i]->next = nodes[i + 1];
    nodes[count - 1]->next = NULL;
    hey_message_recycle_chain(nodes[0], nodes[count - 1], count);
  } else {
    for (unsigned int i = 0; i < count; i++) hey_message_recycle(nodes[i]);
  }
  HeyMessageCache *owner = hey_message_cache;
  if (!owner || owner->count == 0 || owner->count > HEY_MESSAGE_CACHE_LIMIT) abort();
  if (!strcmp(mode, "recover")) {
    hey_message_cache = NULL;
    if (hey_message_cache_ensure() != owner) abort();
  } else if (!strcmp(mode, "flush")) {
    hey_message_cache = NULL;
    hey_message_cache_flush();
    hey_message_cache_flush();
    if (pthread_getspecific(hey_message_cache_key)) abort();
  } else if (!strcmp(mode, "reuse")) {
    if (pthread_setspecific(hey_message_cache_key, NULL) != 0) abort();
    hey_message_cache_destructor(owner);
    HeyMessage *node = hey_message_alloc();
    hey_message_recycle(node);
    if (!hey_message_cache || !pthread_getspecific(hey_message_cache_key)) abort();
  }
  /* Emulate platforms retiring TLS before pthread key destructors. */
  hey_message_cache = NULL;
  return NULL;
}
int hey_test_message_cache_owner(const char *mode) {
  pthread_t thread;
  if (pthread_create(&thread, NULL, hey_test_cache_thread, (void *)mode) != 0) return 1;
  if (pthread_join(thread, NULL) != 0) return 2;
  return 0;
}
