// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "block_catalog.hpp"

#include <cctype>
#include <unordered_map>

namespace mmep::desktop {

std::string_view block_category_label(BlockCategory cat) noexcept {
    switch (cat) {
        case BlockCategory::All:             return "Все";
        case BlockCategory::Natural:         return "Природа";
        case BlockCategory::Wood:            return "Дерево";
        case BlockCategory::Building:        return "Стройка";
        case BlockCategory::ColoredGlass:    return "Стекло и Цвет";
        case BlockCategory::Lighting:        return "Освещение";
        case BlockCategory::Plants:          return "Растения";
        case BlockCategory::FunctionalDecor: return "Декор / Мех.";
        case BlockCategory::Fluids:          return "Жидкости";
        case BlockCategory::Modded:          return "Моды";
        case BlockCategory::Count:           break;
    }
    return "Все";
}

BlockCategory classify_block_category(std::string_view block_id) noexcept {
    const std::size_t colon = block_id.find(':');
    const std::string_view ns = (colon != std::string_view::npos) ? block_id.substr(0, colon) : "minecraft";
    const std::string_view name = (colon != std::string_view::npos) ? block_id.substr(colon + 1) : block_id;

    if (ns != "minecraft") {
        return BlockCategory::Modded;
    }
    if (name == "water" || name == "lava" || name == "bubble_column") {
        return BlockCategory::Fluids;
    }
    if (name == "glowstone" || name == "sea_lantern" || name == "shroomlight" ||
        name == "redstone_lamp" || name == "end_rod" || name == "jack_o_lantern" ||
        name == "beacon" || name == "conduit" ||
        name.find("lantern") != std::string_view::npos ||
        name.find("torch") != std::string_view::npos ||
        name.find("froglight") != std::string_view::npos ||
        name.find("candle") != std::string_view::npos ||
        name.find("campfire") != std::string_view::npos ||
        name.find("copper_bulb") != std::string_view::npos) {
        return BlockCategory::Lighting;
    }
    if (name.find("glass") != std::string_view::npos ||
        name.find("wool") != std::string_view::npos ||
        name.find("carpet") != std::string_view::npos) {
        return BlockCategory::ColoredGlass;
    }
    if (name.find("leaves") != std::string_view::npos ||
        name.find("sapling") != std::string_view::npos ||
        name.find("flower") != std::string_view::npos ||
        name.find("tulip") != std::string_view::npos ||
        name.find("mushroom") != std::string_view::npos ||
        name.find("fern") != std::string_view::npos ||
        name.find("coral") != std::string_view::npos ||
        name.find("vine") != std::string_view::npos ||
        name.find("azalea") != std::string_view::npos ||
        name == "grass" || name == "short_grass" || name == "tall_grass" ||
        name == "moss_block" || name == "moss_carpet" || name == "lily_pad" ||
        name == "sugar_cane" || name == "cactus" || name == "bamboo" ||
        name == "dandelion" || name == "poppy" || name == "cornflower" ||
        name == "sunflower" || name == "rose_bush" || name == "peony" ||
        name == "seagrass" || name == "tall_seagrass" || name == "kelp" ||
        name == "wheat" || name == "pumpkin" || name == "melon") {
        return BlockCategory::Plants;
    }
    if (name.find("stairs") != std::string_view::npos ||
        name.find("slab") != std::string_view::npos ||
        name.find("fence") != std::string_view::npos ||
        name.find("door") != std::string_view::npos ||
        name.find("trapdoor") != std::string_view::npos ||
        name.find("gate") != std::string_view::npos ||
        name.find("button") != std::string_view::npos ||
        name.find("pressure_plate") != std::string_view::npos ||
        name.find("sign") != std::string_view::npos ||
        name.find("banner") != std::string_view::npos ||
        name.find("rail") != std::string_view::npos ||
        name.find("piston") != std::string_view::npos ||
        name.find("chest") != std::string_view::npos ||
        name.find("furnace") != std::string_view::npos ||
        name.find("bed") != std::string_view::npos ||
        name.find("anvil") != std::string_view::npos ||
        name.find("shulker_box") != std::string_view::npos ||
        name == "crafting_table" || name == "bookshelf" || name == "chiseled_bookshelf" ||
        name == "barrel" || name == "hopper" || name == "dropper" || name == "dispenser" ||
        name == "observer" || name == "repeater" || name == "comparator" ||
        name == "lever" || name == "redstone_block" || name == "redstone_wire" ||
        name == "ladder" || name == "iron_bars" || name == "chain" || name == "bell" ||
        name == "enchanting_table" || name == "brewing_stand" || name == "cauldron" ||
        name == "jukebox" || name == "note_block" || name == "tnt" || name == "lectern") {
        return BlockCategory::FunctionalDecor;
    }
    if (name.find("planks") != std::string_view::npos ||
        name.find("log") != std::string_view::npos ||
        name.find("_wood") != std::string_view::npos ||
        name.find("_stem") != std::string_view::npos ||
        name.find("_hyphae") != std::string_view::npos ||
        name == "bamboo_block" || name == "bamboo_mosaic") {
        return BlockCategory::Wood;
    }
    if (name.find("brick") != std::string_view::npos ||
        name.find("cobble") != std::string_view::npos ||
        name.find("concrete") != std::string_view::npos ||
        name.find("terracotta") != std::string_view::npos ||
        name.find("quartz") != std::string_view::npos ||
        name.find("sandstone") != std::string_view::npos ||
        name.find("prismarine") != std::string_view::npos ||
        name.find("polished_") != std::string_view::npos ||
        name.find("smooth_") != std::string_view::npos ||
        name.find("chiseled_") != std::string_view::npos ||
        name.find("cut_") != std::string_view::npos ||
        name.find("copper") != std::string_view::npos ||
        name.find("purpur") != std::string_view::npos ||
        name.find("_wall") != std::string_view::npos ||
        name == "iron_block" || name == "gold_block" || name == "diamond_block" ||
        name == "emerald_block" || name == "netherite_block" || name == "lapis_block" ||
        name == "coal_block" || name == "amethyst_block" || name == "bone_block" ||
        name == "hay_block") {
        return BlockCategory::Building;
    }

    return BlockCategory::Natural;
}

std::string friendly_block_name(std::string_view block_id) {
    static const std::unordered_map<std::string_view, std::string_view> kRuNames = {
        {"minecraft:air",              "Воздух"},
        {"minecraft:stone",            "Камень"},
        {"minecraft:granite",          "Гранит"},
        {"minecraft:diorite",          "Диорит"},
        {"minecraft:andesite",         "Андезит"},
        {"minecraft:deepslate",        "Глубинный сланец"},
        {"minecraft:tuff",             "Туф"},
        {"minecraft:calcite",          "Кальцит"},
        {"minecraft:grass_block",      "Блок травы (Дёрн)"},
        {"minecraft:dirt",             "Земля"},
        {"minecraft:coarse_dirt",      "Каменистая земля"},
        {"minecraft:podzol",           "Подзол"},
        {"minecraft:mud",              "Грязь"},
        {"minecraft:clay",             "Глина"},
        {"minecraft:sand",             "Песок"},
        {"minecraft:red_sand",         "Красный песок"},
        {"minecraft:gravel",           "Гравий"},
        {"minecraft:snow_block",       "Снег (блок)"},
        {"minecraft:ice",              "Лёд"},
        {"minecraft:packed_ice",       "Плотный лёд"},
        {"minecraft:blue_ice",         "Синий лёд"},
        {"minecraft:obsidian",         "Обсидиан"},
        {"minecraft:bedrock",          "Бедрок"},
        {"minecraft:netherrack",       "Незерак"},
        {"minecraft:soul_sand",        "Песок душ"},
        {"minecraft:basalt",           "Базальт"},
        {"minecraft:blackstone",       "Чернит"},
        {"minecraft:end_stone",        "Эндерняк"},
        {"minecraft:cobblestone",      "Булыжник"},
        {"minecraft:mossy_cobblestone","Замшелый булыжник"},
        {"minecraft:stone_bricks",     "Каменные кирпичи"},
        {"minecraft:deepslate_bricks", "Сланцевые кирпичи"},
        {"minecraft:bricks",           "Кирпич"},
        {"minecraft:sandstone",        "Песчаник"},
        {"minecraft:quartz_block",     "Кварцевый блок"},
        {"minecraft:smooth_quartz",    "Гладкий кварц"},
        {"minecraft:prismarine",       "Призмарин"},
        {"minecraft:white_concrete",   "Белый бетон"},
        {"minecraft:gray_concrete",    "Серый бетон"},
        {"minecraft:black_concrete",   "Чёрный бетон"},
        {"minecraft:terracotta",       "Терракота"},
        {"minecraft:oak_log",          "Дубовое бревно"},
        {"minecraft:spruce_log",       "Еловое бревно"},
        {"minecraft:birch_log",        "Берёзовое бревно"},
        {"minecraft:dark_oak_log",     "Бревно тёмного дуба"},
        {"minecraft:cherry_log",       "Вишнёвое бревно"},
        {"minecraft:oak_planks",       "Дубовые доски"},
        {"minecraft:spruce_planks",    "Еловые доски"},
        {"minecraft:birch_planks",     "Берёзовые доски"},
        {"minecraft:dark_oak_planks",  "Доски тёмного дуба"},
        {"minecraft:cherry_planks",    "Вишнёвые доски"},
        {"minecraft:glass",            "Стекло"},
        {"minecraft:tinted_glass",     "Тонированное стекло"},
        {"minecraft:white_stained_glass", "Белое стекло"},
        {"minecraft:white_wool",       "Белая шерсть"},
        {"minecraft:glowstone",        "Светокамень"},
        {"minecraft:sea_lantern",      "Морской фонарь"},
        {"minecraft:shroomlight",      "Грибосвет"},
        {"minecraft:lantern",          "Фонарь"},
        {"minecraft:soul_lantern",     "Фонарь душ"},
        {"minecraft:torch",            "Факел"},
        {"minecraft:redstone_lamp",    "Редстоун-лампа"},
        {"minecraft:ochre_froglight",  "Охристый квампа"},
        {"minecraft:end_rod",          "Стержень Энда"},
        {"minecraft:oak_leaves",       "Дубовые листья"},
        {"minecraft:spruce_leaves",    "Хвоя ели"},
        {"minecraft:birch_leaves",     "Берёзовые листья"},
        {"minecraft:cherry_leaves",    "Листья вишни"},
        {"minecraft:moss_block",       "Блок мха"},
        {"minecraft:water",            "Вода"},
        {"minecraft:lava",             "Лава"},
        {"minecraft:oak_stairs",       "Дубовые ступени"},
        {"minecraft:oak_slab",         "Дубовая плита"},
        {"minecraft:stone_brick_stairs","Ступени из кам. кирпича"},
        {"minecraft:oak_fence",        "Дубовый забор"},
        {"minecraft:bookshelf",        "Книжная полка"},
        {"minecraft:barrel",           "Бочка"},
        {"minecraft:chest",            "Сундук"},
        {"minecraft:iron_bars",        "Железные прутья"},
    };

    if (auto it = kRuNames.find(block_id); it != kRuNames.end()) {
        return std::string(it->second);
    }

    const std::size_t colon = block_id.find(':');
    const std::string_view raw = (colon != std::string_view::npos) ? block_id.substr(colon + 1) : block_id;
    std::string out;
    out.reserve(raw.size());
    bool cap_next = true;
    for (char ch : raw) {
        if (ch == '_') {
            out.push_back(' ');
            cap_next = true;
        } else if (cap_next) {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
            cap_next = false;
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::vector<std::string> curated_default_block_ids() {
    return {
        // Природа
        "minecraft:air",
        "minecraft:stone",
        "minecraft:deepslate",
        "minecraft:andesite",
        "minecraft:diorite",
        "minecraft:granite",
        "minecraft:tuff",
        "minecraft:grass_block",
        "minecraft:dirt",
        "minecraft:coarse_dirt",
        "minecraft:podzol",
        "minecraft:mud",
        "minecraft:sand",
        "minecraft:red_sand",
        "minecraft:gravel",
        "minecraft:clay",
        "minecraft:snow_block",
        "minecraft:ice",
        "minecraft:packed_ice",
        "minecraft:obsidian",
        "minecraft:bedrock",
        "minecraft:netherrack",
        "minecraft:basalt",
        "minecraft:blackstone",
        "minecraft:end_stone",
        // Дерево
        "minecraft:oak_log",
        "minecraft:spruce_log",
        "minecraft:birch_log",
        "minecraft:dark_oak_log",
        "minecraft:cherry_log",
        "minecraft:oak_planks",
        "minecraft:spruce_planks",
        "minecraft:birch_planks",
        "minecraft:dark_oak_planks",
        "minecraft:cherry_planks",
        // Стройка
        "minecraft:cobblestone",
        "minecraft:mossy_cobblestone",
        "minecraft:stone_bricks",
        "minecraft:deepslate_bricks",
        "minecraft:bricks",
        "minecraft:sandstone",
        "minecraft:quartz_block",
        "minecraft:smooth_quartz",
        "minecraft:prismarine",
        "minecraft:terracotta",
        "minecraft:white_concrete",
        "minecraft:gray_concrete",
        "minecraft:black_concrete",
        // Стекло и цвет
        "minecraft:glass",
        "minecraft:tinted_glass",
        "minecraft:white_stained_glass",
        "minecraft:white_wool",
        // Освещение
        "minecraft:glowstone",
        "minecraft:sea_lantern",
        "minecraft:shroomlight",
        "minecraft:lantern",
        "minecraft:soul_lantern",
        "minecraft:torch",
        "minecraft:redstone_lamp",
        "minecraft:ochre_froglight",
        "minecraft:end_rod",
        // Растения
        "minecraft:oak_leaves",
        "minecraft:spruce_leaves",
        "minecraft:birch_leaves",
        "minecraft:cherry_leaves",
        "minecraft:moss_block",
        // Декор и механизмы
        "minecraft:oak_stairs",
        "minecraft:oak_slab",
        "minecraft:stone_brick_stairs",
        "minecraft:oak_fence",
        "minecraft:bookshelf",
        "minecraft:barrel",
        "minecraft:chest",
        "minecraft:iron_bars",
        // Жидкости
        "minecraft:water",
        "minecraft:lava",
    };
}

} // namespace mmep::desktop
