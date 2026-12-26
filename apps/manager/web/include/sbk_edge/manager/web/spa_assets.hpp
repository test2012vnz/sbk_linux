#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace sbk::edge::manager::web {

inline constexpr std::size_t max_spa_asset_bytes = 2U * 1024U * 1024U;  // 2 MiB
inline constexpr std::string_view spa_csp_header =
    "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
    "font-src 'self'; img-src 'self' data:; connect-src 'self'; "
    "frame-ancestors 'none'; base-uri 'none'; form-action 'self'";

struct SpaAssetResponse {
    int status{404};
    std::string content_type{"application/json"};
    std::string cache_control{"no-store"};
    std::string csp{};  // spa_csp_header cho text/html; default-src 'none' cho lỗi
    std::string body{};
};

// Phục vụ cây web_ui/dist/ chỉ-đọc. Mọi truy cập file đi qua openat() từng segment với O_NOFOLLOW
// từ một fd gốc giữ cố định; serve() không có state thay đổi chung nên gọi song song được.
class SpaAssetServer final {
public:
    explicit SpaAssetServer(const std::filesystem::path& dist_root, std::size_t max_bytes = max_spa_asset_bytes);
    ~SpaAssetServer();
    SpaAssetServer(const SpaAssetServer&) = delete;
    SpaAssetServer& operator=(const SpaAssetServer&) = delete;

    [[nodiscard]] bool is_spa_route(std::string_view path) const noexcept;
    [[nodiscard]] SpaAssetResponse serve(std::string_view method, std::string_view raw_path) const;

private:
    int root_fd_{-1};
    std::size_t max_bytes_;
};

}  // namespace sbk::edge::manager::web
