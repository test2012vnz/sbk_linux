#pragma once

#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

#define CHECK(condition) do { if (!(condition)) { throw std::runtime_error{#condition}; } } while (false)

class TempDirectory final {
public:
    TempDirectory() {
        auto name = (std::filesystem::temp_directory_path() / "sbk-op02-test.XXXXXX").string();
        const char* directory = ::mkdtemp(name.data());
        CHECK(directory != nullptr);
        path_ = directory;
    }
    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};
