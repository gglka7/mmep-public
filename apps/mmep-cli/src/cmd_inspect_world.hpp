// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <filesystem>

namespace mmep::cli {

[[nodiscard]] int cmd_inspect_world(const std::filesystem::path& world_dir);

} // namespace mmep::cli
