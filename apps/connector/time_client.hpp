#pragma once
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include "archive_publisher.hpp"

namespace sbk::edge::connector {
// The IPC worker owns its socket. Listener/archive threads only read the atomic view.
class TimeClient final {
public:
    using Clock = std::chrono::steady_clock;
    explicit TimeClient(const nlohmann::json& config, bool archive = false) : archive_enabled_(archive), client_(options(config, archive, host_clock_)) {}
    void attach_archive(iec104::EvnArchiveWorker& worker, ipc::ProfileHash hardware) {
        if (!archive_enabled_ || publisher_) { throw std::invalid_argument("archive_publisher_binding"); }
        publisher_ = std::make_unique<ArchivePublisher>(worker, hardware, host_clock_);
    }
    void detach_archive() noexcept { publisher_.reset(); }
    bool archive_pending() const noexcept { return publisher_ && publisher_->pending(); }
    nlohmann::json archive_status() const {
        return {{"enabled", archive_enabled_}, {"published_sequence", publisher_ ? publisher_->published() : 0},
            {"failures", publisher_ ? publisher_->failures() : 0}, {"clock_failed", publisher_ && publisher_->clock_failed()}};
    }
    void poll() {
        if (publisher_) { publisher_->poll(client_); }
        const auto now = Clock::now();
        if (now < due_) { return; }
        auto result = client_.call(ipc::manager_config::GetTimeStatus{}, now + std::chrono::milliseconds(300));
        due_ = Clock::now() + std::chrono::milliseconds(250);
        const auto* reply = result.value ? std::get_if<ipc::manager_config::TimeStatus>(&result.value->payload) : nullptr;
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
    }
    [[nodiscard]] std::optional<std::uint64_t> utc() const noexcept {
        const auto s = view_.load();
        return s ? time::project_utc(*s, milliseconds()) : std::nullopt;
    }
    [[nodiscard]] std::shared_ptr<const time::Snapshot> view() const { return view_.load(); }
private:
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
    std::shared_ptr<const platform::linux::HostClockSource> host_clock_{std::make_shared<platform::linux::LinuxHostClock>()};
    ipc::manager_config::Client client_;
    std::unique_ptr<ArchivePublisher> publisher_;
    std::optional<time::Snapshot> latest_;
    std::atomic<std::shared_ptr<const time::Snapshot>> view_;
    Clock::time_point due_{};
};
}
