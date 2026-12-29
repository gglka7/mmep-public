// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include <map>
#include <unordered_set>
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <mutex>
#include <utility>

namespace mmep::assets {
namespace {

struct OverlayRule {
    std::string directory;
    int min_format = 0;
    int max_format = std::numeric_limits<int>::max();
};

// Safe linear-time pattern matcher for pack.mcmeta filter.block rules (immune to std::regex ReDoS).
// Supports basic anchors (^ / $), wildcards (.* / .+ / * / .), and escaped literals (\.).
struct SimplePattern {
    std::string raw;
    bool anchor_start = false;
    bool anchor_end = false;
    // Normalized wildcard tokens: '*' = 0+ any chars, '?' = 1 any char, else literal char
    std::string glob;
    bool valid = false;

    static SimplePattern compile(std::string_view expr) {
        SimplePattern p;
        if (expr.empty() || expr.size() > 256) {
            return p;
        }
        p.raw = std::string(expr);
        std::size_t i = 0;
        std::size_t end = expr.size();
        if (i < end && expr[i] == '^') {
            p.anchor_start = true;
            ++i;
        }
        if (end > i && expr[end - 1] == '$' && (end - 1 == i || expr[end - 2] != '\\')) {
            p.anchor_end = true;
            --end;
        }
        std::string g;
        g.reserve(end - i + 4);
        if (!p.anchor_start) g.push_back('*');
        for (; i < end; ++i) {
            const char c = expr[i];
            if (c == '\\' && i + 1 < end) {
                const char next = expr[++i];
                // Keep literal escaped marker using 0x01 escape byte in glob
                g.push_back('\x01');
                g.push_back(next);
            } else if (c == '.' && i + 1 < end && expr[i + 1] == '*') {
                if (g.empty() || g.back() != '*') g.push_back('*');
                ++i;
            } else if (c == '.' && i + 1 < end && expr[i + 1] == '+') {
                g.push_back('?');
                if (g.empty() || g.back() != '*') g.push_back('*');
                ++i;
            } else if (c == '.') {
                g.push_back('?');
            } else if (c == '*') {
                if (g.empty() || g.back() != '*') g.push_back('*');
            } else {
                g.push_back('\x01');
                g.push_back(c);
            }
        }
        if (!p.anchor_end && (g.empty() || g.back() != '*')) {
            g.push_back('*');
        }
        p.glob = std::move(g);
        p.valid = true;
        return p;
    }

