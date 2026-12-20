# Security & World-Integrity Policy

## Scope

We treat the following classes of bugs as high-priority security or data-integrity issues:

- **World data corruption** (Anvil `.mca`/`.mcc`, `level.dat`, NBT encoding, lighting/POI invalidation, atomic save failures).
- **Memory safety & parser DoS** (crafted `.mca`, `.nbt`, `.schem`, `.litematic`, `.jar`/`.zip`, `.json`, or `.mrpack` files causing out-of-bounds access, unbounded memory allocation, zip-slip path traversal, or crashes).
- **Network / asset integrity issues** (TLS verification, SHA-1/SHA-512 verification in Mojang/Modrinth downloads).

## Reporting a Vulnerability

Please **do not** open a public issue with exploit payloads or private user world saves.
Instead, use GitHub's private vulnerability reporting (**Security → Advisories → Report a vulnerability**) or contact the maintainer privately with:

1. Affected MMEP version / commit hash and OS.
2. Minimal synthetic reproduction steps (never attach copyrighted game archives or private saves).
3. Relevant log excerpt or ASan/UBSan stack trace.
