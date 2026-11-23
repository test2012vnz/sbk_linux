#pragma once

#include <chrono>
#include <filesystem>
#include <optional>

namespace sbk::edge::runtime {
[[nodiscard]] int run_lab_process(const std::filesystem::path& config,
                                 std::optional<std::chrono::milliseconds> duration);
}  // namespace sbk::edge::runtime
