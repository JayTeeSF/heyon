# Runtime-capability inference

Jayotee application source remains annotation-free. When an ordinary helper wraps a maintained runtime capability, semantic HIR uses the capability's argument contract to preserve facts that are already certain.

```jayotee
fn resolve(left, right, clock, revision_id)
  return Sync.resolve(left, right, nil, clock, revision_id)
end
```

Here `revision_id` is known to be a string because it occupies the final argument position of `Sync.resolve`. Keys, encrypted bytes, clocks, and revision records remain dynamic `Value` objects where their runtime representation is intentionally boxed.

The same rule applies to maintained crypto and byte conversion calls:

```jayotee
fn seal(key, plaintext, aad)
  return Crypto.encrypt(
    key,
    Bytes.from_text(plaintext, 'utf8'),
    Bytes.from_text(aad, 'utf8')
  )
end
```

This is not a typed user language and it is not speculative whole-program typing. Unknown calls and unproven positions retain the normal flexible `Value` representation. The contract exists to prevent a compiler fallback from incorrectly treating an unannotated string parameter as an integer.
