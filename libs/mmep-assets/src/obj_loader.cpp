// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/obj_loader.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace mmep::assets {
namespace {

struct FaceVertexRef {
    int v_idx = -1;
    int vt_idx = -1;
    int vn_idx = -1;
};

int resolve_obj_index(int raw_idx, std::size_t count) noexcept {
    if (raw_idx > 0) {
        const std::size_t zero_based = static_cast<std::size_t>(raw_idx - 1);
        return (zero_based < count) ? static_cast<int>(zero_based) : -1;
    }
    if (raw_idx < 0) {
        const std::ptrdiff_t resolved = static_cast<std::ptrdiff_t>(count) + raw_idx;
        return (resolved >= 0 && static_cast<std::size_t>(resolved) < count)
                   ? static_cast<int>(resolved)
                   : -1;
    }
    return -1;
}

bool parse_int_token(std::string_view tok, int& out) noexcept {
    if (tok.empty()) {
        return false;
    }
    int v = 0;
    const auto res = std::from_chars(tok.data(), tok.data() + tok.size(), v);
    if (res.ec != std::errc{} || res.ptr != tok.data() + tok.size()) {
        return false;
    }
    out = v;
    return true;
}

// Locale-independent pure-ASCII floating-point parser (immune to LC_NUMERIC="," in ru_RU/de_DE/fr_FR).
bool parse_finite_float(std::string_view tok, float& out) noexcept {
    if (tok.empty()) {
        return false;
    }
    std::size_t i = 0;
    const std::size_t n = tok.size();
    bool neg = false;
    if (tok[i] == '-') {
        neg = true;
        ++i;
    } else if (tok[i] == '+') {
        ++i;
    }
    if (i >= n) {
        return false;
    }

    double mantissa = 0.0;
    bool has_digits = false;
    int frac_digits = 0;
    int sig_digits = 0;
    while (i < n && tok[i] >= '0' && tok[i] <= '9') {
        has_digits = true;
        if (sig_digits < 18) {
            mantissa = mantissa * 10.0 + static_cast<double>(tok[i] - '0');
            if (mantissa > 0.0) ++sig_digits;
        } else {
            ++frac_digits; // track power-of-10 shift for excess integer digits
        }
        ++i;
    }
    int exp10 = frac_digits;
    if (i < n && tok[i] == '.') {
        ++i;
        while (i < n && tok[i] >= '0' && tok[i] <= '9') {
            has_digits = true;
            if (sig_digits < 18) {
                mantissa = mantissa * 10.0 + static_cast<double>(tok[i] - '0');
                if (mantissa > 0.0) ++sig_digits;
                --exp10;
            }
            ++i;
        }
    }
    if (!has_digits) {
        return false;
    }
    if (i < n && (tok[i] == 'e' || tok[i] == 'E')) {
        ++i;
        bool eneg = false;
        if (i < n && tok[i] == '-') {
            eneg = true;
            ++i;
        } else if (i < n && tok[i] == '+') {
            ++i;
        }
        if (i >= n || tok[i] < '0' || tok[i] > '9') {
            return false;
        }
        int ev = 0;
        while (i < n && tok[i] >= '0' && tok[i] <= '9') {
            if (ev < 10000) {
                ev = ev * 10 + (tok[i] - '0');
            }
            ++i;
        }
        exp10 += eneg ? -ev : ev;
    }
    if (i != n) {
        return false;
    }

    double val = mantissa;
    if (val != 0.0 && exp10 != 0) {
        if (exp10 > 38) {
            return false;
        }
        if (exp10 < -324) {
            val = 0.0;
        } else {
            val *= std::pow(10.0, static_cast<double>(exp10));
        }
    }
    if (neg) {
        val = -val;
    }
    if (!std::isfinite(val) ||
        std::fabs(val) > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }
    const float fv = static_cast<float>(val);
    if (!std::isfinite(fv)) {
        return false;
    }
    out = fv;
    return true;
}

bool next_ws_token(std::string_view line, std::size_t& pos, std::string_view& tok_out) noexcept {
    const std::size_t n = line.size();
    while (pos < n && (line[pos] == ' ' || line[pos] == '\t' || line[pos] == '\r' || line[pos] == '\v' || line[pos] == '\f')) {
        ++pos;
    }
    if (pos >= n) {
        return false;
    }
    const std::size_t start = pos;
    while (pos < n && line[pos] != ' ' && line[pos] != '\t' && line[pos] != '\r' && line[pos] != '\v' && line[pos] != '\f') {
        ++pos;
    }
    tok_out = line.substr(start, pos - start);
    return true;
}

FaceVertexRef parse_face_token(
    std::string_view token,
    std::size_t v_count,
    std::size_t vt_count,
    std::size_t vn_count) noexcept {
    FaceVertexRef ref;
    const auto s1 = token.find('/');
    const std::string_view p0 = (s1 == std::string_view::npos) ? token : token.substr(0, s1);

    int raw_v = 0;
    if (parse_int_token(p0, raw_v)) {
        ref.v_idx = resolve_obj_index(raw_v, v_count);
    }

    if (s1 == std::string_view::npos) {
        return ref;
    }

    const auto s2 = token.find('/', s1 + 1);
    const std::string_view p1 = (s2 == std::string_view::npos)
                                    ? token.substr(s1 + 1)
                                    : token.substr(s1 + 1, s2 - s1 - 1);
    int raw_vt = 0;
    if (parse_int_token(p1, raw_vt)) {
        ref.vt_idx = resolve_obj_index(raw_vt, vt_count);
    }

    if (s2 != std::string_view::npos) {
        const std::string_view p2 = token.substr(s2 + 1);
        int raw_vn = 0;
        if (parse_int_token(p2, raw_vn)) {
            ref.vn_idx = resolve_obj_index(raw_vn, vn_count);
        }
    }
    return ref;
}

std::pair<bool, std::array<float, 3>> compute_face_normal(
    const std::array<float, 3>& a,
    const std::array<float, 3>& b,
    const std::array<float, 3>& c) noexcept {
    const double ux = static_cast<double>(b[0]) - static_cast<double>(a[0]);
    const double uy = static_cast<double>(b[1]) - static_cast<double>(a[1]);
    const double uz = static_cast<double>(b[2]) - static_cast<double>(a[2]);
    const double vx = static_cast<double>(c[0]) - static_cast<double>(a[0]);
    const double vy = static_cast<double>(c[1]) - static_cast<double>(a[1]);
    const double vz = static_cast<double>(c[2]) - static_cast<double>(a[2]);

    const double nx = uy * vz - uz * vy;
    const double ny = uz * vx - ux * vz;
    const double nz = ux * vy - uy * vx;
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!std::isfinite(len) || len <= 1e-9) {
        return {false, {0.0f, 1.0f, 0.0f}};
    }
    return {true, {
        static_cast<float>(nx / len),
        static_cast<float>(ny / len),
        static_cast<float>(nz / len),
    }};
}

