#include <sbk_edge/manager/web/secure_input.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::manager::web {
SecureInput::SecureInput(const std::filesystem::path& path, std::size_t max_bytes, bool private_file)
    : SecureInput(path, max_bytes, private_file, ::geteuid(), 0700) {}

SecureInput::SecureInput(const std::filesystem::path& path, std::size_t max_bytes, bool private_file,
        unsigned owner, unsigned directory_mode) : max_bytes_(max_bytes) {
    if (!path.is_absolute() || path.filename().empty() || path.native().find('\0') != std::string::npos) {
        throw std::runtime_error("web_input_rejected");
    }
    const int parent = platform::linux::open_private_directory(path.parent_path(), owner, directory_mode);
    descriptor_ = ::openat(parent, path.filename().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    ::close(parent);
    struct stat value{};
    if (descriptor_ < 0 || ::fstat(descriptor_, &value) != 0 || !S_ISREG(value.st_mode) || value.st_uid != owner ||
        (value.st_mode & 0777) != (private_file ? 0600 : 0644) || value.st_size < 0 ||
        static_cast<std::uintmax_t>(value.st_size) > max_bytes_) {
        if (descriptor_ >= 0) { ::close(descriptor_); }
        descriptor_ = -1;
        throw std::runtime_error("web_input_rejected");
    }
}
SecureInput::~SecureInput() { if (descriptor_ >= 0) { ::close(descriptor_); } }
std::string SecureInput::descriptor_path() const { return "/proc/self/fd/" + std::to_string(descriptor_); }
std::string SecureInput::contents() const {
    std::string result;
    std::array<char, 4096> chunk{};
    std::size_t offset = 0;
    while (true) {
        const auto bytes = ::pread(descriptor_, chunk.data(), chunk.size(), static_cast<off_t>(offset));
        if (bytes < 0 && errno == EINTR) { continue; }
        if (bytes < 0) { throw std::runtime_error("web_input_rejected"); }
        if (bytes == 0) { break; }
        const auto count = static_cast<std::size_t>(bytes);
        if (count > max_bytes_ - offset) { throw std::runtime_error("web_input_rejected"); }
        result.append(chunk.data(), count);
        offset += count;
    }
    return result;
}
}  // namespace sbk::edge::manager::web
