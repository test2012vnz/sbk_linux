#pragma once
#include "internal.hpp"

namespace sbk::edge::ipc::transport {
// One controller owns both listener lifetimes; ZAP must outlive this object.
class ReadListeners final {
public:
    ReadListeners(zmq::context_t&, platform::linux::IpcEndpoint&, const QueryServerOptions&);
    ReadListeners(zmq::context_t&, platform::linux::IpcEndpoint&, const std::filesystem::path&,
        std::string_view domain, int high_water_mark = 4, std::uint32_t request_bytes = limits::request_bytes);
    ~ReadListeners();
    ReadListeners(const ReadListeners&) = delete;
    ReadListeners& operator=(const ReadListeners&) = delete;
    [[nodiscard]] zmq::socket_t& query() noexcept;
    [[nodiscard]] zmq::socket_t* status() noexcept;
private:
    class Listener;
    std::unique_ptr<Listener> query_, status_;
};
}  // namespace sbk::edge::ipc::transport
