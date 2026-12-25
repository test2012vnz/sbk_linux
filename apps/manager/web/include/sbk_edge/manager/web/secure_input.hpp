#pragma once
#include <filesystem>
#include <string>

namespace sbk::edge::manager::web {
class SecureInput final {
public:
    SecureInput(const std::filesystem::path& path, std::size_t max_bytes, bool private_file = true);
    SecureInput(const std::filesystem::path& path, std::size_t max_bytes, bool private_file,
                unsigned owner, unsigned directory_mode);
    ~SecureInput();
    SecureInput(const SecureInput&) = delete;
    SecureInput& operator=(const SecureInput&) = delete;
    [[nodiscard]] std::string contents() const;
    [[nodiscard]] std::string descriptor_path() const;
private:
    int descriptor_{-1};
    std::size_t max_bytes_{};
};
}  // namespace sbk::edge::manager::web
