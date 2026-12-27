// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_icons.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mmep::desktop {
namespace {

constexpr float kTwoPi = 6.28318530718f;

ImVec2 pt(ImVec2 origin, float size, float nx, float ny) noexcept {
    return ImVec2(origin.x + nx * size, origin.y + ny * size);
}

const char* visible_label_end(const char* label) noexcept {
    if (label == nullptr) {
        return nullptr;
    }
    const char* hashes = std::strstr(label, "##");
    return (hashes != nullptr) ? hashes : (label + std::strlen(label));
}

} // namespace

void draw_ui_icon(ImDrawList* dl, ImVec2 p, float s, UiIcon icon, ImU32 col) {
    if (dl == nullptr || s <= 2.0f) {
        return;
    }
    const float t = std::max(1.2f, s * 0.095f);

    switch (icon) {
        case UiIcon::Home: {
            dl->AddLine(pt(p, s, 0.14f, 0.48f), pt(p, s, 0.50f, 0.16f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.50f, 0.16f), pt(p, s, 0.86f, 0.48f), col, t * 1.15f);
            dl->AddRect(pt(p, s, 0.24f, 0.46f), pt(p, s, 0.76f, 0.86f), col, 1.0f, 0, t);
            dl->AddRectFilled(pt(p, s, 0.43f, 0.62f), pt(p, s, 0.57f, 0.86f), col);
            break;
        }
        case UiIcon::Folder: {
            ImVec2 poly[6] = {
                pt(p, s, 0.12f, 0.24f),
                pt(p, s, 0.42f, 0.24f),
                pt(p, s, 0.50f, 0.34f),
                pt(p, s, 0.88f, 0.34f),
                pt(p, s, 0.88f, 0.82f),
                pt(p, s, 0.12f, 0.82f),
            };
            dl->AddPolyline(poly, 6, col, ImDrawFlags_Closed, t);
            break;
        }
        case UiIcon::World: {
            const ImVec2 c = pt(p, s, 0.50f, 0.50f);
            const float r = s * 0.36f;
            dl->AddCircle(c, r, col, 16, t);
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, t * 0.85f);
            dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), col, t * 0.85f);
            dl->AddLine(pt(p, s, 0.22f, 0.32f), pt(p, s, 0.78f, 0.32f), col, t * 0.75f);
            dl->AddLine(pt(p, s, 0.22f, 0.68f), pt(p, s, 0.78f, 0.68f), col, t * 0.75f);
            break;
        }
        case UiIcon::Map2D: {
            ImVec2 poly[6] = {
                pt(p, s, 0.12f, 0.26f),
                pt(p, s, 0.38f, 0.18f),
                pt(p, s, 0.62f, 0.26f),
                pt(p, s, 0.88f, 0.18f),
                pt(p, s, 0.88f, 0.76f),
                pt(p, s, 0.62f, 0.84f),
            };
            dl->AddLine(poly[0], poly[1], col, t);
            dl->AddLine(poly[1], poly[2], col, t);
            dl->AddLine(poly[2], poly[3], col, t);
            dl->AddLine(poly[3], poly[4], col, t);
            dl->AddLine(poly[4], poly[5], col, t);
            dl->AddLine(poly[5], pt(p, s, 0.38f, 0.76f), col, t);
            dl->AddLine(pt(p, s, 0.38f, 0.76f), pt(p, s, 0.12f, 0.84f), col, t);
            dl->AddLine(pt(p, s, 0.12f, 0.84f), poly[0], col, t);
            dl->AddLine(poly[1], pt(p, s, 0.38f, 0.76f), col, t * 0.85f);
            dl->AddLine(poly[2], poly[5], col, t * 0.85f);
            break;
        }
        case UiIcon::Cube3D:
        case UiIcon::InstanceBox: {
            const ImVec2 top = pt(p, s, 0.50f, 0.14f);
            const ImVec2 rt = pt(p, s, 0.84f, 0.32f);
            const ImVec2 rb = pt(p, s, 0.84f, 0.68f);
            const ImVec2 bot = pt(p, s, 0.50f, 0.86f);
            const ImVec2 lb = pt(p, s, 0.16f, 0.68f);
            const ImVec2 lt = pt(p, s, 0.16f, 0.32f);
            const ImVec2 mid = pt(p, s, 0.50f, 0.50f);
            ImVec2 hex[6] = {top, rt, rb, bot, lb, lt};
            dl->AddPolyline(hex, 6, col, ImDrawFlags_Closed, t);
            dl->AddLine(lt, mid, col, t);
            dl->AddLine(rt, mid, col, t);
            dl->AddLine(mid, bot, col, t);
            break;
        }
        case UiIcon::OrthoTop: {
            dl->AddRect(pt(p, s, 0.18f, 0.18f), pt(p, s, 0.82f, 0.82f), col, 1.5f, 0, t);
            dl->AddLine(pt(p, s, 0.50f, 0.18f), pt(p, s, 0.50f, 0.82f), col, t * 0.75f);
            dl->AddLine(pt(p, s, 0.18f, 0.50f), pt(p, s, 0.82f, 0.50f), col, t * 0.75f);
            break;
        }
        case UiIcon::Isometric: {
            ImVec2 d[4] = {
                pt(p, s, 0.50f, 0.16f),
                pt(p, s, 0.86f, 0.44f),
                pt(p, s, 0.50f, 0.72f),
                pt(p, s, 0.14f, 0.44f),
            };
            dl->AddPolyline(d, 4, col, ImDrawFlags_Closed, t);
            dl->AddLine(pt(p, s, 0.14f, 0.60f), pt(p, s, 0.50f, 0.86f), col, t);
            dl->AddLine(pt(p, s, 0.86f, 0.60f), pt(p, s, 0.50f, 0.86f), col, t);
            break;
        }
        case UiIcon::SelectBox: {
            // Пунктирная рамка + угловые маркеры (как в CAD/Mine-imator)
            dl->AddLine(pt(p, s, 0.16f, 0.16f), pt(p, s, 0.36f, 0.16f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.16f, 0.16f), pt(p, s, 0.16f, 0.36f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.84f, 0.16f), pt(p, s, 0.64f, 0.16f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.84f, 0.16f), pt(p, s, 0.84f, 0.36f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.16f, 0.84f), pt(p, s, 0.36f, 0.84f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.16f, 0.84f), pt(p, s, 0.16f, 0.64f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.84f, 0.84f), pt(p, s, 0.64f, 0.84f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.84f, 0.84f), pt(p, s, 0.84f, 0.64f), col, t * 1.1f);
            dl->AddRectFilled(pt(p, s, 0.42f, 0.42f), pt(p, s, 0.58f, 0.58f), col);
            break;
        }
        case UiIcon::Eyedropper: {
            dl->AddLine(pt(p, s, 0.20f, 0.80f), pt(p, s, 0.64f, 0.36f), col, t * 1.3f);
            dl->AddLine(pt(p, s, 0.52f, 0.24f), pt(p, s, 0.76f, 0.48f), col, t * 1.1f);
            dl->AddCircleFilled(pt(p, s, 0.74f, 0.26f), s * 0.12f, col, 10);
            dl->AddCircleFilled(pt(p, s, 0.20f, 0.80f), s * 0.06f, col, 8);
            break;
        }
        case UiIcon::BrushCube: {
            dl->AddRectFilled(pt(p, s, 0.20f, 0.20f), pt(p, s, 0.80f, 0.80f), col, 2.0f);
            break;
        }
        case UiIcon::BrushSphere: {
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.50f), s * 0.33f, col, 18);
            break;
        }
        case UiIcon::BrushSmooth: {
            ImVec2 wave[5] = {
                pt(p, s, 0.12f, 0.64f),
                pt(p, s, 0.31f, 0.34f),
                pt(p, s, 0.50f, 0.50f),
                pt(p, s, 0.69f, 0.66f),
                pt(p, s, 0.88f, 0.36f),
            };
            dl->AddPolyline(wave, 5, col, ImDrawFlags_None, t * 1.25f);
            dl->AddLine(pt(p, s, 0.14f, 0.82f), pt(p, s, 0.86f, 0.82f), col, t * 0.85f);
            break;
        }
        case UiIcon::BrushBiome: {
            // Стилизованный лист / дерево
            ImVec2 leaf[4] = {
                pt(p, s, 0.22f, 0.78f),
                pt(p, s, 0.28f, 0.28f),
                pt(p, s, 0.78f, 0.22f),
                pt(p, s, 0.72f, 0.72f),
            };
            dl->AddPolyline(leaf, 4, col, ImDrawFlags_Closed, t);
            dl->AddLine(pt(p, s, 0.22f, 0.78f), pt(p, s, 0.68f, 0.32f), col, t);
            break;
        }
        case UiIcon::Eraser: {
            ImVec2 er[4] = {
                pt(p, s, 0.18f, 0.62f),
                pt(p, s, 0.52f, 0.24f),
                pt(p, s, 0.84f, 0.50f),
                pt(p, s, 0.50f, 0.84f),
            };
            dl->AddPolyline(er, 4, col, ImDrawFlags_Closed, t);
            dl->AddLine(pt(p, s, 0.36f, 0.43f), pt(p, s, 0.67f, 0.67f), col, t);
            dl->AddLine(pt(p, s, 0.14f, 0.84f), pt(p, s, 0.86f, 0.84f), col, t);
            break;
        }
        case UiIcon::FillBucket: {
            ImVec2 bk[4] = {
                pt(p, s, 0.22f, 0.46f),
                pt(p, s, 0.50f, 0.18f),
                pt(p, s, 0.78f, 0.46f),
                pt(p, s, 0.50f, 0.74f),
            };
            dl->AddPolyline(bk, 4, col, ImDrawFlags_Closed, t);
            dl->AddCircleFilled(pt(p, s, 0.80f, 0.74f), s * 0.10f, col, 10);
            break;
        }
        case UiIcon::ReplaceSwap: {
            dl->AddLine(pt(p, s, 0.18f, 0.34f), pt(p, s, 0.80f, 0.34f), col, t);
            dl->AddLine(pt(p, s, 0.64f, 0.20f), pt(p, s, 0.80f, 0.34f), col, t);
            dl->AddLine(pt(p, s, 0.64f, 0.48f), pt(p, s, 0.80f, 0.34f), col, t);
            dl->AddLine(pt(p, s, 0.82f, 0.66f), pt(p, s, 0.20f, 0.66f), col, t);
            dl->AddLine(pt(p, s, 0.36f, 0.52f), pt(p, s, 0.20f, 0.66f), col, t);
            dl->AddLine(pt(p, s, 0.36f, 0.80f), pt(p, s, 0.20f, 0.66f), col, t);
            break;
        }
        case UiIcon::ModPuzzle: {
            // Классическая деталь пазла (как иконка модов в Prism Launcher)
            dl->AddRect(pt(p, s, 0.18f, 0.30f), pt(p, s, 0.74f, 0.84f), col, 2.0f, 0, t);
            dl->AddCircleFilled(pt(p, s, 0.46f, 0.24f), s * 0.11f, col, 12);
            dl->AddCircleFilled(pt(p, s, 0.80f, 0.57f), s * 0.11f, col, 12);
            break;
        }
        case UiIcon::ResourcePack: {
            // Стопка текстурных слоёв
            dl->AddRect(pt(p, s, 0.16f, 0.16f), pt(p, s, 0.72f, 0.72f), col, 1.0f, 0, t);
            dl->AddRectFilled(pt(p, s, 0.24f, 0.24f), pt(p, s, 0.44f, 0.44f), col);
            dl->AddRectFilled(pt(p, s, 0.46f, 0.46f), pt(p, s, 0.64f, 0.64f), col);
            dl->AddLine(pt(p, s, 0.30f, 0.84f), pt(p, s, 0.84f, 0.84f), col, t);
            dl->AddLine(pt(p, s, 0.84f, 0.30f), pt(p, s, 0.84f, 0.84f), col, t);
            break;
        }
        case UiIcon::JavaJar: {
            // Классический силуэт архива/банки JAR с аккуратной крышкой и кофейной меткой
            dl->AddRect(pt(p, s, 0.22f, 0.28f), pt(p, s, 0.78f, 0.86f), col, 2.5f, 0, t);
            dl->AddRectFilled(pt(p, s, 0.30f, 0.14f), pt(p, s, 0.70f, 0.26f), col, 1.5f);
            dl->AddLine(pt(p, s, 0.34f, 0.48f), pt(p, s, 0.66f, 0.48f), col, t * 0.95f);
            dl->AddLine(pt(p, s, 0.34f, 0.66f), pt(p, s, 0.58f, 0.66f), col, t * 0.95f);
            break;
        }
        case UiIcon::DownloadCloud: {
            dl->AddLine(pt(p, s, 0.50f, 0.18f), pt(p, s, 0.50f, 0.66f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.32f, 0.48f), pt(p, s, 0.50f, 0.66f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.68f, 0.48f), pt(p, s, 0.50f, 0.66f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.18f, 0.80f), pt(p, s, 0.82f, 0.80f), col, t * 1.15f);
            break;
        }
        case UiIcon::Plus: {
            dl->AddLine(pt(p, s, 0.50f, 0.20f), pt(p, s, 0.50f, 0.80f), col, t * 1.25f);
            dl->AddLine(pt(p, s, 0.20f, 0.50f), pt(p, s, 0.80f, 0.50f), col, t * 1.25f);
            break;
        }
        case UiIcon::Trash: {
            dl->AddLine(pt(p, s, 0.18f, 0.26f), pt(p, s, 0.82f, 0.26f), col, t);
            dl->AddLine(pt(p, s, 0.38f, 0.16f), pt(p, s, 0.62f, 0.16f), col, t);
            dl->AddRect(pt(p, s, 0.26f, 0.26f), pt(p, s, 0.74f, 0.84f), col, 1.0f, 0, t);
            dl->AddLine(pt(p, s, 0.42f, 0.40f), pt(p, s, 0.42f, 0.72f), col, t * 0.85f);
            dl->AddLine(pt(p, s, 0.58f, 0.40f), pt(p, s, 0.58f, 0.72f), col, t * 0.85f);
            break;
        }
        case UiIcon::ArrowUp: {
            dl->AddLine(pt(p, s, 0.50f, 0.80f), pt(p, s, 0.50f, 0.22f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.26f, 0.46f), pt(p, s, 0.50f, 0.22f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.74f, 0.46f), pt(p, s, 0.50f, 0.22f), col, t * 1.15f);
            break;
        }
        case UiIcon::ArrowDown: {
            dl->AddLine(pt(p, s, 0.50f, 0.20f), pt(p, s, 0.50f, 0.78f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.26f, 0.54f), pt(p, s, 0.50f, 0.78f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.74f, 0.54f), pt(p, s, 0.50f, 0.78f), col, t * 1.15f);
            break;
        }
        case UiIcon::Check: {
            dl->AddLine(pt(p, s, 0.18f, 0.54f), pt(p, s, 0.42f, 0.78f), col, t * 1.3f);
            dl->AddLine(pt(p, s, 0.42f, 0.78f), pt(p, s, 0.84f, 0.26f), col, t * 1.3f);
            break;
        }
        case UiIcon::Warning: {
            dl->AddTriangle(pt(p, s, 0.50f, 0.14f), pt(p, s, 0.14f, 0.84f), pt(p, s, 0.86f, 0.84f), col, t);
            dl->AddLine(pt(p, s, 0.50f, 0.38f), pt(p, s, 0.50f, 0.62f), col, t * 1.1f);
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.73f), s * 0.05f, col, 8);
            break;
        }
        case UiIcon::Undo: {
            dl->AddLine(pt(p, s, 0.20f, 0.40f), pt(p, s, 0.42f, 0.20f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.20f, 0.40f), pt(p, s, 0.42f, 0.60f), col, t * 1.1f);
            ImVec2 arc[4] = {
                pt(p, s, 0.22f, 0.40f),
                pt(p, s, 0.70f, 0.40f),
                pt(p, s, 0.82f, 0.58f),
                pt(p, s, 0.64f, 0.78f),
            };
            dl->AddPolyline(arc, 4, col, ImDrawFlags_None, t * 1.1f);
            break;
        }
        case UiIcon::Redo: {
            dl->AddLine(pt(p, s, 0.80f, 0.40f), pt(p, s, 0.58f, 0.20f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.80f, 0.40f), pt(p, s, 0.58f, 0.60f), col, t * 1.1f);
            ImVec2 arc[4] = {
                pt(p, s, 0.78f, 0.40f),
                pt(p, s, 0.30f, 0.40f),
                pt(p, s, 0.18f, 0.58f),
                pt(p, s, 0.36f, 0.78f),
            };
            dl->AddPolyline(arc, 4, col, ImDrawFlags_None, t * 1.1f);
            break;
        }
        case UiIcon::Save: {
            dl->AddRect(pt(p, s, 0.18f, 0.16f), pt(p, s, 0.82f, 0.84f), col, 1.5f, 0, t);
            dl->AddRect(pt(p, s, 0.30f, 0.16f), pt(p, s, 0.68f, 0.40f), col, 0.0f, 0, t * 0.85f);
            dl->AddRect(pt(p, s, 0.30f, 0.56f), pt(p, s, 0.70f, 0.84f), col, 0.0f, 0, t * 0.85f);
            break;
        }
        case UiIcon::SettingsGear: {
            // Классическая механическая шестерёнка с 8 широкими зубцами и втулкой в центре
            const ImVec2 c = pt(p, s, 0.50f, 0.50f);
            const float r_outer = s * 0.42f;
            const float r_mid = s * 0.28f;
            const float r_inner = s * 0.13f;
            const float tooth_half = kTwoPi / 26.0f;
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * (kTwoPi / 8.0f);
                ImVec2 q[4] = {
                    ImVec2(c.x + std::cos(a - tooth_half * 1.15f) * r_mid,
                           c.y + std::sin(a - tooth_half * 1.15f) * r_mid),
                    ImVec2(c.x + std::cos(a - tooth_half * 0.80f) * r_outer,
                           c.y + std::sin(a - tooth_half * 0.80f) * r_outer),
                    ImVec2(c.x + std::cos(a + tooth_half * 0.80f) * r_outer,
                           c.y + std::sin(a + tooth_half * 0.80f) * r_outer),
                    ImVec2(c.x + std::cos(a + tooth_half * 1.15f) * r_mid,
                           c.y + std::sin(a + tooth_half * 1.15f) * r_mid),
                };
                dl->AddConvexPolyFilled(q, 4, col);
            }
            dl->AddCircle(c, r_mid, col, 16, std::max(t * 1.35f, s * 0.11f));
            dl->AddCircle(c, r_inner, col, 12, t * 0.85f);
            break;
        }
        case UiIcon::FilterFunnel: {
            ImVec2 fn[5] = {
                pt(p, s, 0.16f, 0.20f),
                pt(p, s, 0.84f, 0.20f),
                pt(p, s, 0.58f, 0.54f),
                pt(p, s, 0.58f, 0.82f),
                pt(p, s, 0.42f, 0.74f),
            };
            dl->AddLine(fn[0], fn[1], col, t);
            dl->AddLine(fn[1], fn[2], col, t);
            dl->AddLine(fn[2], fn[3], col, t);
            dl->AddLine(fn[3], fn[4], col, t);
            dl->AddLine(fn[4], pt(p, s, 0.42f, 0.54f), col, t);
            dl->AddLine(pt(p, s, 0.42f, 0.54f), fn[0], col, t);
            break;
        }
        case UiIcon::ExportOut: {
            dl->AddRect(pt(p, s, 0.16f, 0.34f), pt(p, s, 0.66f, 0.84f), col, 1.5f, 0, t);
            dl->AddLine(pt(p, s, 0.44f, 0.56f), pt(p, s, 0.84f, 0.16f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.58f, 0.16f), pt(p, s, 0.84f, 0.16f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.84f, 0.16f), pt(p, s, 0.84f, 0.42f), col, t * 1.15f);
            break;
        }
        case UiIcon::Camera: {
            dl->AddRect(pt(p, s, 0.14f, 0.30f), pt(p, s, 0.86f, 0.80f), col, 2.0f, 0, t);
            dl->AddLine(pt(p, s, 0.34f, 0.30f), pt(p, s, 0.42f, 0.20f), col, t);
            dl->AddLine(pt(p, s, 0.42f, 0.20f), pt(p, s, 0.58f, 0.20f), col, t);
            dl->AddLine(pt(p, s, 0.58f, 0.20f), pt(p, s, 0.66f, 0.30f), col, t);
            dl->AddCircle(pt(p, s, 0.50f, 0.55f), s * 0.15f, col, 14, t);
            break;
        }
        case UiIcon::PhysicsWalk: {
            dl->AddCircle(pt(p, s, 0.54f, 0.22f), s * 0.09f, col, 10, t);
            dl->AddLine(pt(p, s, 0.52f, 0.32f), pt(p, s, 0.46f, 0.58f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.46f, 0.58f), pt(p, s, 0.30f, 0.84f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.46f, 0.58f), pt(p, s, 0.68f, 0.84f), col, t * 1.1f);
            dl->AddLine(pt(p, s, 0.34f, 0.46f), pt(p, s, 0.68f, 0.40f), col, t);
            break;
        }
        case UiIcon::Layers: {
            ImVec2 top[4] = {
                pt(p, s, 0.50f, 0.14f),
                pt(p, s, 0.86f, 0.34f),
                pt(p, s, 0.50f, 0.54f),
                pt(p, s, 0.14f, 0.34f),
            };
            dl->AddPolyline(top, 4, col, ImDrawFlags_Closed, t);
            dl->AddLine(pt(p, s, 0.14f, 0.52f), pt(p, s, 0.50f, 0.72f), col, t);
            dl->AddLine(pt(p, s, 0.86f, 0.52f), pt(p, s, 0.50f, 0.72f), col, t);
            dl->AddLine(pt(p, s, 0.14f, 0.68f), pt(p, s, 0.50f, 0.88f), col, t);
            dl->AddLine(pt(p, s, 0.86f, 0.68f), pt(p, s, 0.50f, 0.88f), col, t);
            break;
        }
        case UiIcon::Search: {
            dl->AddCircle(pt(p, s, 0.44f, 0.44f), s * 0.24f, col, 14, t * 1.1f);
            dl->AddLine(pt(p, s, 0.62f, 0.62f), pt(p, s, 0.84f, 0.84f), col, t * 1.3f);
            break;
        }
        case UiIcon::Refresh: {
            const ImVec2 c = pt(p, s, 0.50f, 0.50f);
            const float r = s * 0.30f;
            dl->PathArcTo(c, r, 0.5f, 5.4f, 16);
            dl->PathStroke(col, ImDrawFlags_None, t * 1.1f);
            dl->AddTriangleFilled(
                pt(p, s, 0.78f, 0.22f),
                pt(p, s, 0.84f, 0.44f),
                pt(p, s, 0.62f, 0.36f),
                col);
            break;
        }
        case UiIcon::Stop: {
            dl->AddRectFilled(pt(p, s, 0.24f, 0.24f), pt(p, s, 0.76f, 0.76f), col, 2.0f);
            break;
        }
        case UiIcon::Help: {
            dl->AddCircle(pt(p, s, 0.50f, 0.50f), s * 0.36f, col, 16, t);
            dl->AddLine(pt(p, s, 0.50f, 0.46f), pt(p, s, 0.50f, 0.58f), col, t * 1.1f);
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.70f), s * 0.05f, col, 8);
            dl->PathArcTo(pt(p, s, 0.50f, 0.38f), s * 0.11f, 3.3f, 6.4f, 10);
            dl->PathStroke(col, ImDrawFlags_None, t * 1.1f);
            break;
        }
        case UiIcon::LogTerminal: {
            dl->AddRect(pt(p, s, 0.14f, 0.18f), pt(p, s, 0.86f, 0.82f), col, 2.0f, 0, t);
            dl->AddLine(pt(p, s, 0.26f, 0.38f), pt(p, s, 0.42f, 0.50f), col, t);
            dl->AddLine(pt(p, s, 0.42f, 0.50f), pt(p, s, 0.26f, 0.62f), col, t);
            dl->AddLine(pt(p, s, 0.48f, 0.62f), pt(p, s, 0.72f, 0.62f), col, t);
            break;
        }
        case UiIcon::DrainWater: {
            ImVec2 drop[3] = {
                pt(p, s, 0.50f, 0.16f),
                pt(p, s, 0.24f, 0.62f),
                pt(p, s, 0.76f, 0.62f),
            };
            dl->AddTriangle(drop[0], drop[1], drop[2], col, t);
            dl->AddLine(pt(p, s, 0.20f, 0.80f), pt(p, s, 0.80f, 0.22f), col, t * 1.2f);
            break;
        }
        case UiIcon::LeafOff: {
            ImVec2 leaf[4] = {
                pt(p, s, 0.24f, 0.74f),
                pt(p, s, 0.30f, 0.26f),
                pt(p, s, 0.76f, 0.24f),
                pt(p, s, 0.70f, 0.70f),
            };
            dl->AddPolyline(leaf, 4, col, ImDrawFlags_Closed, t);
            dl->AddLine(pt(p, s, 0.18f, 0.18f), pt(p, s, 0.82f, 0.82f), col, t * 1.25f);
            break;
        }
        case UiIcon::PasteStamp: {
            // Штамп / вставка схематики (рукоятка + широкая подошва)
            dl->AddCircle(pt(p, s, 0.50f, 0.26f), s * 0.12f, col, 12, t);
            dl->AddLine(pt(p, s, 0.44f, 0.38f), pt(p, s, 0.40f, 0.58f), col, t);
            dl->AddLine(pt(p, s, 0.56f, 0.38f), pt(p, s, 0.60f, 0.58f), col, t);
            dl->AddRect(pt(p, s, 0.18f, 0.58f), pt(p, s, 0.82f, 0.76f), col, 1.5f, 0, t);
            dl->AddLine(pt(p, s, 0.16f, 0.86f), pt(p, s, 0.84f, 0.86f), col, t * 1.2f);
            break;
        }
        case UiIcon::Copy: {
            dl->AddRect(pt(p, s, 0.34f, 0.16f), pt(p, s, 0.84f, 0.68f), col, 1.5f, 0, t);
            dl->AddLine(pt(p, s, 0.34f, 0.32f), pt(p, s, 0.16f, 0.32f), col, t);
            dl->AddLine(pt(p, s, 0.16f, 0.32f), pt(p, s, 0.16f, 0.84f), col, t);
            dl->AddLine(pt(p, s, 0.16f, 0.84f), pt(p, s, 0.66f, 0.84f), col, t);
            dl->AddLine(pt(p, s, 0.66f, 0.84f), pt(p, s, 0.66f, 0.68f), col, t);
            break;
        }
        case UiIcon::Cut: {
            dl->AddCircle(pt(p, s, 0.28f, 0.72f), s * 0.12f, col, 12, t);
            dl->AddCircle(pt(p, s, 0.72f, 0.72f), s * 0.12f, col, 12, t);
            dl->AddLine(pt(p, s, 0.34f, 0.62f), pt(p, s, 0.76f, 0.20f), col, t);
            dl->AddLine(pt(p, s, 0.66f, 0.62f), pt(p, s, 0.24f, 0.20f), col, t);
            break;
        }
        case UiIcon::RotateCw: {
            dl->PathArcTo(pt(p, s, 0.50f, 0.52f), s * 0.30f, -2.5f, 1.8f, 14);
            dl->PathStroke(col, ImDrawFlags_None, t * 1.15f);
            dl->AddTriangleFilled(
                pt(p, s, 0.82f, 0.24f),
                pt(p, s, 0.84f, 0.48f),
                pt(p, s, 0.60f, 0.38f),
                col);
            break;
        }
        case UiIcon::EyeOpen: {
            ImVec2 top[3] = {pt(p, s, 0.12f, 0.50f), pt(p, s, 0.50f, 0.22f), pt(p, s, 0.88f, 0.50f)};
            ImVec2 bot[3] = {pt(p, s, 0.12f, 0.50f), pt(p, s, 0.50f, 0.78f), pt(p, s, 0.88f, 0.50f)};
            dl->AddPolyline(top, 3, col, ImDrawFlags_None, t);
            dl->AddPolyline(bot, 3, col, ImDrawFlags_None, t);
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.50f), s * 0.13f, col, 12);
            break;
        }
        case UiIcon::EyeClosed: {
            ImVec2 mid[3] = {pt(p, s, 0.14f, 0.50f), pt(p, s, 0.50f, 0.66f), pt(p, s, 0.86f, 0.50f)};
            dl->AddPolyline(mid, 3, col, ImDrawFlags_None, t);
            dl->AddLine(pt(p, s, 0.20f, 0.22f), pt(p, s, 0.80f, 0.78f), col, t * 1.1f);
            break;
        }
        case UiIcon::ProgrammerArt: {
            // Классический пиксельный блок дёрна (ретро Programmer Art: квадрат + ступенчатый пиксельный край травы)
            dl->AddRect(pt(p, s, 0.14f, 0.14f), pt(p, s, 0.86f, 0.86f), col, 0.0f, 0, t);
            // Верхняя полоса пиксельной травы со ступеньками
            dl->AddRectFilled(pt(p, s, 0.18f, 0.18f), pt(p, s, 0.82f, 0.40f), col, 0.0f);
            dl->AddRectFilled(pt(p, s, 0.22f, 0.40f), pt(p, s, 0.36f, 0.52f), col, 0.0f);
            dl->AddRectFilled(pt(p, s, 0.52f, 0.40f), pt(p, s, 0.68f, 0.54f), col, 0.0f);
            // Пиксельные крапинки в нижней земле
            dl->AddRectFilled(pt(p, s, 0.26f, 0.64f), pt(p, s, 0.38f, 0.74f), col, 0.0f);
            dl->AddRectFilled(pt(p, s, 0.60f, 0.68f), pt(p, s, 0.74f, 0.78f), col, 0.0f);
            break;
        }
        case UiIcon::Lock: {
            dl->AddRect(pt(p, s, 0.22f, 0.46f), pt(p, s, 0.78f, 0.86f), col, 2.0f, 0, t);
            dl->PathArcTo(pt(p, s, 0.50f, 0.46f), s * 0.17f, 3.14159f, 6.28318f, 10);
            dl->PathStroke(col, ImDrawFlags_None, t);
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.66f), s * 0.06f, col, 8);
            break;
        }
        case UiIcon::Unlock: {
            dl->AddRect(pt(p, s, 0.22f, 0.46f), pt(p, s, 0.78f, 0.86f), col, 2.0f, 0, t);
            dl->PathArcTo(pt(p, s, 0.56f, 0.40f), s * 0.17f, 3.14159f, 5.5f, 10);
            dl->PathStroke(col, ImDrawFlags_None, t);
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.66f), s * 0.06f, col, 8);
            break;
        }
        case UiIcon::ShieldCopy: {
            ImVec2 sh2[6] = {
                pt(p, s, 0.50f, 0.12f),
                pt(p, s, 0.82f, 0.24f),
                pt(p, s, 0.78f, 0.62f),
                pt(p, s, 0.50f, 0.88f),
                pt(p, s, 0.22f, 0.62f),
                pt(p, s, 0.18f, 0.24f),
            };
            dl->AddPolyline(sh2, 6, col, ImDrawFlags_Closed, t);
            dl->AddLine(pt(p, s, 0.36f, 0.52f), pt(p, s, 0.47f, 0.64f), col, t * 1.15f);
            dl->AddLine(pt(p, s, 0.47f, 0.64f), pt(p, s, 0.68f, 0.38f), col, t * 1.15f);
            break;
        }
        case UiIcon::History: {
            dl->PathArcTo(pt(p, s, 0.52f, 0.50f), s * 0.32f, -2.4f, 2.6f, 16);
            dl->PathStroke(col, ImDrawFlags_None, t);
            dl->AddTriangleFilled(
                pt(p, s, 0.16f, 0.24f),
                pt(p, s, 0.36f, 0.22f),
                pt(p, s, 0.22f, 0.42f),
                col);
            dl->AddLine(pt(p, s, 0.52f, 0.50f), pt(p, s, 0.52f, 0.32f), col, t);
            dl->AddLine(pt(p, s, 0.52f, 0.50f), pt(p, s, 0.68f, 0.56f), col, t);
            break;
        }
        case UiIcon::FrameCrop: {
            const float L = 0.24f;
            dl->AddLine(pt(p, s, 0.14f, 0.18f), pt(p, s, 0.14f + L, 0.18f), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.14f, 0.18f), pt(p, s, 0.14f, 0.18f + L), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.86f, 0.18f), pt(p, s, 0.86f - L, 0.18f), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.86f, 0.18f), pt(p, s, 0.86f, 0.18f + L), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.14f, 0.82f), pt(p, s, 0.14f + L, 0.82f), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.14f, 0.82f), pt(p, s, 0.14f, 0.82f - L), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.86f, 0.82f), pt(p, s, 0.86f - L, 0.82f), col, t * 1.2f);
            dl->AddLine(pt(p, s, 0.86f, 0.82f), pt(p, s, 0.86f, 0.82f - L), col, t * 1.2f);
            dl->AddCircle(pt(p, s, 0.50f, 0.50f), s * 0.11f, col, 12, t);
            break;
        }
        case UiIcon::LauncherPrism: {
            const ImVec2 top = pt(p, s, 0.50f, 0.12f);
            const ImVec2 bl = pt(p, s, 0.14f, 0.78f);
            const ImVec2 br = pt(p, s, 0.86f, 0.78f);
            const ImVec2 mid = pt(p, s, 0.50f, 0.56f);
            dl->AddTriangleFilled(top, bl, mid, IM_COL32(72, 185, 245, 220));
            dl->AddTriangleFilled(top, mid, br, IM_COL32(155, 118, 245, 220));
            dl->AddTriangleFilled(bl, br, mid, IM_COL32(82, 215, 152, 220));
            dl->AddTriangle(top, bl, br, col, t);
            break;
        }
        case UiIcon::LauncherModrinth: {
            dl->AddCircleFilled(pt(p, s, 0.50f, 0.50f), s * 0.38f, IM_COL32(30, 200, 108, 225), 18);
            dl->AddCircle(pt(p, s, 0.50f, 0.50f), s * 0.20f, IM_COL32(18, 28, 22, 240), 12, t * 1.2f);
            dl->AddLine(pt(p, s, 0.50f, 0.50f), pt(p, s, 0.72f, 0.72f), IM_COL32(18, 28, 22, 240), t * 1.35f);
            break;
        }
        case UiIcon::LauncherOfficial: {
            dl->AddRectFilled(pt(p, s, 0.16f, 0.16f), pt(p, s, 0.84f, 0.44f), IM_COL32(94, 182, 74, 235), 1.5f);
            dl->AddRectFilled(pt(p, s, 0.16f, 0.42f), pt(p, s, 0.84f, 0.84f), IM_COL32(138, 96, 62, 235), 1.5f);
            dl->AddRect(pt(p, s, 0.16f, 0.16f), pt(p, s, 0.84f, 0.84f), col, 1.5f, 0, t);
            break;
        }
        case UiIcon::LauncherMultiMC: {
            dl->AddRectFilled(pt(p, s, 0.16f, 0.24f), pt(p, s, 0.62f, 0.78f), IM_COL32(82, 148, 222, 210), 2.0f);
            dl->AddRectFilled(pt(p, s, 0.38f, 0.16f), pt(p, s, 0.84f, 0.70f), IM_COL32(118, 186, 242, 225), 2.0f);
            dl->AddRect(pt(p, s, 0.38f, 0.16f), pt(p, s, 0.84f, 0.70f), col, 2.0f, 0, t);
            break;
        }
    }
}

