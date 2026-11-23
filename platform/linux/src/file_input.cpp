#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sbk_edge/platform/file_input.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform {
namespace {
constexpr unsigned max_interrupted_calls = 32;
constexpr std::size_t read_chunk_bytes = 4096;

class FileDescriptor final {
public:
    explicit FileDescriptor(int descriptor) : descriptor_(descriptor) {}
    ~FileDescriptor() { (void)close(); }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    [[nodiscard]] int get() const noexcept { return descriptor_; }
    [[nodiscard]] bool close() noexcept {
        const auto descriptor = std::exchange(descriptor_, -1);
        if (descriptor < 0) { return true; }
        // Linux releases the descriptor even on EINTR; retrying could close an
        // unrelated descriptor subsequently allocated by another thread.
        return ::close(descriptor) == 0 || errno == EINTR;
    }
private:
    int descriptor_;
};
int open_file(const char* path, int flags) {
    for (unsigned attempt = 0; attempt < max_interrupted_calls; ++attempt) {
        const auto descriptor = ::open(path, flags);
        if (descriptor >= 0 || errno != EINTR) { return descriptor; }
    }
    return -1;
}
bool inspect_file(int descriptor, struct stat& metadata) {
    for (unsigned attempt = 0; attempt < max_interrupted_calls; ++attempt) {
        if (::fstat(descriptor, &metadata) == 0) { return true; }
        if (errno != EINTR) { return false; }
    }
    return false;
}
FileInputResult failed(FileInputError error) { return {{}, error}; }
}

FileInputResult read_regular_file(const std::filesystem::path& path, std::size_t max_bytes) {
    if (max_bytes == 0 || max_bytes == std::numeric_limits<std::size_t>::max()) {
        return failed(FileInputError::invalid_limit);
    }
    if (path.empty() || path.native().find('\0') != std::string::npos) { return failed(FileInputError::inaccessible); }
    // O_PATH obtains a reference without opening a FIFO/device for I/O.
    FileDescriptor pinned(open_file(path.c_str(), O_PATH | O_CLOEXEC));
    if (pinned.get() < 0) { return failed(FileInputError::inaccessible); }
    struct stat identity{};
    if (!inspect_file(pinned.get(), identity)) { return failed(FileInputError::inaccessible); }
    if (!S_ISREG(identity.st_mode)) { return failed(FileInputError::not_regular); }

    const auto descriptor_path = "/proc/self/fd/" + std::to_string(pinned.get());
    FileDescriptor input(open_file(descriptor_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    if (input.get() < 0) { return failed(FileInputError::inaccessible); }
    struct stat opened{};
    if (!inspect_file(input.get(), opened) || !S_ISREG(opened.st_mode) || opened.st_dev != identity.st_dev ||
        opened.st_ino != identity.st_ino || opened.st_size < 0) { return failed(FileInputError::inaccessible); }
    const auto size_hint = static_cast<std::uintmax_t>(opened.st_size);
    if (size_hint > max_bytes) { return failed(FileInputError::too_large); }

    std::string bytes;
    bytes.reserve(static_cast<std::size_t>(size_hint));
    std::array<char, read_chunk_bytes> chunk{};
    unsigned interrupted = 0;
    const auto ceiling = max_bytes + 1;
    while (bytes.size() < ceiling) {
        const auto amount = std::min(chunk.size(), ceiling - bytes.size());
        const auto count = ::read(input.get(), chunk.data(), amount);
        if (count == 0) { break; }
        if (count < 0) {
            if (errno == EINTR && ++interrupted < max_interrupted_calls) { continue; }
            return failed(FileInputError::read_failed);
        }
        interrupted = 0;
        bytes.append(chunk.data(), static_cast<std::size_t>(count));
    }
    if (bytes.size() > max_bytes) { return failed(FileInputError::too_large); }
    const bool input_closed = input.close();
    const bool pin_closed = pinned.close();
    if (!input_closed || !pin_closed) { return failed(FileInputError::read_failed); }
    return {std::move(bytes), {}};
}

}  // namespace sbk::edge::platform