std::pair<bool, std::array<float, 3>> normalize_vec3_checked(float x, float y, float z) noexcept {
    const double dx = static_cast<double>(x);
    const double dy = static_cast<double>(y);
    const double dz = static_cast<double>(z);
    const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(len) || len <= 1e-6) {
        return {false, {0.0f, 0.0f, 0.0f}};
    }
    return {true, {
        static_cast<float>(dx / len),
        static_cast<float>(dy / len),
        static_cast<float>(dz / len),
    }};
}

} // namespace

io::Result<std::vector<ObjTriangle>> parse_wavefront_obj(std::string_view obj_text, bool flip_v) {
    constexpr std::size_t kMaxObjVertices = 1'000'000;
    constexpr std::size_t kMaxObjTriangles = 2'000'000;
    constexpr std::size_t kMaxObjFaceVerts = 256;

    std::vector<std::array<float, 3>> positions;
    std::vector<std::array<float, 2>> texcoords;
    std::vector<std::array<float, 3>> normals;
    std::vector<ObjTriangle> triangles;
    std::vector<FaceVertexRef> poly;
    poly.reserve(8);

    std::string current_material;
    std::size_t line_start = 0;
    const std::size_t text_len = obj_text.size();

    while (line_start < text_len) {
        std::size_t line_end = obj_text.find('\n', line_start);
        if (line_end == std::string_view::npos) {
            line_end = text_len;
        }
        std::string_view line = obj_text.substr(line_start, line_end - line_start);
        line_start = (line_end < text_len) ? (line_end + 1) : text_len;

        if (const auto hash = line.find('#'); hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        std::size_t pos = 0;
        std::string_view cmd;
        if (!next_ws_token(line, pos, cmd)) {
            continue;
        }

        if (cmd == "v") {
            std::string_view sx, sy, sz;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (next_ws_token(line, pos, sx) && next_ws_token(line, pos, sy) && next_ws_token(line, pos, sz)) {
                if (!parse_finite_float(sx, x) || !parse_finite_float(sy, y) || !parse_finite_float(sz, z)) {
                    return io::make_error("Wavefront OBJ contains non-finite or malformed vertex position");
                }
                if (positions.size() >= kMaxObjVertices) {
                    return io::make_error("Wavefront OBJ exceeds vertex safety limit");
                }
                positions.push_back({x, y, z});
            }
        } else if (cmd == "vt") {
            std::string_view su, sv;
            float u = 0.0f, v = 0.0f;
            if (next_ws_token(line, pos, su) && next_ws_token(line, pos, sv)) {
                if (!parse_finite_float(su, u) || !parse_finite_float(sv, v)) {
                    return io::make_error("Wavefront OBJ contains non-finite or malformed texture coordinate");
                }
                if (texcoords.size() >= kMaxObjVertices) {
                    return io::make_error("Wavefront OBJ exceeds texcoord safety limit");
                }
                texcoords.push_back({u, flip_v ? (1.0f - v) : v});
            }
        } else if (cmd == "vn") {
            std::string_view sx, sy, sz;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (next_ws_token(line, pos, sx) && next_ws_token(line, pos, sy) && next_ws_token(line, pos, sz)) {
                if (!parse_finite_float(sx, x) || !parse_finite_float(sy, y) || !parse_finite_float(sz, z)) {
                    return io::make_error("Wavefront OBJ contains non-finite or malformed normal");
                }
                if (normals.size() >= kMaxObjVertices) {
                    return io::make_error("Wavefront OBJ exceeds normal safety limit");
                }
                // Store unit-length normal, or {0,0,0} sentinel when zero/overflowed so faces fall back to geometric normal
                const auto [ok_n, unit_n] = normalize_vec3_checked(x, y, z);
                normals.push_back(ok_n ? unit_n : std::array<float, 3>{0.0f, 0.0f, 0.0f});
            }
        } else if (cmd == "usemtl") {
            std::string_view mtl;
            if (next_ws_token(line, pos, mtl)) {
                current_material.assign(mtl.data(), mtl.size());
            }
        } else if (cmd == "f") {
            poly.clear();
            bool face_valid = true;
            std::string_view tok;
            while (next_ws_token(line, pos, tok)) {
                auto ref = parse_face_token(tok, positions.size(), texcoords.size(), normals.size());
                if (ref.v_idx < 0) {
                    face_valid = false;
                    break;
                }
                if (poly.size() >= kMaxObjFaceVerts) {
                    return io::make_error("Wavefront OBJ face exceeds vertex safety limit");
                }
                poly.push_back(ref);
            }
            if (!face_valid || poly.size() < 3) {
                continue;
            }

            // Fan triangulation for triangles, quads, and convex n-gons
            for (std::size_t i = 1; i + 1 < poly.size(); ++i) {
                if (triangles.size() >= kMaxObjTriangles) {
                    return io::make_error("Wavefront OBJ exceeds triangle safety limit");
                }
                const std::array<FaceVertexRef, 3> refs = {poly[0], poly[i], poly[i + 1]};
                if (refs[0].v_idx == refs[1].v_idx ||
                    refs[1].v_idx == refs[2].v_idx ||
                    refs[0].v_idx == refs[2].v_idx) {
                    continue;
                }
                ObjTriangle tri;
                tri.material = current_material;

                for (std::size_t k = 0; k < 3; ++k) {
                    tri.pos[k] = positions[static_cast<std::size_t>(refs[k].v_idx)];
                    if (refs[k].vt_idx >= 0) {
                        tri.uv[k] = texcoords[static_cast<std::size_t>(refs[k].vt_idx)];
                    }
                }

                const auto [valid_n, fallback_n] = compute_face_normal(tri.pos[0], tri.pos[1], tri.pos[2]);
                if (!valid_n) {
                    continue;
                }
                for (std::size_t k = 0; k < 3; ++k) {
                    if (refs[k].vn_idx >= 0) {
                        const auto& vn = normals[static_cast<std::size_t>(refs[k].vn_idx)];
                        const float vn_len2 = vn[0] * vn[0] + vn[1] * vn[1] + vn[2] * vn[2];
                        tri.normal[k] = (vn_len2 > 0.5f) ? vn : fallback_n;
                    } else {
                        tri.normal[k] = fallback_n;
                    }
                }
                triangles.push_back(std::move(tri));
            }
        }
    }

    return triangles;
}

std::vector<std::string> extract_obj_mtllibs(std::string_view obj_text) {
    constexpr std::size_t kMaxObjMtllibs = 16;
    std::vector<std::string> libs;
    std::unordered_set<std::string> seen;
    std::size_t line_start = 0;
    const std::size_t text_len = obj_text.size();
    while (line_start < text_len && libs.size() < kMaxObjMtllibs) {
        std::size_t line_end = obj_text.find('\n', line_start);
        if (line_end == std::string_view::npos) line_end = text_len;
        std::string_view line = obj_text.substr(line_start, line_end - line_start);
        line_start = (line_end < text_len) ? (line_end + 1) : text_len;
        if (const auto hash = line.find('#'); hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        std::size_t pos = 0;
        std::string_view cmd;
        if (next_ws_token(line, pos, cmd) && cmd == "mtllib") {
            std::string_view lib_tok;
            while (libs.size() < kMaxObjMtllibs && next_ws_token(line, pos, lib_tok)) {
                std::string s(lib_tok);
                if (seen.insert(s).second) {
                    libs.push_back(std::move(s));
                }
            }
        }
    }
    return libs;
}

std::unordered_map<std::string, std::string> parse_wavefront_mtl(std::string_view mtl_text) {
    constexpr std::size_t kMaxMtlMaterials = 4096;
    std::unordered_map<std::string, std::string> map_kd;
    std::string current_mtl;
    std::size_t line_start = 0;
    const std::size_t text_len = mtl_text.size();
    while (line_start < text_len) {
        std::size_t line_end = mtl_text.find('\n', line_start);
        if (line_end == std::string_view::npos) line_end = text_len;
        std::string_view line = mtl_text.substr(line_start, line_end - line_start);
        line_start = (line_end < text_len) ? (line_end + 1) : text_len;
        // NOTE: Do NOT strip '#' mid-line because Forge/NeoForge MTLs use `map_Kd #texture_key`!
        std::size_t pos = 0;
        std::string_view cmd;
        if (!next_ws_token(line, pos, cmd) || cmd.starts_with('#')) {
            continue;
        }
        if (cmd == "newmtl") {
            std::string_view name;
            if (next_ws_token(line, pos, name)) {
                current_mtl.assign(name.data(), name.size());
            }
        } else if (cmd == "map_Kd" && !current_mtl.empty()) {
            // Take the last whitespace token on the line (skips optional -o / -s flags)
            std::string_view tok;
            std::string_view last;
            while (next_ws_token(line, pos, tok)) {
                last = tok;
            }
            if (!last.empty()) {
                if (map_kd.contains(current_mtl) || map_kd.size() < kMaxMtlMaterials) {
                    map_kd[current_mtl] = std::string(last);
                }
            }
        }
    }
    return map_kd;
}

} // namespace mmep::assets
