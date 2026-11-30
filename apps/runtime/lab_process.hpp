#pragma once

#include <chrono>
#include <filesystem>
#include <optional>

namespace sbk::edge::config { enum class HardwareCapacityProfile; }
namespace sbk::edge::runtime {
[[nodiscard]] int run_lab_process(const std::filesystem::path& hardware_config,
                                 std::optional<std::chrono::milliseconds> duration,
                                 config::HardwareCapacityProfile capacity);
}  // namespace sbk::edge::runtime