UiIcon launcher_icon_for_name(std::string_view launcher) noexcept {
    if (launcher.find("Prism") != std::string_view::npos ||
        launcher.find("prism") != std::string_view::npos) {
        return UiIcon::LauncherPrism;
    }
    if (launcher.find("Modrinth") != std::string_view::npos ||
        launcher.find("modrinth") != std::string_view::npos) {
        return UiIcon::LauncherModrinth;
    }
    if (launcher.find("Official") != std::string_view::npos ||
        launcher.find("Minecraft") != std::string_view::npos ||
        launcher.find(".minecraft") != std::string_view::npos) {
        return UiIcon::LauncherOfficial;
    }
    if (launcher.find("MultiMC") != std::string_view::npos ||
        launcher.find("PolyMC") != std::string_view::npos) {
        return UiIcon::LauncherMultiMC;
    }
    return UiIcon::InstanceBox;
}

ImU32 launcher_tint_for_name(std::string_view launcher) noexcept {
    if (launcher.find("Prism") != std::string_view::npos) {
        return IM_COL32(130, 200, 255, 255);
    }
    if (launcher.find("Modrinth") != std::string_view::npos) {
        return IM_COL32(60, 218, 128, 255);
    }
    if (launcher.find("Official") != std::string_view::npos ||
        launcher.find("Minecraft") != std::string_view::npos) {
        return IM_COL32(126, 206, 102, 255);
    }
    if (launcher.find("MultiMC") != std::string_view::npos ||
        launcher.find("PolyMC") != std::string_view::npos) {
        return IM_COL32(135, 190, 245, 255);
    }
    return IM_COL32(200, 205, 215, 255);
}

