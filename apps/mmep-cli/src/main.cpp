// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/version.hpp"
#include "mmep/nbt/tag.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <iostream>

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    nlohmann::json info = {
        {"name", "MMEP"},
        {"version", "0.0.1"},
        {"io_backends", mmep::io::backend_summary()},
        {"nbt_ready", mmep::nbt::is_valid_tag_type(10)}
    };

    spdlog::info("MMEP CLI bootstrap OK");
    std::cout << info.dump(2) << '\n';
    return 0;
}
