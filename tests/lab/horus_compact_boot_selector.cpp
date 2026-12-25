#include <sbk_edge/platform/linux/emmc_boot_state.hpp>
#include <array>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char** argv) {
    namespace emmc = sbk::edge::platform::linux;
    if (argc != 2) { return 2; }
    // The selector emulates the U-Boot effect on a closed RKFW disk model.
    // Its descriptor may only refer to a private regular file of the exact size.
    const int fd = ::open(argv[1], O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    struct stat stamp{};
    if (fd < 0 || ::fstat(fd, &stamp) || !S_ISREG(stamp.st_mode) || stamp.st_size != 256000000 ||
        stamp.st_uid != ::geteuid() || stamp.st_nlink != 1 || (stamp.st_mode & 0077)) { return 2; }
    constexpr off_t misc_offset = 32768 * emmc::emmc_boot_sector_bytes;
    const auto offset = [](std::size_t index) {
        return misc_offset + static_cast<off_t>((index + 1) * emmc::emmc_boot_record_spacing);
    };
    emmc::EmmcBootJournal journal{};
    for (std::size_t i = 0; i < journal.size(); ++i) {
        if (::pread(fd, journal[i].data(), journal[i].size(), offset(i)) != static_cast<ssize_t>(journal[i].size())) { return 3; }
    }
    const auto state = emmc::decode_emmc_boot_journal(journal);
    if (!state) { return 3; }
    const bool trial = state->remaining_trials != 0;
    auto slot = state->stable.slot;
    if (trial) {
        slot = emmc::emmc_other_slot(slot);
        for (std::size_t i = 2; i < journal.size(); ++i) {
            const auto ticket = emmc::decode_emmc_boot_record(emmc::EmmcBootRecordKind::trial, journal[i]);
            if (ticket && ticket->slot == slot && ticket->generation == state->stable.generation) {
                const emmc::EmmcBootSector consumed{};
                if (::pwrite(fd, consumed.data(), consumed.size(), offset(i)) != static_cast<ssize_t>(consumed.size()) || ::fsync(fd)) { return 4; }
                const auto readback = ::pread(fd, journal[i].data(), journal[i].size(), offset(i));
                if (readback != static_cast<ssize_t>(consumed.size()) || journal[i] != consumed) { return 4; }
                break;
            }
        }
        const auto updated = emmc::decode_emmc_boot_journal(journal);
        if (!updated || updated->stable != state->stable || updated->remaining_trials + 1 != state->remaining_trials) { return 4; }
    }
    if (::close(fd)) { return 4; }
    std::cout << emmc::emmc_boot_name(slot) << ' ' << trial << ' ' << state->stable.generation << ' '
              << state->remaining_trials - static_cast<unsigned>(trial) << '\n';
}