bool draw_icon_button(
    UiIcon icon,
    const char* label,
    const UiColors& colors,
    bool active,
    ImVec2 size,
    ImU32 icon_tint) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* text_end = visible_label_end(label);
    const ImVec2 text_sz = (text_end > label) ? ImGui::CalcTextSize(label, text_end) : ImVec2(0.0f, 0.0f);
    const float icon_sz = std::max(13.0f, ImGui::GetTextLineHeight() * 0.92f);
    const float pad_x = style.FramePadding.x;
    const float pad_y = style.FramePadding.y;
    const float gap = (text_sz.x > 0.0f) ? 6.0f : 0.0f;

    float w = size.x;
    if (w < 0.0f) {
        w = std::max(24.0f, ImGui::GetContentRegionAvail().x);
    } else if (w == 0.0f) {
        w = pad_x * 2.0f + icon_sz + gap + text_sz.x;
    }
    float h = (size.y > 0.0f) ? size.y : (std::max(text_sz.y, icon_sz) + pad_y * 2.0f);

    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
    }

    ImGui::PushID(label);
    const bool clicked = ImGui::Button("##IconBtn", ImVec2(w, h));
    ImGui::PopID();

    if (active) {
        ImGui::PopStyleColor(3);
    }

    const ImVec2 r0 = ImGui::GetItemRectMin();
    const ImVec2 r1 = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const ImVec4 txt_col_f = active ? ImVec4(0.98f, 0.99f, 1.0f, 1.0f) : colors.text_primary;
    const ImU32 txt_col = ImGui::ColorConvertFloat4ToU32(txt_col_f);
    const ImU32 ic_col = (icon_tint != 0 && !active) ? icon_tint : txt_col;

    const float content_w = icon_sz + gap + text_sz.x;
    const float start_x = (size.x != 0.0f && w > content_w + pad_x * 2.0f)
        ? (r0.x + pad_x + 2.0f)
        : (r0.x + (r1.x - r0.x - content_w) * 0.5f);
    const float cy = (r0.y + r1.y) * 0.5f;

    draw_ui_icon(dl, ImVec2(start_x, cy - icon_sz * 0.5f), icon_sz, icon, ic_col);
    if (text_end > label) {
        dl->AddText(
            ImVec2(start_x + icon_sz + gap, cy - text_sz.y * 0.5f),
            txt_col,
            label,
            text_end);
    }
    return clicked;
}

