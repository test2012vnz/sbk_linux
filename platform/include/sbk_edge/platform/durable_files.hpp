#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::platform {

enum class FileError { none, invalid_path, missing, exists, unsafe, locked, io, no_space, limit, unsupported };
struct FileResult {
    FileError error{FileError::none};
    [[nodiscard]] bool ok() const noexcept { return error == FileError::none; }
};
struct FileBytes : FileResult { std::string bytes; };
struct FileRead : FileResult { std::size_t bytes{}; };
struct FileEntry { std::string name; bool directory{}; std::uint64_t bytes{}; };
struct FileEntries : FileResult { std::vector<FileEntry> entries; };
struct FileSpace : FileResult { std::uint64_t available_bytes{}; };

// Serial owner only. Paths are root-relative; an empty path denotes the root
// for list/sync only. Implementations hold the root and exclusive owner lock.
class DurableFiles {
public:
    virtual ~DurableFiles() = default;
    [[nodiscard]] virtual FileResult check_root() = 0;
    [[nodiscard]] virtual FileResult create_directory(std::string_view path) = 0;
    // Exclusive regular-file create, full write, file sync and checked close.
    [[nodiscard]] virtual FileResult write_new(std::string_view path, std::string_view bytes) = 0;
    [[nodiscard]] virtual FileBytes read(std::string_view path, std::size_t max_bytes) = 0;
    // No intermediate byte buffer. On error returns zero bytes, but output may
    // contain partial data. The caller owns cleanup of the entire buffer.
    [[nodiscard]] virtual FileRead read_into(std::string_view, std::span<char>) {
        return {{FileError::unsupported}, 0};
    }
    [[nodiscard]] virtual FileResult sync_directory(std::string_view path) = 0;
    [[nodiscard]] virtual FileResult publish_directory(std::string_view from, std::string_view to) = 0;
    // Atomic name replacement only: caller must sync the containing directory.
    [[nodiscard]] virtual FileResult replace_file(std::string_view from, std::string_view to) = 0;
    [[nodiscard]] virtual FileResult remove_file(std::string_view path) = 0;
    [[nodiscard]] virtual FileResult remove_directory(std::string_view path) = 0;
    [[nodiscard]] virtual FileEntries list(std::string_view path, std::size_t max_entries) = 0;
    [[nodiscard]] virtual FileSpace space() = 0;
};
}  // namespace sbk::edge::platform
