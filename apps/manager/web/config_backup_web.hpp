#pragma once

#include <sbk_edge/manager/config_backup_transport.hpp>
#include <sbk_edge/manager/web/session_authority.hpp>

#include <drogon/drogon.h>
#include <drogon/RequestStream.h>
#include <atomic>

#include "bounded_executor.hpp"

namespace sbk::edge::manager::web {

inline constexpr std::string_view backup_export_path = "/api/v1/config-backup/export";
inline constexpr std::string_view backup_preview_path = "/api/v1/config-backup/preview";
inline constexpr std::string_view backup_restore_path = "/api/v1/config-backup/restore";
inline constexpr std::string_view backup_operations_path = "/api/v1/config-backup/operations/";

class ConfigBackupWeb final {
public:
    using Callback = std::function<void(const drogon::HttpResponsePtr&)>;
    ConfigBackupWeb(backup_ipc::Endpoint endpoint, SessionAuthority& sessions, detail::Executor& executor, std::string origin);
    void request(const drogon::HttpRequestPtr& request, Callback callback);
    void preview(const drogon::HttpRequestPtr& request, const drogon::RequestStreamPtr& stream, Callback callback);
    void revoke(SessionAuthority::Grant grant) noexcept;

private:
    void dispatch(std::string token, backup_ipc::Action action, std::string id, std::shared_ptr<std::string> body,
        Callback callback, backup_ipc::Clock::time_point deadline);
    const backup_ipc::Endpoint endpoint_;
    SessionAuthority& sessions_;
    detail::Executor& executor_;
    const std::string origin_;
    std::atomic_bool busy_{};
};

// Applies even when the server-wide intake cap is higher for streaming.
[[nodiscard]] drogon::HttpResponsePtr config_backup_body_limit(const drogon::HttpRequestPtr& request);

}  // namespace sbk::edge::manager::web
