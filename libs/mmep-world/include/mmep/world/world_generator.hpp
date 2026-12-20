// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors
#pragma once

#include "mmep/io/result.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::world {

/// Версия генератора тестовых миров (автоматически пересоздаёт устаревшие кэшированные миры).
inline constexpr std::string_view kBenchWorldGeneratorVersion = "v3";

/// Описание встроенного пресета тестового / бенчмарк-мира.
struct BenchWorldPresetInfo {
    std::string_view id;
    std::string_view display_name;
    std::string_view folder_name;
    std::string_view description;
};

/// Параметры процедурной генерации тестового или бенчмарк-мира Minecraft Java.
struct BenchWorldOptions {
    std::filesystem::path output_dir;
    std::string preset = "standard"; // standard|debug-grid|megaworld|modern-26|april-fools|legacy-1.16|legacy-1.12|book-ban
    int chunks = 64;                 // для standard / legacy-1.16 / legacy-1.12 / modern-26 / april-fools
    int regions_side = 5;            // для megaworld (непрерывный континент + дальние острова LOD)
    std::uint64_t seed = 202604ULL;
};

/// Итоговый отчёт генератора.
struct BenchWorldReport {
    std::filesystem::path output_dir;
    std::string preset;
    std::string mc_version;
    std::int32_t data_version = 4189;
    std::size_t chunks_written = 0;
    std::size_t regions_written = 0;
    std::uint64_t seed = 202604ULL;
    double elapsed_ms = 0.0;
};

/// Список всех поддерживаемых встроенных пресетов тестовых миров.
[[nodiscard]] const std::vector<BenchWorldPresetInfo>& bench_world_presets() noexcept;

/// Проверка корректности имени пресета.
[[nodiscard]] bool is_valid_bench_world_preset(std::string_view preset) noexcept;

/// Находит описание пресета по идентификатору (nullptr, если неизвестен).
[[nodiscard]] const BenchWorldPresetInfo* find_bench_world_preset(std::string_view preset) noexcept;

/// Генерирует валидный мир Minecraft Java (`level.dat` + `region/*.mca`) по выбранному пресету.
/// Записывает регионы и `level.dat` атомарно; полностью безопасен для вызова из CLI и Desktop UI.
[[nodiscard]] io::Result<BenchWorldReport> generate_bench_world(const BenchWorldOptions& opts);

} // namespace mmep::world
