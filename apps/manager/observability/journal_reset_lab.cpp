#include "journal_reset_lab.hpp"

#include <array>
#include <chrono>
#include <fcntl.h>
#include <openssl/rand.h>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace sbk::edge::manager::development {
namespace {
OwnerId session_id() {
    std::array<unsigned char, 16> entropy{};
    if (RAND_bytes(entropy.data(), static_cast<int>(entropy.size())) != 1) {
        throw std::runtime_error("op02_reset_session");
    }
    constexpr char hex[] = "0123456789abcdef";
    OwnerId id{};
    for (std::size_t i = 0; i < entropy.size(); ++i) {
        id[2 * i] = hex[entropy[i] >> 4U];
        id[2 * i + 1] = hex[entropy[i] & 15U];
    }
    if (!valid_owner_id(id)) { throw std::runtime_error("op02_reset_session"); }
    return id;
}

std::string_view cut_name(JournalResetCut cut) noexcept {
    switch (cut) {
    case JournalResetCut::before_quiesce: return "before-quiesce";
    case JournalResetCut::before_purge: return "before-purge";
    case JournalResetCut::before_sync: return "before-sync";
    case JournalResetCut::after_sync: return "after-sync";
    case JournalResetCut::after_verify: return "after-verify";
    }
    return {};
}
}

std::shared_ptr<JournalResetParticipant> make_journal_reset_lab(
    const std::filesystem::path& directory, const std::filesystem::path& cut_directory) {
    JournalResetParticipant::LabBarrier barrier;
    if (!cut_directory.empty()) {
        struct stat dir{};
        if (!cut_directory.is_absolute() || std::filesystem::canonical(cut_directory) != cut_directory ||
            cut_directory == directory || ::lstat(cut_directory.c_str(), &dir) != 0 ||
            !S_ISDIR(dir.st_mode) || dir.st_uid != ::geteuid() || (dir.st_mode & 07777U) != 0700) {
            throw std::invalid_argument("op02_reset_cut_directory");
        }
        barrier = [cut_directory](JournalResetCut cut, std::stop_token stop) {
            using namespace std::chrono_literals;
            const auto name = std::string(cut_name(cut));
            const auto pause = cut_directory / ("pause-" + name);
            if (!std::filesystem::exists(pause)) { return true; }
            const auto reached = cut_directory / ("reached-" + name);
            const int fd = ::open(reached.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0 || ::close(fd) != 0) { return false; }
            const auto deadline = std::chrono::steady_clock::now() + 15s;
            while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
                if (!std::filesystem::exists(pause)) { return true; }
                std::this_thread::sleep_for(10ms);
            }
            return false;
        };
    }
    return std::make_shared<JournalResetParticipant>(directory, session_id(), std::move(barrier));
}
}  // namespace sbk::edge::manager::development
