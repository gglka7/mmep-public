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
    std::string preset = "standard"; // standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld
    int chunks = 64;                 // для standard / legacy-1.16 / legacy-1.12
    int regions_side = 5;            // для megaworld (5 -> 5x5 = 25 регионов .mca)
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
