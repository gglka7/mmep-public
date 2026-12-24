// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <cstdint>
#include <filesystem>

namespace mmep::desktop {

// Инициализирует логирование в консоль + ротируемый файл (flush_on info),
// чтобы логи сохранялись даже при запуске портабла двойным кликом или жёстком OOM-kill.
// Возвращает фактический путь к активному лог-файлу.
[[nodiscard]] std::filesystem::path init_desktop_logging(
    const std::filesystem::path& explicit_log_path = {});

// Возвращает текущее потребление резидентной памяти (RSS) процесса в байтах (0 если недоступно).
[[nodiscard]] std::uint64_t get_process_rss_bytes() noexcept;

// Возвращает общий объём физической RAM системы в байтах (0 если недоступно).
[[nodiscard]] std::uint64_t get_system_total_ram_bytes() noexcept;

// Возвращает безопасный мягкий предел RSS процесса для предотвращения OOM-kill ядром.
[[nodiscard]] std::uint64_t compute_safe_rss_budget_bytes() noexcept;

// Настраивает системный аллокатор для многопоточного стриминга (устраняет раздувание glibc-арен).
void configure_allocator_for_streaming() noexcept;

// Возвращает освободившиеся страницы кучи операционной системе (malloc_trim / _heapmin).
void release_unused_heap_memory() noexcept;

} // namespace mmep::desktop
