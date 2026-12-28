// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_gen_world.hpp"

#include "mmep/io/path_utf8.hpp"
#include "mmep/world/world_generator.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace mmep::cli {

int cmd_gen_bench_world(int argc, char** argv) {
    auto print_help = []() {
        std::cout
            << "Usage: mmep-cli gen-bench-world <out_dir> [options]\n"
            << "Options:\n"
            << "  --preset <standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld>\n"
            << "  --chunks <N>    Approximate chunk count for standard/legacy presets (default: 64)\n"
            << "  --regions <R>   Grid side in .mca regions for megaworld preset (default: 5 -> 5x5 = 25 regions)\n"
            << "  --seed <S>      Deterministic RNG seed (default: 202604)\n";
    };
    if (argc < 3) {
        print_help();
        return 1;
    }
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            print_help();
            return 0;
        }
    }

    world::BenchWorldOptions opts{};
    opts.output_dir = io::path_from_utf8(argv[2]);

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto take_val = [&](std::string_view key) -> std::optional<std::string_view> {
            if (arg.starts_with(key) && arg.size() > key.size() && arg[key.size()] == '=') {
                return arg.substr(key.size() + 1);
            }
            if (arg == key && i + 1 < argc) {
                return std::string_view(argv[++i]);
            }
            return std::nullopt;
        };

        if (auto v = take_val("--preset")) {
            opts.preset = std::string(*v);
        } else if (auto v = take_val("--chunks")) {
            try { opts.chunks = std::clamp(std::stoi(std::string(*v)), 4, 4096); }
            catch (...) { spdlog::error("Invalid --chunks"); return 1; }
        } else if (auto v = take_val("--regions")) {
            try { opts.regions_side = std::clamp(std::stoi(std::string(*v)), 2, 16); }
            catch (...) { spdlog::error("Invalid --regions"); return 1; }
        } else if (auto v = take_val("--seed")) {
            try { opts.seed = std::stoull(std::string(*v)); }
            catch (...) { spdlog::error("Invalid --seed"); return 1; }
        } else {
            spdlog::error("Unknown option or missing value for gen-bench-world: '{}'", arg);
            return 1;
        }
    }

    if (!world::is_valid_bench_world_preset(opts.preset)) {
        spdlog::error("Unknown preset '{}'. Expected: standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld", opts.preset);
        return 1;
    }

    auto res = world::generate_bench_world(opts);
    if (!res) {
        spdlog::error("Failed generating bench world: {}", res.error().message);
        return 1;
    }

    const auto& r = res.value();
    nlohmann::json report = {
        {"output_dir", io::path_to_utf8(r.output_dir)},
        {"preset", r.preset},
        {"mc_version", r.mc_version},
        {"DataVersion", r.data_version},
        {"chunks_written", r.chunks_written},
        {"regions_written", r.regions_written},
        {"seed", r.seed},
        {"elapsed_ms", r.elapsed_ms}
    };
    std::cout << report.dump(2) << '\n';
    return 0;
}

} // namespace mmep::cli
