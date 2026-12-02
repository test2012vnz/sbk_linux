#pragma once
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <functional>

namespace sbk::edge::manager {
struct ArchiveCatalogIpcOptions {
    ipc::ProfileHash hardware{};
    ipc::Uuid station{};
    std::uint32_t common_address{};
    std::string publisher;
    // Trusted local, bounded, non-reentrant callbacks; no I/O. Transport roles
    // are also required. These never grant physical storage/OTA authority.
    std::function<bool(std::string_view)> authorize_publisher, authorize_reader;
    std::function<std::int64_t()> monotonic_now{}; // default: steady_clock
    std::shared_ptr<ipc::manager_config::Handler> fallback{};
};
// Socket-owner thread only. One bounded contribution, original window and
// progress high-water. No archive DB access, thread, queue or listener here.
[[nodiscard]] std::shared_ptr<ipc::manager_config::Handler> make_archive_catalog_ipc_adapter(ArchiveCatalogIpcOptions);
}
