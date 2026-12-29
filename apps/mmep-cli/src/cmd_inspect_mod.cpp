// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_inspect_mod.hpp"
#include "cli_utils.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/io/jar_classifier.hpp"
#include "mmep/io/path_utf8.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::cli {
namespace {

void print_inspect_mod_help() {
    std::cout
        << "Usage:\n"
        << "  mmep-cli inspect-mod <mod.jar|mod.zip|mod_dir> [--filter <substr>] [--limit <N>] [--json]\n"
        << "\n"
        << "Read-only inspector dumping block IDs, blockstate properties, custom model loaders,\n"
        << "Athena CTM blockstates, and connected/spritesheet PNG textures (with dimensions) for\n"
        << "authoring MMEP Lua 5.4 plugins (see docs/MMEP_LUA_SKILL.md).\n";
}

bool read_png_dimensions(const std::vector<std::uint8_t>& bytes, int& out_w, int& out_h) noexcept {
    out_w = 0;
    out_h = 0;
    if (bytes.size() < 24) return false;
    static constexpr std::uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; ++i) {
        if (bytes[static_cast<std::size_t>(i)] != kPngSig[i]) return false;
    }
    if (bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R') return false;
    const auto read_be32 = [&](std::size_t off) -> std::uint32_t {
        return (static_cast<std::uint32_t>(bytes[off]) << 24) |
               (static_cast<std::uint32_t>(bytes[off + 1]) << 16) |
               (static_cast<std::uint32_t>(bytes[off + 2]) << 8) |
               static_cast<std::uint32_t>(bytes[off + 3]);
    };
    const std::uint32_t w = read_be32(16);
    const std::uint32_t h = read_be32(20);
    if (w == 0 || h == 0 || w > 32768 || h > 65536) return false;
    out_w = static_cast<int>(w);
    out_h = static_cast<int>(h);
    return true;
}

std::string classify_sheet_hint(int w, int h, std::string_view tex_id, std::string_view mcmeta_hint) {
    if (!mcmeta_hint.empty()) return std::string(mcmeta_hint);
    if (tex_id.find("_connected") != std::string_view::npos) {
        if (w == h && w >= 128 && (w % 8) == 0) return "create_8x8 (47-tile)";
        if (w == h && w >= 64 && (w % 4) == 0)  return "create_4x4 (rect)";
        if (w == h && w >= 32 && (w % 2) == 0)  return "create_2x2 (horiz/vert)";
    }
    if (w >= h * 5 && (w % 5) == 0 && h >= 16) return "pieced_5x1";
    if (w == h && w >= 128 && (w % 8) == 0)    return "sheet_8x8 (ctm47/create_8x8)";
    if (w == h && w >= 64 && (w % 4) == 0)     return "sheet_4x4 (rect_4x4)";
    if (w == h && w >= 32 && (w % 2) == 0)     return "sheet_2x2 (ctm_2x2/linear)";
    if (w >= h * 4 && (w % 4) == 0 && h >= 16) return "strip_4x1";
    if (h >= w * 4 && (h % 4) == 0 && w >= 16) return "strip_1x4_or_animated";
    return {};
}

bool contains_ci(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    const std::string hl = to_lower_ascii(hay);
    const std::string nl = to_lower_ascii(needle);
    return hl.find(nl) != std::string::npos;
}

} // namespace