    [[nodiscard]] bool matches(std::string_view text) const noexcept {
        if (!valid) return false;
        // O(N) iterative two-pointer glob matcher with single star backtrack (guaranteed linear time!)
        std::size_t ti = 0;
        std::size_t pi = 0;
        std::size_t star_pi = std::string::npos;
        std::size_t star_ti = 0;
        const std::size_t tn = text.size();
        const std::size_t pn = glob.size();

        while (ti < tn) {
            if (pi < pn && glob[pi] == '*') {
                star_pi = pi++;
                star_ti = ti;
            } else if (pi < pn && glob[pi] == '?') {
                ++pi;
                ++ti;
            } else if (pi + 1 < pn && glob[pi] == '\x01' && glob[pi + 1] == text[ti]) {
                pi += 2;
                ++ti;
            } else if (star_pi != std::string::npos) {
                pi = star_pi + 1;
                ti = ++star_ti;
            } else {
                return false;
            }
        }
        while (pi < pn && glob[pi] == '*') {
            ++pi;
        }
        return pi == pn;
    }
};

struct FilterRule {
    std::optional<SimplePattern> namespace_pattern;
    std::optional<SimplePattern> path_pattern;
};

std::optional<int> extract_major_format(const nlohmann::json& j) {
    if (j.is_number_integer()) {
        return j.get<int>();
    }
    if (j.is_array() && !j.empty() && j[0].is_number_integer()) {
        return j[0].get<int>();
    }
    return std::nullopt;
}

bool parse_overlay_range(const nlohmann::json& entry, int& out_min, int& out_max) {
    if (entry.contains("formats")) {
        const auto& f = entry["formats"];
        if (f.is_number_integer()) {
            out_min = out_max = f.get<int>();
            return true;
        }
        if (f.is_array() && f.size() >= 2 && f[0].is_number_integer() && f[1].is_number_integer()) {
            out_min = f[0].get<int>();
            out_max = f[1].get<int>();
            return true;
        }
        if (f.is_object()) {
            out_min = 0;
            out_max = std::numeric_limits<int>::max();
            if (f.contains("min_inclusive") && f["min_inclusive"].is_number_integer()) {
                out_min = static_cast<int>(std::clamp<std::int64_t>(
                    f["min_inclusive"].get<std::int64_t>(),
                    std::numeric_limits<int>::min(),
                    std::numeric_limits<int>::max()));
            }
            if (f.contains("max_inclusive") && f["max_inclusive"].is_number_integer()) {
                out_max = static_cast<int>(std::clamp<std::int64_t>(
                    f["max_inclusive"].get<std::int64_t>(),
                    std::numeric_limits<int>::min(),
                    std::numeric_limits<int>::max()));
            }
            return true;
        }
    }

    if (entry.contains("min_format") || entry.contains("max_format")) {
        out_min = 0;
        out_max = std::numeric_limits<int>::max();
        if (entry.contains("min_format")) {
            if (auto v = extract_major_format(entry["min_format"])) {
                out_min = *v;
            }
        }
        if (entry.contains("max_format")) {
            if (auto v = extract_major_format(entry["max_format"])) {
                out_max = *v;
            }
        }
        return true;
    }

    return false;
}

void parse_pack_mcmeta(
    const std::string& json_text,
    std::vector<OverlayRule>& overlays,
    std::vector<FilterRule>& filters) {
    constexpr std::size_t kMaxOverlays = 64;
    constexpr std::size_t kMaxFilters = 256;
    try {
        const auto j = nlohmann::json::parse(json_text);

        if (j.contains("overlays") && j["overlays"].is_object() &&
            j["overlays"].contains("entries") && j["overlays"]["entries"].is_array()) {
            std::unordered_set<std::string> seen_dirs;
            for (const auto& entry : j["overlays"]["entries"]) {
                if (overlays.size() >= kMaxOverlays) {
                    break;
                }
                if (!entry.is_object() || !entry.contains("directory") || !entry["directory"].is_string()) {
                    continue;
                }
                const auto norm_dir = normalize_vfs_path(entry["directory"].get<std::string>());
                if (!norm_dir || !seen_dirs.insert(*norm_dir).second) {
                    continue;
                }
                OverlayRule rule;
                rule.directory = *norm_dir;
                if (parse_overlay_range(entry, rule.min_format, rule.max_format)) {
                    overlays.push_back(std::move(rule));
                }
            }
        }

        if (j.contains("filter") && j["filter"].is_object() &&
            j["filter"].contains("block") && j["filter"]["block"].is_array()) {
            for (const auto& entry : j["filter"]["block"]) {
                if (filters.size() >= kMaxFilters) {
                    break;
                }
                if (!entry.is_object()) {
                    continue;
                }
                FilterRule rule;
                if (entry.contains("namespace") && entry["namespace"].is_string()) {
                    auto pat = SimplePattern::compile(entry["namespace"].get<std::string>());
                    if (pat.valid) rule.namespace_pattern = std::move(pat);
                }
                if (entry.contains("path") && entry["path"].is_string()) {
                    auto pat = SimplePattern::compile(entry["path"].get<std::string>());
                    if (pat.valid) rule.path_pattern = std::move(pat);
                }
                if (rule.namespace_pattern || rule.path_pattern) {
                    filters.push_back(std::move(rule));
                }
            }
        }
    } catch (...) {
        // Ignore malformed pack.mcmeta
    }
}

bool matches_filter_rule(std::string_view vfs_path, const FilterRule& rule) {
    // Expected structure: "assets/<ns>/<rel_path>" or "data/<ns>/<rel_path>"
    std::string_view rest = vfs_path;
    if (rest.starts_with("assets/")) {
        rest.remove_prefix(7);
    } else if (rest.starts_with("data/")) {
        rest.remove_prefix(5);
    } else {
        return false;
    }

    const auto slash = rest.find('/');
    if (slash == std::string_view::npos) {
        return false;
    }
    const std::string_view ns = rest.substr(0, slash);
    const std::string_view rel = rest.substr(slash + 1);

    if (rule.namespace_pattern && !rule.namespace_pattern->matches(ns)) {
        return false;
    }
    if (rule.path_pattern && !rule.path_pattern->matches(rel)) {
        return false;
    }
    return true;
}

} // namespace

std::optional<std::string> normalize_vfs_path(std::string_view raw_path) {
    if (raw_path.empty() || raw_path.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }
    if (raw_path.front() == '/' || raw_path.front() == '\\') {
        return std::nullopt;
    }
    if (raw_path.size() >= 2 && raw_path[1] == ':') {
        return std::nullopt; // Reject Windows drive paths
    }
    if (raw_path.back() == '/' || raw_path.back() == '\\') {
        return std::nullopt; // Directory entry, not a file
    }

    std::string out;
    out.reserve(raw_path.size());

    std::size_t pos = 0;
    while (pos < raw_path.size()) {
        std::size_t end = raw_path.find_first_of("/\\", pos);
        if (end == std::string_view::npos) {
            end = raw_path.size();
        }
        const std::string_view seg = raw_path.substr(pos, end - pos);
        pos = (end < raw_path.size()) ? end + 1 : end;

        if (seg.empty() || seg == ".") {
            continue;
        }
        if (seg == "..") {
            return std::nullopt; // Zip-slip guard
        }
        if (!out.empty()) {
            out.push_back('/');
        }
        out.append(seg);
    }

    if (out.empty()) {
        return std::nullopt;
    }
    return out;
}

std::string resource_location_to_vfs_path(
    std::string_view location,
    std::string_view root_dir,
    std::string_view category,
    std::string_view extension) {
    std::string_view ns = "minecraft";
    std::string_view path = location;

    if (const auto colon = location.find(':'); colon != std::string_view::npos) {
        ns = location.substr(0, colon);
        path = location.substr(colon + 1);
    }

    std::string out;
    out.reserve(root_dir.size() + ns.size() + category.size() + path.size() + extension.size() + 4);
    out.append(root_dir);
    out.push_back('/');
    out.append(ns);
    out.push_back('/');
    if (!category.empty()) {
        out.append(category);
        out.push_back('/');
    }
    out.append(path);
    out.append(extension);
    return out;
}

struct AssetVfs::SourceEntry {
    SourceDescriptor desc;
    std::uint64_t insertion_seq = 0;
    bool is_directory = false;

