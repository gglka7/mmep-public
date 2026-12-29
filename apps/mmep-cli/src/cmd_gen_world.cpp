// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_gen_world.hpp"
#include "cli_utils.hpp"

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
            << "  --preset <standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld|modern-26|april-fools>\n"
            << "  --chunks <4..4096>  Approximate chunk count for standard/legacy presets (default: 64)\n"
            << "  --regions <2..16>   Grid side in .mca regions for megaworld preset (default: 5 -> 5x5 = 25 regions)\n"
            << "  --seed <S>          Deterministic unsigned RNG seed (default: 202604)\n";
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

    const std::string_view out_arg(argv[2]);
    if (out_arg.empty() || out_arg.starts_with('-')) {
        spdlog::error("Missing or invalid positional <out_dir>: '{}'", out_arg);
        print_help();
        return 1;
    }

    world::BenchWorldOptions opts{};
    opts.output_dir = io::path_from_utf8(out_arg);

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
            std::int32_t c = 0;
            if (!parse_i32_exact(*v, c) || c < 4 || c > 4096) {
                spdlog::error("Invalid --chunks value '{}' (expected integer in 4..4096)", *v);
                return 1;
            }
            opts.chunks = c;
        } else if (auto v = take_val("--regions")) {
            std::int32_t r = 0;
            if (!parse_i32_exact(*v, r) || r < 2 || r > 16) {
                spdlog::error("Invalid --regions value '{}' (expected integer in 2..16)", *v);
                return 1;
            }
            opts.regions_side = r;
        } else if (auto v = take_val("--seed")) {
            std::uint64_t s = 0;
            if (!parse_u64_exact(*v, s)) {
                spdlog::error("Invalid --seed value '{}' (expected unsigned 64-bit integer)", *v);
                return 1;
            }
            opts.seed = s;
        } else {
            spdlog::error("Unknown option or missing value for gen-bench-world: '{}'", arg);
            return 1;
        }
    }

    if (!world::is_valid_bench_world_preset(opts.preset)) {
        spdlog::error("Unknown preset '{}'. Expected: standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld|modern-26|april-fools", opts.preset);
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
    std::cout << dump_json_safe(report) << '\n';
    return 0;
}

} // namespace mmep::cli
