#include <sbk_edge/runtime/ota_maintenance.hpp>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>

namespace sbk::edge::runtime {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t maximum_packet = 512;
constexpr control::PowerPermission lab_noop{0, 0};
constexpr auto maximum_hold_capture = 1000ms;
constexpr auto maximum_command_ttl = 5s;

bool token(const std::string& value) {
    return value.size() == 32 && value != std::string(32, '0') &&
        std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string boot_id() {
    std::ifstream file("/proc/sys/kernel/random/boot_id");
    std::string value;
    if (!std::getline(file, value) || value.size() != 36) { throw std::runtime_error("runtime_boot_id"); }
    std::erase(value, '-');
    if (!token(value)) { throw std::runtime_error("runtime_boot_id"); }
    return value;
}

bool root_channel(int fd) {
    int type{};
    socklen_t type_size = sizeof(type);
    ucred peer{};
    socklen_t peer_size = sizeof(peer);
    sockaddr_storage address{};
    socklen_t address_size = sizeof(address);
    return fd >= 3 && ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_size) == 0 && type == SOCK_SEQPACKET &&
        ::getpeername(fd, reinterpret_cast<sockaddr*>(&address), &address_size) == 0 && address.ss_family == AF_UNIX &&
        ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &peer_size) == 0 && peer_size == sizeof(peer) && peer.uid == 0 &&
        ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

std::uint64_t number(const Json& value, const char* key) {
    const auto& input = value.at(key);
    if (!input.is_number_unsigned()) { throw std::invalid_argument("runtime_control_number"); }
    return input.get<std::uint64_t>();
}

control::CommandLease lab_lease(const Json& value, domain::RuntimeEpoch epoch) {
    if (!value.is_object() || value.size() != 2 || value.at("adapter") != "seqpacket-lab-v1") {
        throw std::invalid_argument("runtime_control_profile");
    }
    const auto device = number(value, "device_id");
    if (device == 0 || device > UINT32_MAX) { throw std::invalid_argument("runtime_control_device"); }
    return {{.binding={epoch, static_cast<std::uint32_t>(device), 1, 1}, .authority_generation=1},
            control::CommandSource::local, 1};
}

std::int64_t ms(Clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}

std::optional<Json> receive(int fd, bool& closed) {
    std::array<char, maximum_packet> bytes{};
    const auto count = ::recv(fd, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_TRUNC);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) { return {}; }
    if (count <= 0 || static_cast<std::size_t>(count) > bytes.size()) { closed = true; return {}; }
    auto value = Json::parse(bytes.data(), bytes.data() + count, nullptr, false);
    if (!value.is_object()) { closed = true; return {}; }
    return value;
}

bool send(int fd, const Json& message) {
    const auto bytes = message.dump();
    return ::send(fd, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_NOSIGNAL) == static_cast<ssize_t>(bytes.size());
}
}  // namespace

LabOtaMaintenance::LabOtaMaintenance(const Json& config, domain::RuntimeEpoch epoch, int owner, int adapter)
    : owner_(owner), adapter_(adapter), boot_(boot_id()), lease_(lab_lease(config, epoch)),
      arbiter_(lease_.target, maximum_command_ttl, {0, 0, 0, 0, 0, 1, 0}) {
    if (owner == adapter || !root_channel(owner) || !root_channel(adapter) || !arbiter_.activate(lease_)) {
        throw std::invalid_argument("runtime_control_channel");
    }
}

LabOtaMaintenance::~LabOtaMaintenance() {
    (void)::close(owner_);
    (void)::close(adapter_);
}

void LabOtaMaintenance::accept_hold(const Json& value) {
    const auto now = Clock::now();
    auto status = "denied";
    if (value.size() == 5 && value.at("op") == "hold" && value.at("boot") == boot_) {
        const auto deadline = number(value, "deadline_ms");
        if (deadline <= static_cast<std::uint64_t>(ms(now)) + maximum_hold_capture.count()) {
            const Hold request{value.at("job").get<std::string>(), value.at("operation").get<std::string>(),
                               static_cast<std::int64_t>(deadline)};
            if (token(request.job) && token(request.operation) && (!hold_ || request == *hold_)) {
                if (request.deadline_ms <= ms(now)) { status = "expired"; }
                else {
                    const bool first_capture = !hold_;
                    hold_ = request;
                    arbiter_.refresh(now, std::nullopt);
                    if (first_capture && dispatched_ && !send(adapter_, {{"state", "drain"},
                            {"command", dispatched_->command_id}})) {
                        closed_ = true;
                        return;
                    }
                    status = arbiter_.transport_quiescent() ? "held" : "pending";
                }
            }
        }
    }
    auto reply = value;
    reply["state"] = status;
    if (!send(owner_, reply)) { closed_ = true; }
}

void LabOtaMaintenance::drive_adapter(const Json& value) {
    const auto now = Clock::now();
    const auto command = number(value, "command");
    if (value.size() == 2 && value.at("op") == "complete") {
        if (!dispatched_ || dispatched_->command_id != command) {
            if (!send(adapter_, {{"state", "unknown"}, {"command", command}})) { closed_ = true; }
            return;
        }
        (void)arbiter_.complete(*dispatched_, now, hold_ ? std::nullopt : std::optional{lab_noop});
        dispatched_.reset();
        if (!send(adapter_, {{"state", "completed"}, {"command", command}})) { closed_ = true; }
    } else if (value.size() == 3 && value.at("op") == "submit") {
        const auto deadline = number(value, "deadline_ms");
        if (!hold_ && deadline <= static_cast<std::uint64_t>(ms(now + maximum_command_ttl))) {
            const control::PowerIntent intent{lease_, command, 0, Clock::time_point{std::chrono::milliseconds{deadline}}};
            if (arbiter_.submit(intent, now, lab_noop) == control::CommandAdmission::accepted) {
                dispatched_ = arbiter_.claim(now, lab_noop);
                if (dispatched_ && send(adapter_, {{"state", "dispatched"}, {"command", command}})) { return; }
                closed_ = true;
                return;
            }
        }
        if (!send(adapter_, {{"state", "rejected"}, {"command", command}})) { closed_ = true; }
    } else {
        closed_ = true;
    }
}

void LabOtaMaintenance::tick() {
    if (closed_) { return; }
    try {
        // Consume adapter completion before replying to a maintenance request.
        // An outstanding claim is never released by deadline or peer loss.
        if (auto message = receive(adapter_, closed_)) { drive_adapter(*message); }
        if (!closed_) {
            if (auto message = receive(owner_, closed_)) { accept_hold(*message); }
        }
    } catch (const std::exception&) {
        closed_ = true;
    }
    if (closed_) {
        (void)::shutdown(owner_, SHUT_RDWR);
        (void)::shutdown(adapter_, SHUT_RDWR);
    }
}

}  // namespace sbk::edge::runtime
