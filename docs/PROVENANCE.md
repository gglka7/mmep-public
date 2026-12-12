# Clean-Room & Algorithm Provenance Log

This document tracks all external specifications and permissive references consulted during MMEP development.

## Policy
- **Prohibited sources (Strict Clean-Room):** No code, tables, shaders, or assets may be copied or derived from closed-source or strong-copyleft projects (e.g., Axiom, Amulet/PyMCTranslate, MCmax, MCprep, MiBlend, WorldEdit, FAWE, Chunky, jmc2obj, WorldPainter, LibAnvil, Mine-imator).
- **Game & Mod assets:** No Mojang files, Mojang Mappings, or third-party mod assets may be committed to this repository.

## Specifications & References Used

| Module | Topic | Reference / Specification | License | Notes |
|---|---|---|---|---|
| `mmep-io` | SHA-1 / SHA-512 | FIPS 180-4 public standard | Public Standard | Clean-room C++20 implementation, verified against NIST vectors |
| `mmep-io` | xxHash32 | xxHash public specification | Public Spec | Clean-room C++20 implementation for LZ4Block checksums |
| `mmep-io` | LZ4Block (`lz4-java`) | Public `LZ4BlockInputStream` wire format (21-byte header, 28-bit xxHash32) | Public Format | Clean-room C++20 implementation over `lz4` (`BSD-2-Clause`) |
| `mmep-nbt` | NBT + Java Modified UTF-8 | Public NBT binary format & JVM §4.4.7 MUTF-8 specification | Public Format | Clean-room C++20 implementation |
