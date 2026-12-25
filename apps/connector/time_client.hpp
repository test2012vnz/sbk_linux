#pragma once
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <limits>
#include "archive_publisher.hpp"
#include "time_clock.hpp"

namespace sbk::edge::connector {
// The IPC worker owns its socket. Listener/archive threads only read the atomic view.
class TimeClient final {
public:
    using Clock = std::chrono::steady_clock;
    explicit TimeClient(const nlohmann::json& config, bool archive = false,
        std::shared_ptr<const platform::linux::HostClockSource> source = std::make_shared<platform::linux::LinuxHostClock>())
        : archive_enabled_(archive), host_clock_(std::make_shared<TimeClock>(std::move(source))),
          options_(options(config, archive, host_clock_)), client_(std::make_unique<ipc::manager_config::Client>(options_)) {}
    void attach_archive(iec104::EvnArchiveWorker& worker, ipc::ProfileHash hardware) {
        if (!archive_enabled_ || publisher_) { throw std::invalid_argument("archive_publisher_binding"); }
        publisher_ = std::make_unique<ArchivePublisher>(worker, hardware, host_clock_);
        archive_worker_ = &worker; archive_hardware_ = hardware;
    }
    void detach_archive() noexcept { publisher_.reset(); archive_worker_ = nullptr; }
    void stop() noexcept {
        stopped_ = true; restart_pending_ = false; view_.store(nullptr); detach_archive();
        if (client_) { client_->stop(); client_.reset(); }
    }
    bool archive_pending() const noexcept { return publisher_ && publisher_->pending(); }
    [[nodiscard]] bool recovery_exhausted() const noexcept { return exhausted_; }
    nlohmann::json archive_status() const {
        return {{"enabled", archive_enabled_}, {"published_sequence", publisher_ ? publisher_->published() : 0},
            {"failures", publisher_ ? publisher_->failures() : 0}, {"clock_failed", publisher_ && publisher_->clock_failed()},
            {"clock_failure", ipc::clock_failure_name(publisher_ ? publisher_->clock_failure() : ipc::ClockFailure::none)}};
    }
    nlohmann::json status() const {
        const auto snapshot = view_.load();
        return {{"clock_failure", ipc::clock_failure_name(failure())}, {"last_clock_failure", ipc::clock_failure_name(last_failure_)},
            {"last_codec_error", last_error_ ? nlohmann::json(static_cast<unsigned>(*last_error_)) : nlohmann::json(nullptr)},
            {"reply_received", reply_received_}, {"session_restarts", restarts_}, {"consecutive_restarts", consecutive_restarts_},
            {"restart_pending", restart_pending_}, {"recovery_exhausted", exhausted_}, {"stopped", stopped_},
            {"sequence", latest_ ? latest_->sequence : 0}, {"view_available", bool(snapshot)},
            {"sample_age_ms", snapshot ? nlohmann::json(milliseconds() - snapshot->sampled_ms) : nlohmann::json(nullptr)}};
    }
    void poll() {
        if (!recover()) { return; }
        if (publisher_) { publisher_->poll(*client_); }
        if (!recover()) { return; }
        const auto now = Clock::now();
        if (now < due_) { return; }
        auto result = client_->call(ipc::manager_config::GetTimeStatus{}, now + std::chrono::milliseconds(300));
        last_error_ = result.error;
        due_ = Clock::now() + std::chrono::milliseconds(250);
        const auto* reply = result.value ? std::get_if<ipc::manager_config::TimeStatus>(&result.value->payload) : nullptr;
        reply_received_ = reply != nullptr;
        if (!recover(result.error == ipc::CodecError::clock_unavailable)) { return; }
        if (!reply) { view_.store(nullptr); return; }
        const auto& s = reply->snapshot;
        const auto stamp = milliseconds();
        if (s.sampled_ms > stamp || stamp - s.sampled_ms > 1500 ||
            (latest_ && s.epoch == latest_->epoch && (s.sequence < latest_->sequence ||
             s.generation < latest_->generation || s.sampled_ms < latest_->sampled_ms))) { view_.store(nullptr); return; }
        // Equal sequence never replaces data or refreshes validity after a failed call.
        if (latest_ && s.epoch == latest_->epoch && s.sequence == latest_->sequence) { return; }
        latest_ = s;
        view_.store(std::make_shared<const time::Snapshot>(s));
        consecutive_restarts_ = 0;
    }
    [[nodiscard]] std::optional<std::uint64_t> utc() const noexcept {
        const auto s = view_.load();
        return s && host_clock_->failure() == ipc::ClockFailure::none ? time::project_utc(*s, milliseconds()) : std::nullopt;
    }
    [[nodiscard]] std::shared_ptr<const time::Snapshot> view() const {
        return host_clock_->failure() == ipc::ClockFailure::none ? view_.load() : nullptr;
    }
private:
    ipc::ClockFailure failure() const noexcept {
        if (host_clock_->failure() != ipc::ClockFailure::none) { return host_clock_->failure(); }
        if (client_ && client_->clock_failure() != ipc::ClockFailure::none) { return client_->clock_failure(); }
        return publisher_ ? publisher_->clock_failure() : ipc::ClockFailure::none;
    }
    bool recover(bool transport_unavailable = false) {
        if (stopped_ || exhausted_) { return false; }
        const auto fault = failure();
        if (fault != ipc::ClockFailure::none || transport_unavailable) {
            if (fault != ipc::ClockFailure::none) { last_failure_ = fault; }
            view_.store(nullptr); reply_received_ = false;
            // No control requests use this client. Retire its socket owner before
            // creating a new session, preserving latest_ and the TimeClock anchor.
            if (fault != ipc::ClockFailure::none && fault != ipc::ClockFailure::sample_unavailable &&
                fault != ipc::ClockFailure::bracket_too_wide) {
                exhausted_ = true;
            } else if (!restart_pending_) {
                if (consecutive_restarts_ >= 4) { exhausted_ = true; }
                else {
                    restart_due_ = Clock::now() + std::chrono::milliseconds(250 * (1U << consecutive_restarts_));
                    restart_pending_ = true;
                }
            }
            publisher_.reset();
            if (client_) { client_->stop(); client_.reset(); }
        }
        if (exhausted_) { restart_pending_ = false; return false; }
        if (restart_pending_) {
            if (Clock::now() < restart_due_) { return false; }
            ++consecutive_restarts_;
            if (restarts_ != std::numeric_limits<std::uint64_t>::max()) { ++restarts_; }
            client_ = std::make_unique<ipc::manager_config::Client>(options_);
            if (archive_worker_) { publisher_ = std::make_unique<ArchivePublisher>(*archive_worker_, archive_hardware_, host_clock_); }
            restart_pending_ = false; due_ = {};
        }
        return client_ != nullptr;
    }
    static std::int64_t milliseconds() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }
    static ipc::manager_config::ClientOptions options(const nlohmann::json& config, bool archive,
        const std::shared_ptr<const platform::linux::HostClockSource>& clock) {
        const auto path = [&](const char* key) {
            auto value = std::filesystem::path(config.at(key).get<std::string>());
            if (!value.is_absolute() || value.native().find('\0') != std::string::npos) { throw std::invalid_argument("time_ipc_path"); }
            return value;
        };
        ipc::manager_config::ClientOptions value{path("endpoint_directory"), path("secret_key_file"), path("public_key_file"), path("server_key_file"),
            clock, {std::string(ipc::manager_config::time_read_v1)}};
        value.offer_time = true;
        value.offer_archive_catalog = archive;
        if (archive) { value.required_features.emplace_back(ipc::manager_config::archive_catalog_v1); }
        return value;
    }
    const bool archive_enabled_;
    const std::shared_ptr<TimeClock> host_clock_;
    const ipc::manager_config::ClientOptions options_;
    std::unique_ptr<ipc::manager_config::Client> client_;
    std::unique_ptr<ArchivePublisher> publisher_;
    iec104::EvnArchiveWorker* archive_worker_{}; // Binding only; worker outlives attach/detach.
    ipc::ProfileHash archive_hardware_{};
    std::optional<time::Snapshot> latest_;
    std::atomic<std::shared_ptr<const time::Snapshot>> view_;
    Clock::time_point due_{};
    Clock::time_point restart_due_{};
    ipc::ClockFailure last_failure_{ipc::ClockFailure::none};
    std::optional<ipc::CodecError> last_error_;
    std::uint64_t restarts_{};
    unsigned consecutive_restarts_{};
    bool restart_pending_{}, exhausted_{}, stopped_{}, reply_received_{};
};
}
