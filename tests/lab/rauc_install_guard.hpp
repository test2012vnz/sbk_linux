#pragma once

#include "rauc_install_journal.hpp"
#include "rauc_install_nor.hpp"

#include <sys/statvfs.h>
#include <algorithm>
#include <functional>

namespace sbk::edge::rauc_install_guard {
using namespace boot_effect_lab;
namespace file = root_reader_source;
namespace install = rauc_install_record;
namespace journal = rauc_install_journal;
namespace layout = rauc_install_support;
namespace nor = rauc_install_nor;
namespace disarm = rauc_disarm_record;
namespace native = platform::linux;

inline bool bootstrap_source(std::string_view bytes, std::uint32_t generation, layout::SlotRoles slots,
                             std::string_view active, const Map& state) {
    if (generation != 1 || slots.running != install::Slot::a || !install::sha256(active) ||
        std::any_of(state.begin(), state.end(), [](const auto& variable) {
            const auto& name = variable.first;
            return name.starts_with("SBK_TRIAL_") || name.starts_with("SBK_CONFIRM_") || name.starts_with("SBK_HEALTH_");
        })) { return false; }
    try {
        const auto value = install::parse_json(bytes);
        install::record::exact(value, {"format", "version", "source_slot", "image_sha256"});
        return value.at("format") == "sbk.edge.qemu.initial-last-good" &&
            install::record::integer(value.at("version"), 1) == 1 &&
            value.at("source_slot") == "A" && value.at("image_sha256") == active;
    } catch (...) { return false; }
}

inline std::string bootstrap_confirmation(int journal_fd, std::uint32_t generation, layout::SlotRoles slots,
                                          std::string_view active, std::string_view sector) {
    struct stat receipt{};
    need(::fstatat(journal_fd, "signed-install-receipt.json", &receipt, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT,
         "initial last-good cannot follow a one-shot install");
    const Fd payload(::open("/bundle", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    const auto proof = file::open_file(payload.get(), "sbk-last-good.json");
    const auto info = file::stat(proof.get());
    file::protected_file(info, 0, 0, install::max_record_bytes, false);
    const Fd backing(::open("/dev/vde", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    const auto device = file::stat(backing.get());
    int readonly{};
    struct statvfs volume{};
    need(S_ISBLK(device.st_mode) && device.st_rdev == info.st_dev &&
         !::ioctl(backing.get(), BLKROGET, &readonly) && readonly == 1 &&
         layout::block_serial(::major(device.st_rdev), ::minor(device.st_rdev)) == "SBKLAB-payload" &&
         !::fstatvfs(proof.get(), &volume) && (volume.f_flag & ST_RDONLY), "initial last-good volume must be readonly");
    std::string bytes(static_cast<std::size_t>(info.st_size), '\0');
    need(file::read_at(proof.get(), 0, {reinterpret_cast<unsigned char*>(bytes.data()), bytes.size()}) &&
         file::same(info, file::stat(proof.get())) && bootstrap_source(bytes, generation, slots, active, variables(sector)),
         "initial last-good image proof");
    return install::record::sha(bytes);
}

inline void request_binding(const sbk_lab_guard_request& request, const native::LinuxBootFacts& boot,
                            std::string_view before, layout::SlotRoles slots) {
    const auto old_hash = hash(before.data(), before.size());
    need(request.magic == SBK_LAB_GUARD_MAGIC && request.version == SBK_LAB_GUARD_VERSION &&
        request.offset == SBK_LAB_ENV_OFFSET && request.bytes == SBK_LAB_ENV_BYTES && request.erase_bytes == SBK_LAB_ERASE_BYTES &&
        request.major_number == boot.mtd_major && request.minor_number == boot.mtd_minor &&
        boot.current_bootname == slots.source().name && std::equal(old_hash.begin(), old_hash.end(), request.before_sha256),
        "disarm guard preimage and geometry");
}

inline nor::Proposal guarded_proposal(const sbk_lab_guard_request& request, const native::LinuxBootFacts& boot,
                                      std::string_view before, layout::SlotRoles slots) {
    request_binding(request, boot, before, slots);
    auto proposal = nor::verify_proposal(before, {reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)}, slots);
    need(hs(request.proposed_sector_sha256) == proposal.after.sector_sha256, "disarm guard proposed sector/tail");
    return proposal;
}

inline bool boot_matches(const native::LinuxBootFacts& facts, layout::SlotRoles slots, std::string boot) {
    if (!install::record::uuid(boot) || facts.current_bootname != slots.source().name) { return false; }
    std::erase(boot, '-');
    return hs(facts.boot) == boot;
}

struct WriteResult {
    std::string sector;
    int exit;
};
inline Fd open_guard_log(int directory,std::string_view operation,bool reuse,unsigned uid=0,unsigned gid=0) {
    need(install::record::hex(operation,32),"NOR log operation");const auto parent=file::stat(directory);
    need(S_ISDIR(parent.st_mode)&&parent.st_uid==uid&&parent.st_gid==gid&&!(parent.st_mode&0022),"NOR log directory");
    const auto name="guard-disarm-"+std::string(operation)+".log";
    auto log=high(::openat(directory,name.c_str(),O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|
        (reuse?O_APPEND:(O_CREAT|O_EXCL)),0600));
    if(!reuse){need(!::fchmod(log.get(),0600),"NOR log mode");}
    const auto stamp=file::stat(log.get());struct stat named{};
    need(S_ISREG(stamp.st_mode)&&stamp.st_uid==uid&&stamp.st_gid==gid&&stamp.st_nlink==1&&(stamp.st_mode&07777)==0600&&
        stamp.st_size>=0&&stamp.st_size<=64*1024&&!::fstatat(directory,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)&&file::same(stamp,named),"NOR protected bounded log");
    return log;
}

template<class Prepare, class Check>
inline WriteResult write_guarded(int lease, const native::NorBootPolicy& policy, layout::SlotRoles slots,
                                 std::string_view boot, const std::array<unsigned char, 16>& nonce,
                                 std::string_view before, std::string_view transaction, Prepare prepare, Check check,
                                 std::function<std::int64_t()> deadline = {},std::function<void()> before_send={},bool reuse_log=false,
                                 std::function<void()> final_check={}) {
    rauc_effect_peer::lab_image();
    need(::geteuid() == 0 && ::getegid() == 0 && install::record::uuid(boot) && install::record::hex(hs(nonce), 32),
         "NOR LAB owner scope");
    Clock clock;
    const auto capture = [&] {
        const auto observed = native::capture_linux_nor_boot(policy, window(clock));
        need(observed.boot && boot_matches(observed.boot->facts(), slots, std::string(boot)), "disarm native source boot");
        struct stat mtd{};
        const auto& facts = observed.boot->facts();
        need(!::lstat("/dev/mtd0", &mtd) && S_ISCHR(mtd.st_mode) && ::major(mtd.st_rdev) == facts.mtd_major &&
             ::minor(mtd.st_rdev) == facts.mtd_minor, "disarm native NOR device scope");
        return observed.boot;
    };
    const auto source = capture();
    need(environment() == before, "NOR initial preimage changed");
    const auto operation = hs(nonce);
    auto script = high(::memfd_create("sbk-disarm-transaction", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    write_all(script.get(), transaction);
    need(!::fcntl(script.get(), F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) &&
         ::lseek(script.get(), 0, SEEK_SET) == 0, "seal disarm transaction");
    int descriptors[2];
    need(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, descriptors), "disarm channel");
    auto server = high(descriptors[0]), client = high(descriptors[1]);
    int yes = 1;
    need(!::setsockopt(server.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "disarm request credentials");
    Fd run(::open("/run",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));auto log=open_guard_log(run.get(),operation,reuse_log);
    const auto process = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0)));
    const auto issued = clock.now();
    need(issued.has_value(), "disarm clock");
    const update::UpdateWindow grant{clock, *issued, issued->monotonic_ms + 5000, 5, {}};
    Child writer;
    spawn(writer, client.get(), script.get(), process.get(), lease, log.get());
    sbk_lab_guard_request request{};
    request_from(server.get(), writer.pid, request);
    struct stat actual{};
    const auto inherited = "/proc/" + std::to_string(writer.pid) + "/fd/6";
    need(!::stat(inherited.c_str(), &actual) && file::same(file::stat(lease), actual), "disarm inherited lease");
    request_binding(request, source->facts(), before, slots);
    const auto proposed_sector = std::string(reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)) +
                                 std::string(before.substr(SBK_LAB_ENV_BYTES));
    need(hs(request.proposed_sector_sha256) == install::record::sha(proposed_sector), "NOR proposed sector/tail binding");
    check();
    need(grant.live() && environment() == before, "NOR context before intent");
    prepare(request, source->facts());
    check();
    const auto latest = capture();
    need(latest->facts().mtd_major == request.major_number && latest->facts().mtd_minor == request.minor_number &&
         grant.live() && environment() == before,
         "disarm context changed before grant");
    check();
    if(before_send){before_send();check();need(grant.live()&&environment()==before,"NOR dispatch witness outlived context");}
    if(final_check){final_check();}
    const auto effective_deadline=deadline?std::min(grant.deadline_ms,deadline()):grant.deadline_ms;
    const auto final_sample=grant.sample();
    need(final_sample&&effective_deadline>final_sample->monotonic_ms,"NOR source proof expired before grant");

    sbk_lab_guard_reply reply{};
    reply.magic = SBK_LAB_GUARD_MAGIC;
    reply.version = SBK_LAB_GUARD_VERSION;
    reply.issued_monotonic_ms = issued->monotonic_ms;
    reply.issued_boottime_ms = issued->boottime_ms;
    reply.deadline_ms = effective_deadline;
    reply.suspend_ms = 5;
    const auto request_hash = hash(&request, sizeof(request));
    std::copy(request_hash.begin(), request_hash.end(), reply.request_sha256);
    std::copy(nonce.begin(), nonce.end(), reply.operation);
    std::copy(boot.begin(), boot.end(), reply.boot_id);
    writer.permit_sent = true;
    need(::send(server.get(), &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(reply)),
         "disarm grant reply");
    const auto exit = writer.join();
    (void)capture();
    const auto after = environment();
    return {after, exit};
}

// The factory sees the final install intent after the Parent has verified the
// exact proposed NOR sector, and before a disarm record or grant is published.
template<class OpenJournal, class Check>
inline disarm::Receipt apply_with_journal(int lease, const native::NorBootPolicy& policy, layout::SlotRoles slots,
        install::Intent& proposed, std::string_view confirmation, std::string_view before,
        OpenJournal open_journal, Check check, std::function<std::int64_t()> deadline = {}) {
    rauc_effect_peer::lab_image();
    need(::geteuid() == 0 && ::getegid() == 0 && slots.running == proposed.source, "disarm LAB owner scope");
    const auto initial = nor::stamp(before, slots);
    need(initial.source_attempts > 0 && environment() == before, "disarm initial NOR scope");
    std::array<unsigned char, 16> nonce{};
    need(::RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) == 1, "disarm operation entropy");
    const journal::Journal* owner{};
    const auto prepare = [&](const install::NorStamp& after) {
        proposed.nor_before = after;
        owner = &open_journal(proposed);
        return owner->prepare_disarm(disarm::bind(proposed, hs(nonce), std::string(confirmation), initial), initial);
    };
    if (!initial.target_attempts) {
        check();
        need(environment() == before && prepare(initial) == journal::DisarmBegin::already_disabled && environment() == before,
             "disarm readonly proof");
        check();
        return owner->complete_disarm(proposed.generation, proposed.boot, proposed.source, initial, true, false);
    }
    std::optional<nor::Proposal> proposal;
    const auto transaction = std::string(slots.target().counter) + " 0\n";
    const auto result = write_guarded(lease, policy, slots, proposed.boot, nonce, before, transaction,
        [&](const auto& request, const auto& boot) {
            proposal = guarded_proposal(request, boot, before, slots);
            need(prepare(proposal->after) == journal::DisarmBegin::write_required, "disarm fresh durable intent");
        }, check, std::move(deadline));
    const auto observed = nor::stamp(result.sector, slots);
    const auto receipt = owner->complete_disarm(proposed.generation, proposed.boot, proposed.source, observed, true, result.exit != 0);
    need(proposal && result.sector == proposal->after_sector && result.exit == 0 && receipt.outcome == disarm::DisarmReadback::disabled,
         "disarm writer result; inspect durable journal");
    return receipt;
}

template<class Check>
inline disarm::Receipt apply(const journal::Journal& owner, int lease, const native::NorBootPolicy& policy,
                             layout::SlotRoles slots, install::Intent& proposed, std::string_view confirmation,
                             std::string_view before, Check check) {
    return apply_with_journal(lease,policy,slots,proposed,confirmation,before,
        [&](const auto&) -> const journal::Journal& { return owner; },std::move(check));
}

}  // namespace sbk::edge::rauc_install_guard
