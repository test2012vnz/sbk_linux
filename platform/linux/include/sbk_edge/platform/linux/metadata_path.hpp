#pragma once

#include <filesystem>
#include <fcntl.h>

namespace sbk::edge::platform::linux {

// O_PATH only. The caller owns the returned descriptor. Paths must be
// canonical and every component must be opened without following links.
[[nodiscard]] int open_metadata_path(const std::filesystem::path& path,
                                     int flags = 0, int directory = AT_FDCWD);

}  // namespace sbk::edge::platform::linux