bool draw_icon_small_button(
    UiIcon icon,
    const char* label,
    const UiColors& colors,
    bool active,
    ImU32 icon_tint) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.5f));
    const bool clicked = draw_icon_button(icon, label, colors, active, ImVec2(0.0f, 0.0f), icon_tint);
    ImGui::PopStyleVar();
    return clicked;
}

bool draw_icon_tool_button(
    UiIcon icon,
    const char* id,
    const char* tooltip,
    float box_size,
    bool active,
    const UiColors& colors,
    ImU32 icon_tint) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.14f, 0.14f, 0.86f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.bg_control);
    }

    ImGui::PushID(id);
    const bool clicked = ImGui::Button("##ToolIconBtn", ImVec2(box_size, box_size));
    ImGui::PopID();
    ImGui::PopStyleColor(3);

    const ImVec2 r0 = ImGui::GetItemRectMin();
    const ImVec2 r1 = ImGui::GetItemRectMax();
    const float icon_sz = box_size * 0.56f;
    const ImU32 ic_col = active
        ? IM_COL32(250, 252, 255, 255)
        : ((icon_tint != 0) ? icon_tint : ImGui::ColorConvertFloat4ToU32(colors.text_primary));
    draw_ui_icon(
        ImGui::GetWindowDrawList(),
        ImVec2((r0.x + r1.x - icon_sz) * 0.5f, (r0.y + r1.y - icon_sz) * 0.5f),
        icon_sz,
        icon,
        ic_col);

    if (tooltip != nullptr && tooltip[0] != '\0' && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
    }
    return clicked;
}

