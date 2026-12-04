#pragma once
#include "boot_effect_record.hpp"
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <regex>
#include <utility>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>

namespace sbk::edge::rauc_health_no_effect {
namespace record = boot_effect_record;
using Json = nlohmann::json;
using Cut = std::function<void(std::string_view)>;
inline void need(bool value) { if (!value) { throw std::runtime_error("health_no_effect_journal"); } }
class Journal {
    struct Fd {
        explicit Fd(int value) : value(value) {} ~Fd() { if (value >= 0) { (void)::close(value); } }
        Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete; int value;
    };
public:
    // Root calls this before spawning any writer, with a newly acquired owner
    // lease. Locking a duplicate shared with a live writer is not quiescence.
    // Unit files may use their own pinned uid/gid, without any hardware grant.
    Journal(int directory, int lease, unsigned uid = 0, unsigned gid = 0, Cut cut = {})
        : directory_(::fcntl(directory, F_DUPFD_CLOEXEC, 3)), uid_(uid), gid_(gid), cut_(std::move(cut)) {
        struct stat root{}, held{}, named{};
        need(directory_.value >= 0 && !::fstat(directory_.value, &root) && S_ISDIR(root.st_mode) &&
            root.st_uid == uid_ && root.st_gid == gid_ && (root.st_mode & 07777) == 0700 &&
            lease >= 0 && !::fstat(lease, &held) && !::fstatat(directory_.value, "owner.lock", &named, AT_SYMLINK_NOFOLLOW) &&
            S_ISREG(held.st_mode) && held.st_dev == named.st_dev && held.st_ino == named.st_ino && held.st_uid == uid_ && held.st_gid == gid_ &&
            held.st_nlink == 1 && (held.st_mode & 07777) == 0600 && !::flock(lease, LOCK_EX | LOCK_NB));
    }
    Json resolve(const std::string& operation, const std::string& actual_boot, const std::string& sector_sha) {
        const auto prefix = checked(operation); const auto intent_bytes = validate(prefix, actual_boot, sector_sha);
        const auto name = prefix + "outcome.json", stage = prefix + "outcome.next";
        if (exists(name)) {
            need(!exists(stage)); const auto out = record::parse(read(name), record::Kind::no_effect);
            need(out && record::same_no_effect(intent_bytes, *out)); sync(); return *out;
        }
        need(!exists(stage));
        const Json out{{"format", "sbk.edge.nor-guard-lab-no-effect"}, {"version", 1}, {"operation", operation}, {"boot", actual_boot},
            {"intent_sha256", record::sha(intent_bytes)}, {"observed_sha256", sector_sha}, {"outcome", "unchanged_observed"},
            {"child_quiesced", true}, {"no_regrant", true}, {"completion_ack_used", false}, {"production_admission", false}};
        need(record::same_no_effect(intent_bytes, out)); const auto bytes = out.dump() + '\n';
        Fd file(::openat(directory_.value, stage.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        need(file.value >= 0); point("staging_created"); std::size_t offset{}; unsigned retries{};
        while (offset < bytes.size()) {
            const auto count = ::write(file.value, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR && ++retries <= 32) { continue; }
            need(count > 0); offset += static_cast<std::size_t>(count);
        }
        point("staging_written"); need(!::fsync(file.value)); point("staging_synced");
        need(!::syscall(SYS_renameat2, directory_.value, stage.c_str(), directory_.value, name.c_str(), RENAME_NOREPLACE));
        point("outcome_renamed"); sync(); point("directory_synced"); return out;
    }
    unsigned recover_staging(const std::string& actual_boot, const std::string& sector_sha,
                             const std::function<bool(std::string_view)>& validated_extra = {}) {
        const int descriptor = ::openat(directory_.value, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC); need(descriptor >= 0);
        using Directory = std::unique_ptr<DIR, int(*)(DIR*)>; Directory directory(::fdopendir(descriptor), ::closedir);
        if (!directory) { (void)::close(descriptor); need(false); }
        std::vector<std::string> operations; unsigned entries{}; bool other_transaction{}, unknown{};
        const std::regex pattern("healthy-([0-9a-f]{32})-outcome\\.next");
        const std::regex known("(owner\\.lock|signed-install-receipt\\.json|health-admission-[0-9a-f]{32}\\.json|healthy-[0-9a-f]{32}-(intent|receipt|outcome)\\.json|(rauc|recovery)-[0-9a-f]{32}-(intent|receipt)\\.json)");
        for (;;) {
            errno = 0; const auto* entry = ::readdir(directory.get()); if (!entry) { need(errno == 0); break; }
            const std::string name(entry->d_name); if (name == "." || name == "..") { continue; }
            need(++entries <= 256); std::smatch matched;
            if (std::regex_match(name, matched, pattern)) { operations.push_back(matched[1].str()); }
            else if (name == "health-gc.json" || name == "health-gc.next.json") { other_transaction = true; }
            else if (!std::regex_match(name, known) && !(validated_extra && validated_extra(name))) { unknown = true; }
        }
        need(operations.size() <= 1); // One serial operation; ambiguity is not GC.
        if (!operations.empty()) { need(!unknown && !other_transaction); }
        for (const auto& operation : operations) {
            const auto prefix = checked(operation); (void)validate(prefix, actual_boot, sector_sha);
            need(!exists(prefix + "outcome.json")); (void)read(prefix + "outcome.next", true);
            need(!::unlinkat(directory_.value, (prefix + "outcome.next").c_str(), 0)); sync();
            (void)resolve(operation, actual_boot, sector_sha);
        }
        return static_cast<unsigned>(operations.size());
    }
private:
    static std::string checked(const std::string& operation) { need(record::hex(operation, 32)); return "healthy-" + operation + '-'; }
    bool exists(const std::string& name) const {
        struct stat stamp{}; if (!::fstatat(directory_.value, name.c_str(), &stamp, AT_SYMLINK_NOFOLLOW)) { return true; }
        need(errno == ENOENT); return false;
    }
    std::string validate(const std::string& prefix, const std::string& boot, const std::string& sector_sha) const {
        need(record::uuid(boot) && record::hex(sector_sha, 64) && !exists(prefix + "receipt.json"));
        const auto bytes = read(prefix + "intent.json"); const auto intent = record::parse(bytes, record::Kind::intent);
        need(intent && intent->at("version") == 4 && prefix == checked(intent->at("operation").get<std::string>()) &&
            intent->at("boot") == boot && intent->at("before") == sector_sha && intent->at("after") != sector_sha);
        return bytes;
    }
    std::string read(const std::string& name, bool empty = false) const {
        Fd file(::openat(directory_.value, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        struct stat before{}, after{}, named{};
        need(file.value >= 0 && !::fstat(file.value, &before) && S_ISREG(before.st_mode) && before.st_uid == uid_ && before.st_gid == gid_ &&
            (before.st_mode & 07777) == 0600 && before.st_nlink == 1 && before.st_size >= (empty ? 0 : 1) && before.st_size <= 4096);
        std::string result(static_cast<std::size_t>(before.st_size), '\0'); std::size_t offset{}; unsigned retries{};
        while (offset < result.size()) {
            const auto count = ::read(file.value, result.data() + offset, result.size() - offset);
            if (count < 0 && errno == EINTR && ++retries <= 32) { continue; }
            need(count > 0); offset += static_cast<std::size_t>(count);
        }
        char extra{};
        need(::read(file.value, &extra, 1) == 0 && !::fstat(file.value, &after) && !::fstatat(directory_.value, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) &&
            before.st_dev == named.st_dev && before.st_ino == named.st_ino && before.st_mode == after.st_mode && before.st_uid == after.st_uid && before.st_gid == after.st_gid &&
            before.st_nlink == after.st_nlink && before.st_size == after.st_size && before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
            before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec);
        return result;
    }
    void sync() { need(!::fsync(directory_.value)); }
    void point(std::string_view name) { if (cut_) { cut_(name); } }
    Fd directory_; unsigned uid_, gid_; Cut cut_;
};
} // namespace sbk::edge::rauc_health_no_effect