    mutable std::mutex zip_mutex;
    std::optional<io::ZipArchive> zip;

    // Normalized paths -> exact raw path inside ZIP or relative filesystem path
    std::vector<std::pair<std::string, std::string>> entries;
    std::vector<OverlayRule> overlays;
    std::vector<FilterRule> filters;

    io::Result<std::vector<std::uint8_t>> read_raw(
        const std::string& actual_path,
        std::size_t max_bytes) const {
        if (is_directory) {
            return io::read_file_bytes(desc.path / io::path_from_utf8(actual_path), max_bytes);
        }
        std::lock_guard lock(zip_mutex);
        if (!zip.has_value()) {
            return io::make_error("ZIP archive not initialized for source: " + desc.id);
        }
        return zip->read_entry(actual_path, max_bytes);
    }
};

AssetVfs::AssetVfs() {
    static std::atomic<std::uint64_t> s_next_vfs_id{1};
    instance_id_ = s_next_vfs_id.fetch_add(1, std::memory_order_relaxed);
}
AssetVfs::~AssetVfs() = default;

void AssetVfs::set_target_pack_format(int pack_format) {
    std::unique_lock lock(mutex_);
    if (target_pack_format_.load(std::memory_order_relaxed) == pack_format) {
        return;
    }
    target_pack_format_.store(pack_format, std::memory_order_release);
    rebuild_index_locked();
}

io::Result<bool> AssetVfs::add_path_source(SourceDescriptor desc) {
    std::error_code ec;
    const bool is_dir = std::filesystem::is_directory(desc.path, ec);
    if (ec) {
        return io::make_error("Cannot inspect asset source: " + io::path_to_utf8(desc.path) + " (" + ec.message() + ")");
    }

    auto src = std::make_shared<SourceEntry>();
    src->desc = std::move(desc);
    src->is_directory = is_dir;

    if (is_dir) {
        std::error_code can_ec;
        const auto root_canon = std::filesystem::weakly_canonical(src->desc.path, can_ec);
        auto is_within_root = [&](const std::filesystem::path& target) -> bool {
            if (can_ec || root_canon.empty()) {
                return false; // Fail-closed if root cannot be canonicalized
            }
            std::error_code tec;
            const auto t_canon = std::filesystem::weakly_canonical(target, tec);
            if (tec || t_canon.empty()) {
                return false;
            }
            const auto rel_c = std::filesystem::relative(t_canon, root_canon, tec);
            if (tec || rel_c.empty() || rel_c.is_absolute()) {
                return false;
            }
            const std::string first = io::path_to_utf8(*rel_c.begin());
            return first != "..";
        };

        std::error_code it_ec;
        auto it = std::filesystem::recursive_directory_iterator(
            src->desc.path,
            std::filesystem::directory_options::skip_permission_denied,
            it_ec);
        const auto end = std::filesystem::recursive_directory_iterator();
        for (; !it_ec && it != end; it.increment(it_ec)) {
            std::error_code fec;
            const bool is_sym = it->is_symlink(fec);
            if (!fec && is_sym && !is_within_root(it->path())) {
                continue;
            }
            if (!it->is_regular_file(fec) || fec) {
                continue;
            }
            const auto rel = std::filesystem::relative(it->path(), src->desc.path, fec);
            if (fec) {
                continue;
            }
            std::string rel_str = io::path_to_utf8(rel);
            std::replace(rel_str.begin(), rel_str.end(), '\\', '/');
            if (auto norm = normalize_vfs_path(rel_str)) {
                src->entries.emplace_back(std::move(*norm), rel_str);
            }
        }
        const auto mcmeta_path = src->desc.path / "pack.mcmeta";
        if (std::filesystem::is_regular_file(mcmeta_path, ec) && !ec && is_within_root(mcmeta_path)) {
            if (auto bytes = io::read_file_bytes(mcmeta_path, 4ULL * 1024ULL * 1024ULL)) {
                std::string text(
                    reinterpret_cast<const char*>(bytes.value().data()),
                    bytes.value().size());
                parse_pack_mcmeta(text, src->overlays, src->filters);
            }
        }
    } else {
        auto zip_res = io::ZipArchive::open_file(src->desc.path);
        if (!zip_res) {
            return zip_res.error();
        }
        auto names = zip_res.value().list_entries();
        src->entries.reserve(names.size());
        for (const auto& raw_name : names) {
            if (auto norm = normalize_vfs_path(raw_name)) {
                src->entries.emplace_back(std::move(*norm), raw_name);
            }
        }
        if (zip_res.value().contains("pack.mcmeta")) {
            if (auto text = zip_res.value().read_entry_string("pack.mcmeta", 4ULL * 1024ULL * 1024ULL)) {
                parse_pack_mcmeta(text.value(), src->overlays, src->filters);
            }
        }

        // Extract nested Jar-in-Jar assets (Fabric META-INF/jars + Forge/NeoForge META-INF/jarjar)
        // with strict safety caps; skips pure-code libraries with no assets/ entries.
        std::vector<std::shared_ptr<SourceEntry>> nested_sources;
        if (src->desc.layer == SourceLayer::Mod) {
            constexpr std::size_t kMaxNestedJars = 16;
            constexpr std::size_t kMaxNestedCandidates = 64;
            constexpr std::size_t kMaxNestedJarBytes = 16ULL * 1024ULL * 1024ULL;
            constexpr std::size_t kMaxTotalNestedBytes = 32ULL * 1024ULL * 1024ULL;
            std::vector<std::pair<std::string, std::string>> candidate_jars; // {raw_name, norm_name}
            std::unordered_set<std::string> seen_nested;
            auto add_unique_nested = [&](const std::string& raw) {
                if (candidate_jars.size() >= kMaxNestedCandidates) {
                    return;
                }
                if (auto norm = normalize_vfs_path(raw)) {
                    if (norm->ends_with(".jar") && seen_nested.insert(*norm).second) {
                        candidate_jars.emplace_back(raw, std::move(*norm));
                    }
                }
            };
            if (zip_res.value().contains("fabric.mod.json")) {
                if (auto fmj = zip_res.value().read_entry_string("fabric.mod.json", 2ULL * 1024ULL * 1024ULL)) {
                    try {
                        const auto fj = nlohmann::json::parse(fmj.value());
                        if (fj.contains("jars") && fj["jars"].is_array()) {
                            for (const auto& item : fj["jars"]) {
                                if (item.is_object() && item.contains("file") && item["file"].is_string()) {
                                    add_unique_nested(item["file"].get<std::string>());
                                }
                            }
                        }
                    } catch (...) {}
                }
            }
            if (zip_res.value().contains("META-INF/jarjar/metadata.json")) {
                if (auto mm = zip_res.value().read_entry_string("META-INF/jarjar/metadata.json", 2ULL * 1024ULL * 1024ULL)) {
                    try {
                        const auto mj = nlohmann::json::parse(mm.value());
                        if (mj.contains("jars") && mj["jars"].is_array()) {
                            for (const auto& item : mj["jars"]) {
                                if (item.is_object() && item.contains("path") && item["path"].is_string()) {
                                    add_unique_nested(item["path"].get<std::string>());
                                }
                            }
                        }
                    } catch (...) {}
                }
            }
            std::size_t total_decompressed_bytes = 0;
            int nested_idx = 0;
            for (const auto& [raw_npath, norm_npath] : candidate_jars) {
                if (nested_sources.size() >= kMaxNestedJars || total_decompressed_bytes >= kMaxTotalNestedBytes) {
                    break;
                }
                const std::string* entry_to_read = nullptr;
                if (zip_res.value().contains(raw_npath)) {
                    entry_to_read = &raw_npath;
                } else if (zip_res.value().contains(norm_npath)) {
                    entry_to_read = &norm_npath;
                }
                if (entry_to_read == nullptr) continue;
                const std::size_t remaining_budget = kMaxTotalNestedBytes - total_decompressed_bytes;
                const std::size_t entry_cap = std::min(kMaxNestedJarBytes, remaining_budget);
                auto nbytes = zip_res.value().read_entry(*entry_to_read, entry_cap);
                if (!nbytes || nbytes.value().empty()) continue;
                // Account decompressed bytes BEFORE checking has_assets so non-asset nested JARs
                // cannot bypass the 32 MiB decompression bomb limit!
                total_decompressed_bytes += nbytes.value().size();
                auto nzip = io::ZipArchive::open_memory(nbytes.value());
                if (!nzip) continue;
                auto nlist = nzip.value().list_entries();
                bool has_assets = false;
                for (const auto& e : nlist) {
                    if (e.starts_with("assets/")) {
                        has_assets = true;
                        break;
                    }
                }
                if (!has_assets) continue;
                auto nsrc = std::make_shared<SourceEntry>();
                nsrc->desc.id = src->desc.id + "::jij:" + std::to_string(nested_idx++);
                nsrc->desc.display_name = src->desc.display_name + " [" + raw_npath + "]";
                nsrc->desc.layer = SourceLayer::Mod;
                nsrc->desc.enabled = src->desc.enabled;
                nsrc->desc.order_in_layer = src->desc.order_in_layer;
                nsrc->is_directory = false;
                nsrc->entries.reserve(nlist.size());
                for (const auto& e : nlist) {
                    if (auto norm = normalize_vfs_path(e)) {
                        nsrc->entries.emplace_back(std::move(*norm), e);
                    }
                }
                nsrc->zip = std::move(nzip.value());
                nested_sources.push_back(std::move(nsrc));
            }
        }
        src->zip = std::move(zip_res.value());

        std::unique_lock lock(mutex_);
        // Replace existing source (and any previous nested Jar-in-Jar children)
        const std::string jij_prefix = src->desc.id + "::jij:";
        std::erase_if(sources_, [&](const auto& existing) {
            return existing->desc.id == src->desc.id ||
                   existing->desc.id.starts_with(jij_prefix);
        });
        // Mount nested jars FIRST (lower monotonic insertion_seq) so parent mod overrides child!
        for (auto& nsrc : nested_sources) {
            nsrc->insertion_seq = next_insertion_seq_++;
            sources_.push_back(std::move(nsrc));
        }
        src->insertion_seq = next_insertion_seq_++;
        sources_.push_back(std::move(src));
        rebuild_index_locked();
        return true;
    }

    std::unique_lock lock(mutex_);
    const std::string jij_prefix = src->desc.id + "::jij:";
    std::erase_if(sources_, [&](const auto& existing) {
        return existing->desc.id == src->desc.id ||
               existing->desc.id.starts_with(jij_prefix);
    });
    src->insertion_seq = next_insertion_seq_++;
    sources_.push_back(std::move(src));
    rebuild_index_locked();
    return true;
}

io::Result<bool> AssetVfs::add_memory_zip_source(
    SourceDescriptor desc,
    std::span<const std::uint8_t> zip_bytes) {
    auto zip_res = io::ZipArchive::open_memory(zip_bytes);
    if (!zip_res) {
        return zip_res.error();
    }

    auto src = std::make_shared<SourceEntry>();
    src->desc = std::move(desc);
    src->is_directory = false;

    auto names = zip_res.value().list_entries();
    src->entries.reserve(names.size());
    for (const auto& raw_name : names) {
        if (auto norm = normalize_vfs_path(raw_name)) {
            src->entries.emplace_back(std::move(*norm), raw_name);
        }
    }
    if (zip_res.value().contains("pack.mcmeta")) {
        if (auto text = zip_res.value().read_entry_string("pack.mcmeta", 4ULL * 1024ULL * 1024ULL)) {
            parse_pack_mcmeta(text.value(), src->overlays, src->filters);
        }
    }
    src->zip = std::move(zip_res.value());

    std::unique_lock lock(mutex_);
    const std::string jij_prefix = src->desc.id + "::jij:";
    std::erase_if(sources_, [&](const auto& existing) {
        return existing->desc.id == src->desc.id ||
               existing->desc.id.starts_with(jij_prefix);
    });
    src->insertion_seq = next_insertion_seq_++;
    sources_.push_back(std::move(src));
    rebuild_index_locked();
    return true;
}

bool AssetVfs::set_source_enabled(std::string_view source_id, bool enabled) {
    std::unique_lock lock(mutex_);
    const std::string jij_prefix = std::string(source_id) + "::jij:";
    bool found = false;
    bool changed = false;
    for (auto& src : sources_) {
        if (src->desc.id == source_id || src->desc.id.starts_with(jij_prefix)) {
            found = true;
            if (src->desc.enabled != enabled) {
                src->desc.enabled = enabled;
                changed = true;
            }
        }
    }
    if (changed) {
        rebuild_index_locked();
    }
    return found;
}

bool AssetVfs::remove_source(std::string_view source_id) {
    std::unique_lock lock(mutex_);
    const std::string jij_prefix = std::string(source_id) + "::jij:";
    const auto prev = sources_.size();
    std::erase_if(sources_, [&](const auto& src) {
        return src->desc.id == source_id || src->desc.id.starts_with(jij_prefix);
    });
    if (sources_.size() != prev) {
        rebuild_index_locked();
        return true;
    }
    return false;
}

std::vector<SourceDescriptor> AssetVfs::list_sources() const {
    std::shared_lock lock(mutex_);
    std::vector<SourceDescriptor> out;
    out.reserve(sources_.size());
    for (const auto& src : sources_) {
        out.push_back(src->desc);
    }
    return out;
}

std::size_t AssetVfs::indexed_file_count() const {
    std::shared_lock lock(mutex_);
    return active_index_.size();
}

void AssetVfs::rebuild_index_locked() {
    active_index_.clear();
    revision_.fetch_add(1, std::memory_order_release);

    std::vector<std::shared_ptr<SourceEntry>> ordered;
    ordered.reserve(sources_.size());
    for (const auto& src : sources_) {
        if (src->desc.enabled) {
            ordered.push_back(src);
        }
    }

    // Lowest priority first so higher layers overwrite cleanly
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        if (a->desc.layer != b->desc.layer) {
            return static_cast<int>(a->desc.layer) < static_cast<int>(b->desc.layer);
        }
        if (a->desc.order_in_layer != b->desc.order_in_layer) {
            return a->desc.order_in_layer < b->desc.order_in_layer;
        }
        return a->insertion_seq < b->insertion_seq;
    });

    for (const auto& src : ordered) {
        // 1. Apply pack.mcmeta filter.block rules to hide files from lower layers
        if (!src->filters.empty()) {
            for (auto it = active_index_.begin(); it != active_index_.end();) {
                bool blocked = false;
                for (const auto& frule : src->filters) {
                    if (matches_filter_rule(it->first, frule)) {
                        blocked = true;
                        break;
                    }
                }
                if (blocked) {
                    it = active_index_.erase(it);
                } else {
                    ++it;
                }
            }
        }

        // 2. Register base files of this source
        for (const auto& [norm_path, raw_path] : src->entries) {
            active_index_.insert_or_assign(norm_path, ResolvedRef{src, raw_path});
        }

        // 3. Apply matching pack.mcmeta overlays for target_pack_format_
        for (const auto& overlay : src->overlays) {
            if (target_pack_format_ < overlay.min_format || target_pack_format_ > overlay.max_format) {
                continue;
            }
            const std::string prefix = overlay.directory + "/";
            for (const auto& [norm_path, raw_path] : src->entries) {
                if (!norm_path.starts_with(prefix)) {
                    continue;
                }
                const std::string mapped = norm_path.substr(prefix.size());
                if (!mapped.empty()) {
                    active_index_.insert_or_assign(mapped, ResolvedRef{src, raw_path});
                }
            }
        }
    }
}

