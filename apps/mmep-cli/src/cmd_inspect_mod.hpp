// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

namespace mmep::cli {

// Fast read-only inspector for any Minecraft mod (.jar / .zip / directory):
// lists blockstates, properties, custom model loaders, Athena CTM configs,
// and connected/spritesheet PNG textures (with IHDR dimensions & .mcmeta hints)
// formatted for human authors or LLMs paired with docs/MMEP_LUA_SKILL.md.
int cmd_inspect_mod(int argc, char** argv);

} // namespace mmep::cli
