// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/obj_loader.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>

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

bool parse_int_token(const std::string& tok, int& out) {
    if (tok.empty()) {
        return false;
    }
    try {
        std::size_t used = 0;
        out = std::stoi(tok, &used);
        return used == tok.size();
    } catch (...) {
        return false;
    }
}

FaceVertexRef parse_face_token(
    const std::string& token,
    std::size_t v_count,
    std::size_t vt_count,
    std::size_t vn_count) {
    FaceVertexRef ref;
    const auto s1 = token.find('/');
    const std::string p0 = (s1 == std::string::npos) ? token : token.substr(0, s1);

    int raw_v = 0;
    if (parse_int_token(p0, raw_v)) {
        ref.v_idx = resolve_obj_index(raw_v, v_count);
    }

    if (s1 == std::string::npos) {
        return ref;
    }

    const auto s2 = token.find('/', s1 + 1);
    const std::string p1 = (s2 == std::string::npos)
                               ? token.substr(s1 + 1)
                               : token.substr(s1 + 1, s2 - s1 - 1);
    int raw_vt = 0;
    if (parse_int_token(p1, raw_vt)) {
        ref.vt_idx = resolve_obj_index(raw_vt, vt_count);
    }

    if (s2 != std::string::npos) {
        const std::string p2 = token.substr(s2 + 1);
        int raw_vn = 0;
        if (parse_int_token(p2, raw_vn)) {
            ref.vn_idx = resolve_obj_index(raw_vn, vn_count);
        }
    }
    return ref;
}

std::array<float, 3> compute_face_normal(
    const std::array<float, 3>& a,
    const std::array<float, 3>& b,
    const std::array<float, 3>& c) noexcept {
    const float ux = b[0] - a[0];
    const float uy = b[1] - a[1];
    const float uz = b[2] - a[2];
    const float vx = c[0] - a[0];
    const float vy = c[1] - a[1];
    const float vz = c[2] - a[2];

    const float nx = uy * vz - uz * vy;
    const float ny = uz * vx - ux * vz;
    const float nz = ux * vy - uy * vx;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len <= 1e-6f) {
        return {0.0f, 1.0f, 0.0f};
    }
    return {nx / len, ny / len, nz / len};
}

bool parse_finite_float(const std::string& tok, float& out) noexcept {
    if (tok.empty()) {
        return false;
    }
    char* end = nullptr;
    const float v = std::strtof(tok.c_str(), &end);
    if (end == tok.c_str() || *end != '\0' || !std::isfinite(v)) {
        return false;
    }
    out = v;
    return true;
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

    std::string current_material;
    std::istringstream iss{std::string(obj_text)};
    std::string line;

    while (std::getline(iss, line)) {
        if (const auto hash = line.find('#'); hash != std::string::npos) {
            line.resize(hash);
        }
        std::istringstream ls(line);
        std::string cmd;
        if (!(ls >> cmd)) {
            continue;
        }

        if (cmd == "v") {
            std::string sx, sy, sz;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (ls >> sx >> sy >> sz) {
                if (!parse_finite_float(sx, x) || !parse_finite_float(sy, y) || !parse_finite_float(sz, z)) {
                    return io::make_error("Wavefront OBJ contains non-finite or malformed vertex position");
                }
                if (positions.size() >= kMaxObjVertices) {
                    return io::make_error("Wavefront OBJ exceeds vertex safety limit");
                }
                positions.push_back({x, y, z});
            }
        } else if (cmd == "vt") {
            std::string su, sv;
            float u = 0.0f, v = 0.0f;
            if (ls >> su >> sv) {
                if (!parse_finite_float(su, u) || !parse_finite_float(sv, v)) {
                    return io::make_error("Wavefront OBJ contains non-finite or malformed texture coordinate");
                }
                if (texcoords.size() >= kMaxObjVertices) {
                    return io::make_error("Wavefront OBJ exceeds texcoord safety limit");
                }
                texcoords.push_back({u, flip_v ? (1.0f - v) : v});
            }
        } else if (cmd == "vn") {
            std::string sx, sy, sz;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (ls >> sx >> sy >> sz) {
                if (!parse_finite_float(sx, x) || !parse_finite_float(sy, y) || !parse_finite_float(sz, z)) {
                    return io::make_error("Wavefront OBJ contains non-finite or malformed normal");
                }
                if (normals.size() >= kMaxObjVertices) {
                    return io::make_error("Wavefront OBJ exceeds normal safety limit");
                }
                normals.push_back({x, y, z});
            }
        } else if (cmd == "usemtl") {
            ls >> current_material;
        } else if (cmd == "f") {
            std::vector<FaceVertexRef> poly;
            std::string tok;
            while (ls >> tok) {
                auto ref = parse_face_token(tok, positions.size(), texcoords.size(), normals.size());
                if (ref.v_idx >= 0) {
                    if (poly.size() >= kMaxObjFaceVerts) {
                        return io::make_error("Wavefront OBJ face exceeds vertex safety limit");
                    }
                    poly.push_back(ref);
                }
            }
            if (poly.size() < 3) {
                continue;
            }

            // Fan triangulation for triangles, quads, and convex n-gons
            for (std::size_t i = 1; i + 1 < poly.size(); ++i) {
                if (triangles.size() >= kMaxObjTriangles) {
                    return io::make_error("Wavefront OBJ exceeds triangle safety limit");
                }
                const std::array<FaceVertexRef, 3> refs = {poly[0], poly[i], poly[i + 1]};
                ObjTriangle tri;
                tri.material = current_material;

                for (std::size_t k = 0; k < 3; ++k) {
                    tri.pos[k] = positions[static_cast<std::size_t>(refs[k].v_idx)];
                    if (refs[k].vt_idx >= 0) {
                        tri.uv[k] = texcoords[static_cast<std::size_t>(refs[k].vt_idx)];
                    }
                }

                const auto fallback_n = compute_face_normal(tri.pos[0], tri.pos[1], tri.pos[2]);
                for (std::size_t k = 0; k < 3; ++k) {
                    if (refs[k].vn_idx >= 0) {
                        tri.normal[k] = normals[static_cast<std::size_t>(refs[k].vn_idx)];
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

} // namespace mmep::assets