int cmd_inspect_mod(int argc, char** argv) {
    if (argc < 3) {
        print_inspect_mod_help();
        return 1;
    }
    if (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h") {
        print_inspect_mod_help();
        return 0;
    }

    const std::filesystem::path mod_path = io::path_from_utf8(argv[2]);
    std::string filter;
    bool json_mode = false;
    std::size_t limit = 80;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_inspect_mod_help();
            return 0;
        } else if (arg == "--json") {
            json_mode = true;
        } else if (arg == "--filter" && i + 1 < argc) {
            filter = argv[++i];
        } else if (arg == "--limit" && i + 1 < argc) {
            std::uint32_t lim = 80;
            if (!parse_u32_exact(argv[++i], lim) || lim == 0 || lim > 5000) {
                spdlog::error("Invalid --limit value (expected 1..5000)");
                return 1;
            }
            limit = lim;
        } else {
            spdlog::error("Unknown or incomplete option for inspect-mod: {}", arg);
            return 1;
        }
    }

    std::error_code ec;
    if (!std::filesystem::exists(mod_path, ec) || ec) {
        spdlog::error("Mod path not found: {}", io::path_to_utf8(mod_path));
        return 1;
    }

    assets::AssetVfs vfs;
    auto mres = vfs.add_path_source(
        {"inspect_mod", io::path_to_utf8(mod_path.filename()), assets::SourceLayer::Mod, mod_path, true, 0});
    if (!mres) {
        spdlog::error("Failed to open mod archive/dir: {}", mres.error().message);
        return 1;
    }

    nlohmann::json mod_meta = {
        {"file", io::path_to_utf8(mod_path.filename())},
        {"indexed_entries", vfs.indexed_file_count()},
    };
    if (std::filesystem::is_regular_file(mod_path, ec) && !ec) {
        if (auto jar_info = io::inspect_jar_file(mod_path)) {
            mod_meta["kind"] = io::jar_kind_to_string(jar_info.value().kind);
            if (jar_info.value().mod_id)       mod_meta["mod_id"] = *jar_info.value().mod_id;
            if (jar_info.value().display_name) mod_meta["display_name"] = *jar_info.value().display_name;
            if (jar_info.value().mod_version)  mod_meta["version"] = *jar_info.value().mod_version;
        }
    }

    struct BlockSummary {
        std::string id;
        std::set<std::string> properties;
        std::set<std::string> models;
    };
    std::vector<BlockSummary> blocks;
    std::set<std::string> namespaces;
    std::vector<std::string> athena_blocks;
    std::map<std::string, std::size_t> custom_loaders;

    // 1. Scan blockstates & Athena CTM configs
    for (const auto& p : vfs.list_paths("assets/", ".json")) {
        const std::string_view sv(p);
        const std::size_t s1 = sv.find('/', 7);
        if (s1 == std::string_view::npos) continue;
        const std::string ns(sv.substr(7, s1 - 7));
        namespaces.insert(ns);

        if (sv.find("/athena/blockstates/", s1) == s1) {
            const std::size_t start = s1 + 20;
            if (start < sv.size() - 5) {
                const std::string bid = ns + ":" + std::string(sv.substr(start, sv.size() - 5 - start));
                if (contains_ci(bid, filter)) {
                    athena_blocks.push_back(bid);
                }
            }
            continue;
        }

        if (sv.find("/blockstates/", s1) == s1) {
            const std::size_t start = s1 + 13;
            if (start >= sv.size() - 5) continue;
            const std::string bid = ns + ":" + std::string(sv.substr(start, sv.size() - 5 - start));
            if (!contains_ci(bid, filter)) continue;

            BlockSummary bs{};
            bs.id = bid;
            if (auto txt = vfs.read_string(p, 1024ULL * 1024ULL)) {
                const auto j = nlohmann::json::parse(txt.value(), nullptr, false);
                if (j.is_object()) {
                    if (j.contains("variants") && j["variants"].is_object()) {
                        for (auto it = j["variants"].begin(); it != j["variants"].end(); ++it) {
                            const std::string& k = it.key();
                            std::size_t pos = 0;
                            while (pos < k.size()) {
                                std::size_t c = k.find(',', pos);
                                if (c == std::string::npos) c = k.size();
                                const std::size_t eq = k.find('=', pos);
                                if (eq != std::string::npos && eq < c) {
                                    bs.properties.insert(k.substr(pos, eq - pos));
                                }
                                pos = (c < k.size()) ? (c + 1) : k.size();
                            }
                            auto collect_model = [&](const nlohmann::json& v) {
                                if (v.is_object() && v.contains("model") && v["model"].is_string()) {
                                    bs.models.insert(v["model"].get<std::string>());
                                }
                            };
                            if (it.value().is_array()) {
                                for (const auto& elem : it.value()) collect_model(elem);
                            } else {
                                collect_model(it.value());
                            }
                        }
                    } else if (j.contains("multipart") && j["multipart"].is_array()) {
                        for (const auto& mp : j["multipart"]) {
                            if (!mp.is_object()) continue;
                            if (mp.contains("when") && mp["when"].is_object()) {
                                for (auto wit = mp["when"].begin(); wit != mp["when"].end(); ++wit) {
                                    if (wit.key() != "OR" && wit.key() != "AND") {
                                        bs.properties.insert(wit.key());
                                    }
                                }
                            }
                            if (mp.contains("apply")) {
                                const auto& ap = mp["apply"];
                                if (ap.is_object() && ap.contains("model") && ap["model"].is_string()) {
                                    bs.models.insert(ap["model"].get<std::string>());
                                } else if (ap.is_array() && !ap.empty() && ap[0].is_object() &&
                                           ap[0].contains("model") && ap[0]["model"].is_string()) {
                                    bs.models.insert(ap[0]["model"].get<std::string>());
                                }
                            }
                        }
                    }
                }
            }
            blocks.push_back(std::move(bs));
            continue;
        }

        if (sv.find("/models/block/", s1) == s1) {
            if (auto txt = vfs.read_string(p, 512ULL * 1024ULL)) {
                const auto j = nlohmann::json::parse(txt.value(), nullptr, false);
                if (j.is_object() && j.contains("loader") && j["loader"].is_string()) {
                    custom_loaders[j["loader"].get<std::string>()] += 1;
                }
            }
        }
    }

    // 2. Scan block textures & flag connected/spritesheet PNGs
    struct TexSheetInfo {
        std::string tex_id;
        int w = 0;
        int h = 0;
        std::string hint;
    };
    std::vector<TexSheetInfo> sheet_textures;
    std::vector<std::string> regular_textures;

    for (const auto& p : vfs.list_paths("assets/", ".png")) {
        const std::string_view sv(p);
        const std::size_t tpos = sv.find("/textures/block/");
        if (tpos == std::string_view::npos || tpos <= 7) continue;
        const std::string ns(sv.substr(7, tpos - 7));
        const std::string rel(sv.substr(tpos + 10, sv.size() - 4 - (tpos + 10))); // "block/..."
        const std::string tex_id = ns + ":" + rel;
        if (!contains_ci(tex_id, filter)) continue;

        int w = 0, h = 0;
        if (auto bytes = vfs.read_bytes(p, 256ULL * 1024ULL)) {
            (void)read_png_dimensions(bytes.value(), w, h);
        }

        std::string mcmeta_hint;
        if (vfs.exists(p + ".mcmeta")) {
            if (auto mtxt = vfs.read_string(p + ".mcmeta", 64ULL * 1024ULL)) {
                const auto mj = nlohmann::json::parse(mtxt.value(), nullptr, false);
                if (mj.is_object()) {
                    if (mj.contains("fusion") && mj["fusion"].is_object()) {
                        const std::string ft = mj["fusion"].value("type", std::string{"connecting"});
                        const std::string fl = mj["fusion"].value("layout", std::string{});
                        mcmeta_hint = "fusion:" + ft + (fl.empty() ? "" : ("/" + fl));
                    } else if (mj.contains("ctm") && mj["ctm"].is_object()) {
                        mcmeta_hint = "ctm:" + mj["ctm"].value("type", std::string{"ctm"});
                    }
                }
            }
        }

        const std::string hint = classify_sheet_hint(w, h, tex_id, mcmeta_hint);
        if (!hint.empty() || tex_id.find("connected") != std::string::npos ||
            tex_id.find("ctm") != std::string::npos || tex_id.find("vault") != std::string::npos) {
            sheet_textures.push_back({tex_id, w, h, hint.empty() ? "connected_candidate" : hint});
        } else {
            regular_textures.push_back(tex_id);
        }
    }

    if (json_mode) {
        nlohmann::json out = {
            {"mod", mod_meta},
            {"namespaces", std::vector<std::string>(namespaces.begin(), namespaces.end())},
            {"total_blocks", blocks.size()},
            {"athena_ctm_blocks", athena_blocks},
            {"custom_model_loaders", custom_loaders},
            {"connected_or_sheet_textures_total", sheet_textures.size()},
            {"regular_block_textures_total", regular_textures.size()},
        };
        nlohmann::json barr = nlohmann::json::array();
        for (std::size_t i = 0; i < std::min(blocks.size(), limit); ++i) {
            barr.push_back({
                {"id", blocks[i].id},
                {"properties", std::vector<std::string>(blocks[i].properties.begin(), blocks[i].properties.end())},
                {"models", std::vector<std::string>(blocks[i].models.begin(), blocks[i].models.end())},
            });
        }
        out["blocks"] = std::move(barr);
        nlohmann::json sarr = nlohmann::json::array();
        for (std::size_t i = 0; i < std::min(sheet_textures.size(), limit); ++i) {
            sarr.push_back({
                {"texture", sheet_textures[i].tex_id},
                {"width", sheet_textures[i].w},
                {"height", sheet_textures[i].h},
                {"hint", sheet_textures[i].hint},
            });
        }
        out["connected_or_sheet_textures"] = std::move(sarr);
        std::cout << dump_json_safe(out) << '\n';
        return 0;
    }

    // Human & LLM-ready Markdown report (ready to paste with docs/MMEP_LUA_SKILL.md)
    std::cout << "# MMEP Mod Inspection Report\n";
    std::cout << "- File: `" << io::path_to_utf8(mod_path.filename()) << "`\n";
    if (mod_meta.contains("mod_id")) {
        std::cout << "- Mod ID: `" << mod_meta["mod_id"].get<std::string>() << "`";
        if (mod_meta.contains("version")) std::cout << " (v" << mod_meta["version"].get<std::string>() << ")";
        std::cout << "\n";
    }
    std::cout << "- Namespaces: ";
    bool first_ns = true;
    for (const auto& ns : namespaces) {
        if (!first_ns) std::cout << ", ";
        std::cout << "`" << ns << "`";
        first_ns = false;
    }
    std::cout << "\n";
    std::cout << "- Blockstates matched: " << blocks.size()
              << " | Athena CTM: " << athena_blocks.size()
              << " | Connected/Sheet PNGs: " << sheet_textures.size()
              << " | Regular block PNGs: " << regular_textures.size() << "\n";

    if (!custom_loaders.empty()) {
        std::cout << "\n## Custom Model Loaders\n";
        for (const auto& [ld, cnt] : custom_loaders) {
            std::cout << "- `" << ld << "` (" << cnt << " models)\n";
        }
    }

    if (!athena_blocks.empty()) {
        std::cout << "\n## Athena CTM Blockstates (natively supported by MMEP)\n";
        for (std::size_t i = 0; i < std::min(athena_blocks.size(), limit); ++i) {
            std::cout << "- `" << athena_blocks[i] << "`\n";
        }
        if (athena_blocks.size() > limit) {
            std::cout << "- ...and " << (athena_blocks.size() - limit) << " more\n";
        }
    }

    if (!sheet_textures.empty()) {
        std::cout << "\n## Connected / Spritesheet Block Textures\n";
        for (std::size_t i = 0; i < std::min(sheet_textures.size(), limit); ++i) {
            const auto& t = sheet_textures[i];
            std::cout << "- `" << t.tex_id << "` (" << t.w << "x" << t.h << ") -> " << t.hint << "\n";
        }
        if (sheet_textures.size() > limit) {
            std::cout << "- ...and " << (sheet_textures.size() - limit) << " more (use --filter or --limit)\n";
        }
    }

    std::cout << "\n## Blockstates (" << std::min(blocks.size(), limit) << " of " << blocks.size() << ")\n";
    for (std::size_t i = 0; i < std::min(blocks.size(), limit); ++i) {
        const auto& b = blocks[i];
        std::cout << "- `" << b.id << "`";
        if (!b.properties.empty()) {
            std::cout << " props=[";
            bool fp = true;
            for (const auto& pr : b.properties) {
                if (!fp) std::cout << ",";
                std::cout << pr;
                fp = false;
            }
            std::cout << "]";
        }
        if (!b.models.empty()) {
            std::cout << " model=`" << *b.models.begin() << "`";
            if (b.models.size() > 1) std::cout << " (+" << (b.models.size() - 1) << ")";
        }
        std::cout << "\n";
    }
    if (blocks.size() > limit) {
        std::cout << "- ...and " << (blocks.size() - limit) << " more (pass `--filter <substr>` or `--limit N`)\n";
    }
    return 0;
}

} // namespace mmep::cli