bool AssetVfs::exists(std::string_view vfs_path) const {
    const auto norm = normalize_vfs_path(vfs_path);
    if (!norm) {
        return false;
    }
    std::shared_lock lock(mutex_);
    return active_index_.contains(*norm);
}

std::optional<std::string> AssetVfs::resolve_owner_source(std::string_view vfs_path) const {
    const auto norm = normalize_vfs_path(vfs_path);
    if (!norm) {
        return std::nullopt;
    }
    std::shared_lock lock(mutex_);
    if (auto it = active_index_.find(*norm); it != active_index_.end() && it->second.source) {
        return it->second.source->desc.id;
    }
    return std::nullopt;
}

io::Result<std::vector<std::uint8_t>> AssetVfs::read_bytes(
    std::string_view vfs_path,
    std::size_t max_bytes) const {
    const auto norm = normalize_vfs_path(vfs_path);
    if (!norm) {
        return io::make_error("Invalid VFS path: " + std::string(vfs_path));
    }

    std::shared_ptr<const SourceEntry> owner;
    std::string actual_path;
    {
        std::shared_lock lock(mutex_);
        auto it = active_index_.find(*norm);
        if (it == active_index_.end() || !it->second.source) {
            return io::make_error("Asset not found in VFS: " + *norm);
        }
        owner = it->second.source;
        actual_path = it->second.actual_entry_path;
    }

    return owner->read_raw(actual_path, max_bytes);
}

