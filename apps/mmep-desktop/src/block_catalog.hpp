// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace mmep::desktop {

enum class BlockCategory {
    All = 0,
    Natural,         // Природа (камень, земля, трава, песок, снег, лёд, руды)
    Wood,            // Дерево (брёвна, доски, кора, бамбук)
    Building,        // Камень и стройка (кирпичи, булыжник, бетон, терракота, медь, кварц)
    ColoredGlass,    // Стекло и шерсть
    Lighting,        // Освещение (светокамень, морской фонарь, грибосвет, фонари, факелы, лампы)
    Plants,          // Растения (листва, цветы, трава, мох, саженцы)
    FunctionalDecor, // Декор и механизмы (ступени, плиты, заборы, двери, сундуки, редстоун)
    Fluids,          // Жидкости (вода, лава)
    Modded,          // Моды (все не-minecraft:* пространства имён)
    Count,
};

[[nodiscard]] std::string_view block_category_label(BlockCategory cat) noexcept;
[[nodiscard]] BlockCategory classify_block_category(std::string_view block_id) noexcept;
[[nodiscard]] std::string friendly_block_name(std::string_view block_id);
[[nodiscard]] std::vector<std::string> curated_default_block_ids();

} // namespace mmep::desktop
