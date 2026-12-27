#include <sbk_edge/manager/web/history_query_adapter.hpp>

#include <cmath>
#include <limits>
#include <string_view>
#include <utility>

namespace sbk::edge::manager::web {
namespace {

[[nodiscard]] bool parse_positive(std::string_view text, std::int64_t& out) noexcept {
    if (text.empty() || text.size() > 18) { return false; }
    std::int64_t n = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') { return false; }
        n = n * 10 + (c - '0');
    }
    if (n <= 0) { return false; }
    out = n;
    return true;
}

[[nodiscard]] std::optional<history::Cursor> parse_cursor(std::string_view text) noexcept {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) { return std::nullopt; }
    history::Cursor cursor;
    if (!parse_positive(text.substr(0, colon), cursor.start_utc_ms) || !parse_positive(text.substr(colon + 1), cursor.segment_id)) {
        return std::nullopt;
    }
    return cursor;
}

[[nodiscard]] HistoryRowView to_row(const history::Minute& minute) {
    HistoryRowView row;
    row.utc_ms = minute.start_utc_ms;
    // Gauge: ưu tiên last, rồi mean. Bộ đếm năng lượng không có last/mean nên dùng delta của phút (kho OP01 chỉ lưu
    // delta khi phút liên tục). Không có mẫu tốt hoặc không có giá trị hữu hạn -> null; không bao giờ thành 0 hay GOOD.
    std::optional<double> chosen = minute.last;
    if (!chosen) { chosen = minute.mean; }
    if (!chosen) { chosen = minute.delta; }
    if (minute.good_samples > 0 && chosen && std::isfinite(*chosen)) {
        row.value = *chosen;
        row.quality = minute.discontinuity ? DataQuality::stale : DataQuality::good;
    } else if (minute.good_samples > 0 && minute.discontinuity) {
        row.quality = DataQuality::stale;  // có dữ liệu nhưng đứt đoạn và không có giá trị tin cậy: STALE + null
    } else {
        row.quality = DataQuality::unavailable;
    }
    return row;
}

}  // namespace

HistoryStoreQueryAdapter::HistoryStoreQueryAdapter(history::HistoryStore& store, std::map<std::string, history::Series> series)
    : store_(store), series_(std::move(series)) {}

HistoryQueryResult HistoryStoreQueryAdapter::query(const HistoryQueryRequest& request) {
    HistoryQueryResult result;
    const auto found = series_.find(request.series);
    if (found == series_.end()) {
        result.status = HistoryQueryStatus::unknown_series;
        return result;
    }
    std::optional<history::Cursor> after;
    if (request.cursor) {
        after = parse_cursor(*request.cursor);
        if (!after) {
            result.status = HistoryQueryStatus::invalid_cursor;
            return result;
        }
    }
    if (request.from_utc_ms <= 0 || request.to_utc_ms < request.from_utc_ms || request.limit == 0 ||
        request.limit > history::max_page_rows || request.to_utc_ms == std::numeric_limits<std::int64_t>::max()) {
        result.status = HistoryQueryStatus::invalid_request;
        return result;
    }
    history::Page page;
    {
        const std::lock_guard lock(mutex_);
        page = store_.read(found->second, request.from_utc_ms, request.to_utc_ms + 1, request.limit, after);
    }
    if (page.error == history::Error::invalid) {
        // Store chỉ từ chối tham số đã qua kiểm tra ở trên khi cursor nằm ngoài cửa sổ truy vấn.
        result.status = after ? HistoryQueryStatus::invalid_cursor : HistoryQueryStatus::invalid_request;
        return result;
    }
    if (page.error != history::Error::none) {
        result.status = HistoryQueryStatus::unavailable;  // không lộ chi tiết lỗi kho
        return result;
    }
    result.rows.reserve(page.rows.size());
    for (const auto& minute : page.rows) { result.rows.push_back(to_row(minute)); }
    if (page.next) { result.next_cursor = std::to_string(page.next->start_utc_ms) + ":" + std::to_string(page.next->segment_id); }
    result.status = HistoryQueryStatus::ok;
    return result;
}

}  // namespace sbk::edge::manager::web
