#pragma once
// Trusted development process composition, not a remote management API.
#include <sbk_edge/manager/time_owner.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <vector>
#include <poll.h>
#include <unistd.h>

namespace sbk::edge::manager::development {
namespace time_deployment {
using Json = nlohmann::json;
class CommandInput final {
public:
    enum class Result { line, waiting, eof, invalid };
    Result next(std::string& line, int timeout_ms) {
        if (extract(line)) { return Result::line; }
        if (closed_) {
            if (used_) { line.assign(buffer_.data(), used_); used_ = 0; return Result::line; }
            return Result::eof;
        }
        if (used_ == buffer_.size()) { return Result::invalid; }
        pollfd input{STDIN_FILENO, POLLIN, 0};
        const auto ready = ::poll(&input, 1, timeout_ms);
        if (ready < 0) { return errno == EINTR ? Result::waiting : Result::invalid; }
        if (!ready) { return Result::waiting; }
        if ((input.revents & (POLLERR | POLLNVAL)) != 0) { return Result::invalid; }
        const auto count = ::read(STDIN_FILENO, buffer_.data() + used_, buffer_.size() - used_);
        if (count < 0) { return errno == EINTR || errno == EAGAIN ? Result::waiting : Result::invalid; }
        if (!count) { closed_ = true; }
        else { used_ += static_cast<std::size_t>(count); }
        if (extract(line)) { return Result::line; }
        if (used_ == buffer_.size()) { return Result::invalid; }
        if (closed_ && used_) { line.assign(buffer_.data(), used_); used_ = 0; return Result::line; }
        return closed_ ? Result::eof : Result::waiting;
    }
private:
    bool extract(std::string& line) {
        const auto end = std::find(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(used_), '\n');
        if (end == buffer_.begin() + static_cast<std::ptrdiff_t>(used_)) { return false; }
        const auto size = static_cast<std::size_t>(end - buffer_.begin()); line.assign(buffer_.data(), size);
        used_ -= size + 1; std::memmove(buffer_.data(), buffer_.data() + size + 1, used_); return true;
    }
    std::array<char, 8193> buffer_{};
    std::size_t used_{};
    bool closed_{};
};
inline void require(bool value) { if (!value) { throw std::invalid_argument("manager_time_input"); } }
inline Json strict_json(std::string_view bytes) {
    require(!bytes.empty() && bytes.find('\0') == bytes.npos);
    std::size_t events{};
    std::vector<std::set<std::string>> keys;
    try {
        auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& parsed) {
            require(depth <= 8 && ++events <= 512);
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            if (event == Json::parse_event_t::key) { require(!keys.empty() && keys.back().insert(parsed.get<std::string>()).second); }
            if (event == Json::parse_event_t::object_end) { require(!keys.empty()); keys.pop_back(); }
            return true;
        });
        require(value.is_object() && keys.empty()); return value;
    } catch (...) { throw std::invalid_argument("manager_time_input"); }
}
inline Json read_json(const std::filesystem::path& path, std::size_t limit) {
    const auto input = platform::read_regular_file(path, limit);
    require(input.successful()); return strict_json(input.bytes);
}
inline void fields(const Json& value, std::initializer_list<std::string_view> required,
    std::initializer_list<std::string_view> optional = {}) {
    require(value.is_object());
    for (auto key : required) { require(value.contains(key)); }
    for (const auto& [key, ignored] : value.items()) {
        (void)ignored;
        require(std::find(required.begin(), required.end(), key) != required.end() || std::find(optional.begin(), optional.end(), key) != optional.end());
    }
}
inline void version_one(const Json& value) { require(value.is_number_integer() && !value.is_boolean() && value == 1); }
inline std::string identifier(const Json& value) {
    require(value.is_string()); const auto& text = value.get_ref<const std::string&>();
    require(parse_owner_id(text).has_value()); return text;
}
inline std::filesystem::path path(const Json& value) {
    require(value.is_string()); const auto& text = value.get_ref<const std::string&>();
    require(!text.empty() && text.size() <= 4096 && text.find('\0') == text.npos);
    std::filesystem::path result(text);
    require(result.is_absolute() && result != result.root_path() && result == result.lexically_normal()); return result;
}
inline bool contains_path(const std::filesystem::path& parent, const std::filesystem::path& child) {
    auto a = parent.begin(), b = child.begin();
    for (; a != parent.end() && b != child.end(); ++a, ++b) { if (*a != *b) { return false; } }
    return a == parent.end();
}
struct Paths {
    std::filesystem::path root;
    std::string store_id, config_epoch;
    std::optional<TimePolicyBootstrap> bootstrap;
};
inline std::optional<Paths> parse_paths(const Json& config) {
    const auto& format = config.at("schema_version");
    require(format.is_number_integer() && (format == 1 || format == 2));
    if (!config.contains("time_store")) { require(format == 1); return {}; }
    require(format == 2);
    require(!config.contains("time_policy"));
    const auto& value = config.at("time_store");
    fields(value, {"schema_version", "root", "store_id", "config_epoch"}, {"bootstrap"}); version_one(value.at("schema_version"));
    Paths result{path(value.at("root")), identifier(value.at("store_id")), identifier(value.at("config_epoch")), {}};
    for (auto name : {"store", "polling_store"}) {
        const auto other = path(config.at(name));
        require(!contains_path(other, result.root) && !contains_path(result.root, other));
    }
    if (value.contains("bootstrap")) {
        const auto& seed = value.at("bootstrap"); fields(seed, {"seed_file", "operation_id", "actor_id", "trace_id"});
        result.bootstrap = TimePolicyBootstrap{{}, {result.store_id, result.config_epoch, identifier(seed.at("operation_id")),
            {identifier(seed.at("actor_id")), storage::ChangeSource::provisioner, identifier(seed.at("trace_id"))}}, path(seed.at("seed_file"))};
    }
    return result;
}
class LocalAdmission final : public AdmissionLease { public: bool valid() const noexcept override { return true; } };
inline std::shared_ptr<const AdmissionLease> admission() { return std::make_shared<LocalAdmission>(); }
inline std::shared_ptr<TimeOwner> make_owner(Paths settings, std::shared_ptr<const domain::HardwareProfile> hardware) {
    auto opened = platform::linux::open_durable_files(settings.root);
    if (!opened.ok()) { throw std::invalid_argument("manager_time_store"); }
    ManagedTimeOptions value;
    value.repository = std::make_unique<TimePolicyStore>(std::move(opened.files), hardware);
    value.hardware = std::move(hardware); value.expected_store_id = std::move(settings.store_id); value.expected_config_epoch = std::move(settings.config_epoch);
    value.bootstrap = std::move(settings.bootstrap); value.startup_admission = admission();
    return std::make_shared<TimeOwner>(std::move(value));
}
inline Json version(const std::optional<storage::ConfigVersion>& value) {
    if (!value) { return nullptr; }
    return {{"store_id", value->store_id}, {"binding_id", value->binding_id}, {"config_epoch", value->config_epoch},
        {"revision", value->revision}, {"generation_id", value->generation_id}};
}
inline storage::ConfigVersion expected(const Json& value) {
    fields(value, {"store_id", "binding_id", "config_epoch", "revision", "generation_id"});
    require(value.at("binding_id") == time_policy_binding && value.at("revision").is_number_integer() &&
        !value.at("revision").is_number_float() && value.at("revision") > 0);
    return {identifier(value.at("store_id")), std::string(time_policy_binding), identifier(value.at("config_epoch")),
        value.at("revision").get<std::uint64_t>(), identifier(value.at("generation_id"))};
}
inline const char* phase(TimePolicyPhase value) {
    switch (value) {
    case TimePolicyPhase::raw: return "raw"; case TimePolicyPhase::starting: return "starting";
    case TimePolicyPhase::ready: return "ready"; case TimePolicyPhase::pending_restart: return "pending_restart";
    case TimePolicyPhase::unavailable: return "unavailable"; case TimePolicyPhase::failed: return "failed";
    case TimePolicyPhase::stopped: return "stopped";
    }
    return "failed";
}
inline const char* outcome(TimePolicyOutcome value) {
    switch (value) {
    case TimePolicyOutcome::accepted: return "accepted"; case TimePolicyOutcome::loaded: return "loaded";
    case TimePolicyOutcome::saved: return "saved"; case TimePolicyOutcome::no_change: return "no_change";
    case TimePolicyOutcome::busy: return "busy"; case TimePolicyOutcome::stopped: return "stopped";
    case TimePolicyOutcome::expired: return "expired"; case TimePolicyOutcome::cancelled: return "cancelled";
    case TimePolicyOutcome::denied: return "denied"; case TimePolicyOutcome::invalid: return "invalid";
    case TimePolicyOutcome::unsupported: return "unsupported"; case TimePolicyOutcome::unavailable: return "unavailable";
    case TimePolicyOutcome::conflict: return "conflict"; case TimePolicyOutcome::indeterminate: return "indeterminate";
    case TimePolicyOutcome::capacity: return "capacity"; case TimePolicyOutcome::exhausted: return "exhausted";
    case TimePolicyOutcome::failed: return "failed";
    }
    return "failed";
}
inline Json status(const TimeOwner& owner) {
    const auto value = owner.policy_status();
    return {{"schema_version", 1}, {"managed", value->managed}, {"phase", phase(value->phase)}, {"instance", std::string(id_text(value->instance))},
        {"persisted", version(value->persisted_version)}, {"applied", version(value->applied_version)}, {"active_sha256", value->applied_sha256}};
}
inline TimePolicyReply wait(TimeSubmission submission, TimeOwner::Clock::time_point deadline, std::stop_source& cancel,
    std::stop_token signal, bool mutation) {
    if (submission.outcome != TimePolicyOutcome::accepted) { TimePolicyReply value; value.outcome = submission.outcome; return value; }
    while (submission.completion.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        if (signal.stop_requested() || TimeOwner::Clock::now() >= deadline) {
            cancel.request_stop(); TimePolicyReply value;
            value.outcome = mutation ? TimePolicyOutcome::indeterminate : TimePolicyOutcome::cancelled; return value;
        }
    }
    return submission.completion.get();
}
inline std::optional<Json> command(TimeOwner& owner, std::string_view line, std::stop_token signal) {
    if (line == "time-policy-status") { auto value = status(owner); value["event"] = "time_policy_status"; return value; }
    const bool saving = line.starts_with("time-policy-save ");
    if (!saving && line != "time-policy-reconcile") { return {}; }
    TimePolicyReply response;
    bool submitted{};
    try {
        const auto deadline = TimeOwner::Clock::now() + std::chrono::seconds(5);
        std::stop_source cancel;
        const TimeRequestContext context{deadline, cancel.get_token(), admission()};
        TimeSubmission submission;
        if (saving) {
            const auto request = read_json(path(std::string(line.substr(17))), 4096);
            fields(request, {"schema_version", "policy_file", "expected", "operation_id", "actor_id", "trace_id"}); version_one(request.at("schema_version"));
            const auto candidate = platform::read_regular_file(path(request.at("policy_file")), config::time_policy_max_bytes);
            require(candidate.successful());
            submission = owner.save(candidate.bytes, expected(request.at("expected")), identifier(request.at("operation_id")),
                {identifier(request.at("actor_id")), storage::ChangeSource::local_cli, identifier(request.at("trace_id"))}, context);
        } else { submission = owner.reconcile(context); }
        submitted = submission.outcome == TimePolicyOutcome::accepted;
        response = wait(std::move(submission), deadline, cancel, signal, saving);
    } catch (...) { response.outcome = saving && submitted ? TimePolicyOutcome::indeterminate : TimePolicyOutcome::invalid; }
    return Json{{"schema_version", 1}, {"event", "time_policy_reply"}, {"outcome", outcome(response.outcome)},
        {"operation_version", version(response.operation_version)}, {"saved", response.outcome == TimePolicyOutcome::saved || response.outcome == TimePolicyOutcome::no_change},
        {"status", status(owner)}};
}
}  // namespace time_deployment
}  // namespace sbk::edge::manager::development
