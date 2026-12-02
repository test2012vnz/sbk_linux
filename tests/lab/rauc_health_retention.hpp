#pragma once
#include "boot_effect_record.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>

namespace sbk::edge::rauc_health_retention {
namespace record = boot_effect_record;
namespace channel = update::development;
using Json = nlohmann::json;
inline constexpr std::size_t scan_limit = 256, ready_limit = 124, batch_limit = 12;
inline constexpr const char* manifest_name = "health-gc.json";
inline constexpr const char* staging_name = "health-gc.next.json";
inline void need(bool value) { if (!value) { throw std::runtime_error("health_journal_retention"); } }
struct Pins { std::string boot, marker_boot, marker_operation; };
struct Result { std::size_t before{}, after{}, removed{}, transactions{}; bool recovered{}, staging_removed{}; };
using Cut = std::function<void(std::string_view, std::size_t)>;
inline std::string compact(std::string boot) { need(record::uuid(boot)); std::erase(boot, '-'); return boot; }
inline std::string sha(std::string_view bytes) {
    return record::sha(bytes);
}
inline record::Kind kind(const std::string& name) {
    return name.ends_with("-outcome.json") ? record::Kind::no_effect : name.ends_with("-intent.json") ? record::Kind::intent : record::Kind::receipt;
}
inline Json json(std::string_view bytes) {
    need(!bytes.empty() && bytes.size() <= 4096); std::vector<std::set<std::string>> objects; unsigned events{};
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& item) {
        need(depth <= 4 && ++events <= 256);
        if (event == Json::parse_event_t::object_start) { objects.emplace_back(); }
        else if (event == Json::parse_event_t::key) { need(!objects.empty() && objects.back().insert(item.get<std::string>()).second); }
        else if (event == Json::parse_event_t::object_end) { objects.pop_back(); }
        return true;
    });
}
struct File { std::string bytes; };
using Files = std::map<std::string, File>;
class Journal {
    struct Fd {
        explicit Fd(int fd = -1) : value(fd) {} ~Fd() { if (value >= 0) { (void)::close(value); } }
        Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete;
        int value;
    };
    struct CloseDir { void operator()(DIR* value) const { (void)::closedir(value); } };
    struct Pair { std::string boot, admission; std::optional<Json> intent, receipt, outcome; std::string intent_name, terminal_name; };
    struct Analysis { std::map<std::string, Pair> pairs; std::map<std::string, Json> admissions; };
public:
    // The actual Root owner supplies literal uid/gid0. Unit fixtures may pin
    // their own uid/gid without gaining any device or Root execution role.
    Journal(int directory, int lease, unsigned uid = 0, unsigned gid = 0, Cut cut = {})
        : directory_(::fcntl(directory, F_DUPFD_CLOEXEC, 3)), uid_(uid), gid_(gid), cut_(std::move(cut)) {
        struct stat root{}, locked{}, named{};
        need(directory_.value >= 0 && !::fstat(directory_.value, &root) && S_ISDIR(root.st_mode) && root.st_uid == uid_ && root.st_gid == gid_ && (root.st_mode & 07777) == 0700);
        need(lease >= 0 && !::fstat(lease, &locked) && !::fstatat(directory_.value, "owner.lock", &named, AT_SYMLINK_NOFOLLOW));
        need(S_ISREG(locked.st_mode) && locked.st_dev == named.st_dev && locked.st_ino == named.st_ino && locked.st_uid == uid_ && locked.st_gid == gid_ &&
            (locked.st_mode & 07777) == 0600 && locked.st_nlink == 1 && !::flock(lease, LOCK_EX | LOCK_NB));
    }
    Result collect(const Pins& pins) {
        need(record::uuid(pins.boot));
        need((pins.marker_boot.empty() && pins.marker_operation.empty()) || (record::uuid(pins.marker_boot) && record::hex(pins.marker_operation, 32)));
        Result result; auto files = scan(); result.before = files.size();
        if (files.contains(staging_name)) {
            need(!files.contains(manifest_name)); remove(staging_name); sync(); result.staging_removed = true;
            files = scan();
        }
        if (files.contains(manifest_name)) { apply(json(files.at(manifest_name).bytes), pins); result.recovered = true; files = scan(); }
        for (std::size_t iteration = 0; iteration <= scan_limit; ++iteration) {
            const auto parsed = analyze(files); Json entries = Json::array();
            if (!pins.marker_operation.empty()) { need(parsed.pairs.contains(pins.marker_operation) && parsed.pairs.at(pins.marker_operation).boot == pins.marker_boot && parsed.pairs.at(pins.marker_operation).receipt.has_value()); }
            for (const auto& [operation, pair] : parsed.pairs) {
                if ((!pair.receipt && !pair.outcome) || pinned(pins, pair.boot, operation)) { continue; }
                if (entries.size() + 2 > batch_limit) { break; }
                for (const auto& name : {pair.intent_name, pair.terminal_name}) {
                    entries.push_back(Json{{"name", name}, {"sha256", sha(files.at(name).bytes)}, {"boot", pair.boot}, {"operation", operation}});
                }
            }
            for (const auto& [boot, admitted] : parsed.admissions) {
                (void)admitted;
                if (entries.size() == batch_limit) { break; }
                const bool referenced = std::any_of(parsed.pairs.begin(), parsed.pairs.end(), [&](const auto& pair) { return pair.second.boot == boot; });
                if (pinned(pins, boot, {}) || referenced) { continue; }
                const auto name = "health-admission-" + compact(boot) + ".json";
                entries.push_back(Json{{"name", name}, {"sha256", sha(files.at(name).bytes)}, {"boot", boot}, {"operation", nullptr}});
            }
            if (entries.empty()) { need(files.size() <= ready_limit); result.after = files.size(); return result; }
            need(iteration < scan_limit);
            const bool outcomes = std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.at("name").template get<std::string>().ends_with("-outcome.json"); });
            const Json transaction{{"format", "sbk.edge.native-health-gc"}, {"version", outcomes ? 2 : 1}, {"files", entries}};
            prepare(transaction); apply(transaction, pins); result.removed += entries.size(); ++result.transactions; files = scan();
        }
        throw std::runtime_error("health_retention_iteration_limit");
    }