io::Result<std::string> AssetVfs::read_string(
    std::string_view vfs_path,
    std::size_t max_bytes) const {
    auto bytes = read_bytes(vfs_path, max_bytes);
    if (!bytes) {
        return bytes.error();
    }
    return std::string(
        reinterpret_cast<const char*>(bytes.value().data()),
        bytes.value().size());
}

std::vector<std::pair<std::string, std::string>> AssetVfs::read_all_strings(
    std::string_view vfs_path,
    std::size_t max_bytes) const {
    std::vector<std::pair<std::string, std::string>> out;
    const auto norm = normalize_vfs_path(vfs_path);
    if (!norm) {
        return out;
    }

    struct LayerMatch {
        std::shared_ptr<const SourceEntry> source;
        std::string actual_path;
    };
    std::vector<LayerMatch> matches;
    {
        std::shared_lock lock(mutex_);
        std::vector<std::shared_ptr<SourceEntry>> ordered;
        ordered.reserve(sources_.size());
        for (const auto& src : sources_) {
            if (src && src->desc.enabled) {
                ordered.push_back(src);
            }
        }
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            if (a->desc.layer != b->desc.layer) {
                return static_cast<int>(a->desc.layer) < static_cast<int>(b->desc.layer);
            }
            if (a->desc.order_in_layer != b->desc.order_in_layer) {
                return a->desc.order_in_layer < b->desc.order_in_layer;
            }
            return a->insertion_seq < b->insertion_seq;
        });

        for (const auto& src : ordered) {
            std::optional<std::string> resolved_raw;
            for (const auto& [entry_norm, entry_raw] : src->entries) {
                if (entry_norm == *norm) {
                    resolved_raw = entry_raw;
                    break;
                }
            }
            for (const auto& overlay : src->overlays) {
                if (target_pack_format_ < overlay.min_format || target_pack_format_ > overlay.max_format) {
                    continue;
                }
                const std::string target_ov = overlay.directory + "/" + *norm;
                for (const auto& [entry_norm, entry_raw] : src->entries) {
                    if (entry_norm == target_ov) {
                        resolved_raw = entry_raw;
                        break;
                    }
                }
            }
            if (resolved_raw.has_value()) {
                matches.push_back(LayerMatch{src, std::move(*resolved_raw)});
            }
        }
    }

    for (const auto& m : matches) {
        if (auto bytes = m.source->read_raw(m.actual_path, max_bytes)) {
            out.emplace_back(
                m.source->desc.id,
                std::string(
                    reinterpret_cast<const char*>(bytes.value().data()),
                    bytes.value().size()));
        }
    }
    return out;
}

