#pragma once
// Chặng 4B: HistoryQueryProvider thật, bọc sbk::edge::history::HistoryStore (OP01, SQLite WAL).
// Header không lộ SQLite; chỉ cần history_store.hpp.
#include <sbk_edge/history/history_store.hpp>
#include <sbk_edge/manager/web/operational_providers.hpp>

#include <map>
#include <mutex>
#include <string>

namespace sbk::edge::manager::web {

// store phải sống lâu hơn adapter và là kết nối đọc dành riêng cho adapter (mỗi kết nối HistoryStore thuộc một luồng,
// nên adapter tuần tự hóa mọi lần đọc bằng mutex nội bộ).
class HistoryStoreQueryAdapter final : public HistoryQueryProvider {
public:
    HistoryStoreQueryAdapter(history::HistoryStore& store, std::map<std::string, history::Series> series);
    [[nodiscard]] HistoryQueryResult query(const HistoryQueryRequest& request) override;

private:
    history::HistoryStore& store_;
    const std::map<std::string, history::Series> series_;
    std::mutex mutex_;
};

}  // namespace sbk::edge::manager::web
