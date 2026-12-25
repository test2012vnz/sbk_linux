#pragma once

#include <sbk_edge/ipc/manager_config/client.hpp>
#include <nlohmann/json.hpp>

namespace sbk::edge::manager::web {

inline constexpr std::string_view wan_path = "/api/v2/network/wan";
inline constexpr std::string_view wan_operations = "/api/v2/network/wan/operations/";
struct WanResponse { int status; std::string body; std::string etag{}, location{}; };
[[nodiscard]] WanResponse wan_error(int status, const char* reason);

class WanView final {
public:
    explicit WanView(const nlohmann::json& settings);
    [[nodiscard]] WanResponse read(std::chrono::steady_clock::time_point);
    [[nodiscard]] WanResponse operation(std::string account, std::string_view id, std::string_view etag,
        std::string_view json, bool submit, std::chrono::steady_clock::time_point);
    void stop() noexcept { client_.stop(); }
private:
    ipc::manager_config::Client client_;
};

}
