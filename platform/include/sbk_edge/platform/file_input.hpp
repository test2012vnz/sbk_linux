#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

namespace sbk::edge::platform {

enum class FileInputError { inaccessible, not_regular, too_large, read_failed, invalid_limit };
struct FileInputResult {
    std::string bytes;
    std::optional<FileInputError> error;
    [[nodiscard]] bool successful() const noexcept { return !error; }
};

// Read a pinned, verified regular file, including through a symlink. No pathname
// check followed by an unrelated readable open; no partial bytes on failure.
// Limit is supplied by the caller. Linux requires descriptor access via procfs.
[[nodiscard]] FileInputResult read_regular_file(const std::filesystem::path& path, std::size_t max_bytes);

}  // namespace sbk::edge::platform