private:
    static bool pinned(const Pins& pins, const std::string& boot, const std::string& operation) {
        return boot == pins.boot || (!pins.marker_boot.empty() && boot == pins.marker_boot) || (!operation.empty() && operation == pins.marker_operation);
    }
    void point(std::string_view name, std::size_t index = 0) { if (cut_) { cut_(name, index); } }
    void sync() { need(!::fsync(directory_.value)); }
    void remove(const std::string& name) { need(!::unlinkat(directory_.value, name.c_str(), 0)); }
    File read(const std::string& name) const {
        Fd file(::openat(directory_.value, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC)); struct stat before{}, after{}, named{};
        need(file.value >= 0 && !::fstat(file.value, &before) && S_ISREG(before.st_mode) && before.st_uid == uid_ && before.st_gid == gid_ &&
            (before.st_mode & 07777) == 0600 && before.st_nlink == 1 && before.st_size >= 0 && before.st_size <= 4096);
        need(before.st_size > 0 || name == "owner.lock" || name == staging_name);
        File result; result.bytes.resize(static_cast<std::size_t>(before.st_size)); std::size_t offset{}; unsigned retries{};
        while (offset < result.bytes.size()) {
            const auto count = ::read(file.value, result.bytes.data() + offset, result.bytes.size() - offset);
            if (count < 0 && errno == EINTR && ++retries <= 32) { continue; }
            need(count > 0); offset += static_cast<std::size_t>(count);
        }
        char extra{}; need(::read(file.value, &extra, 1) == 0 && !::fstat(file.value, &after) && !::fstatat(directory_.value, name.c_str(), &named, AT_SYMLINK_NOFOLLOW));
        need(before.st_dev == named.st_dev && before.st_ino == named.st_ino && before.st_mode == after.st_mode && before.st_uid == after.st_uid &&
            before.st_gid == after.st_gid && before.st_nlink == after.st_nlink && before.st_size == after.st_size &&
            before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
            before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec);
        return result;
    }
    Files scan() const {
        const int fd = ::openat(directory_.value, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC); need(fd >= 0);
        std::unique_ptr<DIR, CloseDir> directory(::fdopendir(fd));
        if (!directory) { (void)::close(fd); need(false); }
        Files files;
        for (;;) {
            errno = 0; const auto* item = ::readdir(directory.get()); if (!item) { need(errno == 0); break; }
            const std::string name(item->d_name); if (name == "." || name == "..") { continue; }
            need(files.size() < scan_limit && name.size() <= 128 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") == name.npos);
            files.emplace(name, read(name));
        }
        need(files.contains("owner.lock")); return files;
    }
    static Analysis analyze(const Files& files) {
        Analysis result; static const std::regex health("healthy-([0-9a-f]{32})-(intent|receipt|outcome)\\.json");
        static const std::regex admission("health-admission-([0-9a-f]{32})\\.json"), legacy("(rauc|recovery)-([0-9a-f]{32})-(intent|receipt)\\.json");
        for (const auto& [name, file] : files) {
            if (name == "owner.lock") { need(file.bytes.empty()); continue; }
            if (name == "signed-install-receipt.json") { (void)json(file.bytes); continue; } // NativeSource already checks install authority.
            std::smatch match;
            if (std::regex_match(name, match, admission)) {
                const auto value = json(file.bytes); record::exact(value, {"format", "version", "native_sha256", "admission"});
                need(value.at("format") == "sbk.edge.native-health-admission" && record::integer(value.at("version"), 1) == 1 && record::hex(value.at("native_sha256").get<std::string>(), 64));
                const auto raw = value.at("admission").get<std::string>(); const auto decoded = channel::decode_confirmation_response(raw);
                need(decoded && decoded->observation && decoded->observation->phase == update::BackendPhase::trial && channel::encode_confirmation_response(*decoded) == raw);
                auto boot = decoded->observation->binding.boot; constexpr char digits[] = "0123456789abcdef"; std::string hex;
                for (auto b : boot) { hex += digits[b >> 4U]; hex += digits[b & 15U]; }
                need(hex == match[1].str()); const auto uuid = hex.substr(0,8)+'-'+hex.substr(8,4)+'-'+hex.substr(12,4)+'-'+hex.substr(16,4)+'-'+hex.substr(20);
                need(result.admissions.emplace(uuid, value).second); continue;
            }
            const bool is_health = std::regex_match(name, match, health);
            const auto value = record::parse(file.bytes, kind(name));
            need(value.has_value());
            if (!is_health) {
                need(std::regex_match(name, match, legacy) && value->at("version") != 4 && value->at("operation") == match[2].str()); continue;
            }
            need(value->at("version") == (kind(name) == record::Kind::no_effect ? 1 : 4) && value->at("operation") == match[1].str()); auto& pair = result.pairs[match[1].str()];
            const auto boot = value->at("boot").get<std::string>(); need(pair.boot.empty() || pair.boot == boot); pair.boot = boot;
            if (name.ends_with("-intent.json")) { pair.intent = *value; pair.intent_name = name; }
            else if (kind(name) == record::Kind::no_effect) { pair.outcome = *value; pair.terminal_name = name; }
            else { pair.receipt = *value; pair.terminal_name = name; }
        }
        for (const auto& [op, pair] : result.pairs) {
            (void)op; need(pair.intent.has_value()); if (pair.receipt) { need(record::same_operation(*pair.intent, *pair.receipt)); }
            need(!pair.receipt || !pair.outcome);
            if (pair.outcome) { need(record::same_no_effect(files.at(pair.intent_name).bytes, *pair.outcome)); }
            need(result.admissions.contains(pair.boot)); const auto& admission = result.admissions.at(pair.boot); const auto& context = pair.intent->at("context");
            need(admission.at("admission") == context.at("admission") && admission.at("native_sha256") == context.at("native_admission_sha256"));
        }
        return result;
    }
    void prepare(const Json& value) {
        const auto bytes = value.dump() + '\n'; need(bytes.size() <= 4096);
        Fd stage(::openat(directory_.value, staging_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)); need(stage.value >= 0);
        point("staging_created"); std::size_t offset{}; unsigned retries{};
        while (offset < bytes.size()) { const auto count = ::write(stage.value, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR && ++retries <= 32) { continue; } need(count > 0); offset += static_cast<std::size_t>(count); }
        need(!::fsync(stage.value)); point("staging_synced");
        need(!::syscall(SYS_renameat2, directory_.value, staging_name, directory_.value, manifest_name, RENAME_NOREPLACE));
        point("manifest_renamed"); sync(); point("manifest_synced");
    }
    void apply(const Json& value, const Pins& pins) {
        record::exact(value, {"format", "version", "files"}); const auto version = record::integer(value.at("version"), 2);
        need(value.at("format") == "sbk.edge.native-health-gc" && (version == 1 || version == 2));
        const auto& entries = value.at("files"); need(entries.is_array() && !entries.empty() && entries.size() <= batch_limit);
        std::set<std::string> names; std::map<std::string, std::pair<std::string, unsigned>> pairs; std::set<std::string> removed_admissions;
        std::map<std::string, std::string> intent_hashes; bool has_outcome{};
        for (const auto& entry : entries) {
            record::exact(entry, {"name", "sha256", "boot", "operation"}); const auto name = entry.at("name").get<std::string>(), boot = entry.at("boot").get<std::string>();
            const auto op = entry.at("operation").is_null() ? std::string{} : entry.at("operation").get<std::string>();
            need(names.insert(name).second && record::hex(entry.at("sha256").get<std::string>(), 64) && !pinned(pins, boot, op));
            if (op.empty()) { need(name == "health-admission-" + compact(boot) + ".json"); removed_admissions.insert(boot); }
            else {
                need(record::uuid(boot) && record::hex(op, 32)); const bool intent = name == "healthy-" + op + "-intent.json";
                const bool outcome = name == "healthy-" + op + "-outcome.json";
                need(intent || name == "healthy-" + op + "-receipt.json" || (version == 2 && outcome)); auto& pair = pairs[op]; need(pair.first.empty() || pair.first == boot);
                pair.first = boot; pair.second |= intent ? 1U : outcome ? 4U : 2U;
                if (intent) { intent_hashes[op] = entry.at("sha256").get<std::string>(); } has_outcome = has_outcome || outcome;
            }
        }
        need((version == 2) == has_outcome);
        for (const auto& [op, pair] : pairs) { (void)op; need(pair.second == 3 || pair.second == 5); }
        auto files = scan();
        for (const auto& [name, file] : files) {
            if (names.contains(name) || !name.starts_with("healthy-")) { continue; }
            const auto value = record::parse(file.bytes, kind(name));
            need(value && !removed_admissions.contains(value->at("boot").get<std::string>()));
        }
        Files unrelated = files; unrelated.erase(manifest_name);
        for (const auto& name : names) { unrelated.erase(name); }
        (void)analyze(unrelated); // Unknown/conflicting metadata blocks all deletion.
        // Validate the entire remaining batch before the first unlink.
        for (const auto& entry : entries) {
            const auto name = entry.at("name").get<std::string>();
            if (!files.contains(name)) { continue; }
            need(sha(files.at(name).bytes) == entry.at("sha256").get<std::string>());
            if (!entry.at("operation").is_null()) {
                const auto existing = record::parse(files.at(name).bytes, kind(name));
                need(existing && existing->at("version") == (kind(name) == record::Kind::no_effect ? 1 : 4) && existing->at("boot") == entry.at("boot") && existing->at("operation") == entry.at("operation"));
                if (kind(name) == record::Kind::no_effect) { need(existing->at("intent_sha256") == intent_hashes.at(entry.at("operation").get<std::string>())); }
            }
        }
        std::size_t index{};
        for (const auto& entry : entries) {
            const auto name = entry.at("name").get<std::string>(); if (files.contains(name)) { need(sha(read(name).bytes) == entry.at("sha256").get<std::string>()); remove(name); }
            point("file_removed", index++);
        }
        sync(); point("files_synced"); remove(manifest_name); point("manifest_removed"); sync(); point("finished");
    }
    Fd directory_; unsigned uid_, gid_; Cut cut_;
};
} // namespace sbk::edge::rauc_health_retention