std::vector<AssetVfs::LayeredDocument> AssetVfs::read_all_adapter_documents(
    std::size_t max_bytes) const {
    struct PendingRead {
        std::shared_ptr<const SourceEntry> source;
        std::string vfs_path;
        std::string actual_path;
    };
    std::vector<PendingRead> pending;
    {
        std::shared_lock lock(mutex_);
        const int cur_fmt = target_pack_format_.load(std::memory_order_acquire);
        std::vector<std::shared_ptr<SourceEntry>> ordered;
        ordered.reserve(sources_.size());
        for (const auto& src : sources_) {
            if (src && src->desc.enabled) {
                ordered.push_back(src);
            }
        }
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            if (a->desc.layer != b->desc.layer) {
                return static_cast<int>(a->desc.layer) < static_cast<int>(b->desc.layer);
            }
            if (a->desc.order_in_layer != b->desc.order_in_layer) {
                return a->desc.order_in_layer < b->desc.order_in_layer;
            }
            return a->insertion_seq < b->insertion_seq;
        });

        for (const auto& src : ordered) {
            std::map<std::string, std::string> ns_adapters; // vfs_path -> actual_path
            std::optional<std::string> root_actual;
            auto consider_entry = [&](const std::string& vpath, const std::string& actual) {
                if (vpath == "mmep_adapter.json") {
                    root_actual = actual;
                } else if (vpath.starts_with("assets/") && vpath.ends_with("/mmep_adapter.json") &&
                           std::count(vpath.begin(), vpath.end(), '/') == 2) {
                    ns_adapters[vpath] = actual;
                }
            };
            for (const auto& [entry_norm, entry_raw] : src->entries) {
                consider_entry(entry_norm, entry_raw);
            }
            for (const auto& overlay : src->overlays) {
                if (cur_fmt < overlay.min_format || cur_fmt > overlay.max_format) {
                    continue;
                }
                const std::string ov_prefix = overlay.directory + "/";
                for (const auto& [entry_norm, entry_raw] : src->entries) {
                    if (entry_norm.starts_with(ov_prefix)) {
                        consider_entry(entry_norm.substr(ov_prefix.size()), entry_raw);
                    }
                }
            }
            for (auto& [vp, ap] : ns_adapters) {
                pending.push_back(PendingRead{src, vp, std::move(ap)});
            }
            if (root_actual.has_value()) {
                pending.push_back(PendingRead{src, "mmep_adapter.json", std::move(*root_actual)});
            }
        }
    }

    std::vector<LayeredDocument> out;
    out.reserve(pending.size());
    for (const auto& p : pending) {
        if (auto bytes = p.source->read_raw(p.actual_path, max_bytes)) {
            out.push_back(LayeredDocument{
                p.source->desc.id,
                p.vfs_path,
                std::string(
                    reinterpret_cast<const char*>(bytes.value().data()),
                    bytes.value().size())});
        }
    }
    return out;
}

std::vector<std::string> AssetVfs::list_paths(
    std::string_view prefix,
    std::string_view suffix) const {
    std::shared_lock lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [path, ref] : active_index_) {
        (void)ref;
        if (!prefix.empty() && !path.starts_with(prefix)) {
            continue;
        }
        if (!suffix.empty() && !path.ends_with(suffix)) {
            continue;
        }
        out.push_back(path);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace mmep::assets