bool draw_icon_nav_item(
    UiIcon icon,
    const char* label,
    bool selected,
    float height,
    const UiColors& colors,
    ImU32 icon_tint) {
    const float avail_w = std::max(40.0f, ImGui::GetContentRegionAvail().x);
    const char* text_end = visible_label_end(label);

    ImGui::PushID(label);
    const bool clicked = ImGui::Selectable("##NavItem", selected, 0, ImVec2(avail_w, height));
    ImGui::PopID();

    const ImVec2 r0 = ImGui::GetItemRectMin();
    const ImVec2 r1 = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    if (selected) {
        dl->AddRectFilled(
            ImVec2(r0.x, r0.y + 2.0f),
            ImVec2(r0.x + 3.0f, r1.y - 2.0f),
            ImGui::ColorConvertFloat4ToU32(colors.accent),
            1.5f);
    }

    const float icon_sz = std::min(16.0f, height * 0.56f);
    const float cy = (r0.y + r1.y) * 0.5f;
    const ImVec4 txt_col_f = selected ? ImVec4(0.98f, 0.99f, 1.0f, 1.0f) : colors.text_primary;
    const ImU32 txt_col = ImGui::ColorConvertFloat4ToU32(txt_col_f);
    const ImU32 ic_col = (icon_tint != 0 && !selected) ? icon_tint : txt_col;

    draw_ui_icon(dl, ImVec2(r0.x + 9.0f, cy - icon_sz * 0.5f), icon_sz, icon, ic_col);
    if (text_end > label) {
        const ImVec2 text_sz = ImGui::CalcTextSize(label, text_end);
        dl->AddText(
            ImVec2(r0.x + 15.0f + icon_sz, cy - text_sz.y * 0.5f),
            txt_col,
            label,
            text_end);
    }
    return clicked;
}

} // namespace mmep::desktop
