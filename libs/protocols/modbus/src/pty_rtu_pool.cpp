#include <sbk_edge/modbus/pty_rtu_pool.hpp>

#include <modbus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <system_error>
#include <fcntl.h>
#include <linux/magic.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <termios.h>
#include <unistd.h>

namespace sbk::edge::modbus {
namespace {
using namespace std::chrono_literals;

static_assert(LIBMODBUS_VERSION_MAJOR == 3 && LIBMODBUS_VERSION_MINOR == 1 && LIBMODBUS_VERSION_MICRO == 10);
constexpr int baud_rate = 9600;
constexpr int frame_bits_per_byte = 10; // 8N1
constexpr int read_request_bytes = 8;
constexpr int read_response_overhead_bytes = 5;
constexpr int frame_spacing_chars = 7; // Two intervals of 3.5 characters.
constexpr auto reconnect_delay = 500ms;

bool valid_pty_path(std::string_view path) {
    constexpr std::string_view prefix = "/dev/pts/";
    if (!path.starts_with(prefix)) { return false; }
    const auto number = path.substr(prefix.size());
    return !number.empty() && (number.size() == 1 || number.front() != '0') &&
        std::ranges::all_of(number, [](char digit) { return digit >= '0' && digit <= '9'; });
}

void require_io(int result, const char* operation) {
    if (result < 0) { throw std::system_error(errno, std::generic_category(), operation); }
}

struct FileDescriptor {
    int value{-1};
    std::optional<termios> original;
    ~FileDescriptor() {
        if (value < 0) { return; }
        if (original) { (void)::tcsetattr(value, TCSANOW, &*original); }
        ::close(value);
    }
};

struct Session {
    FileDescriptor fd;
    std::unique_ptr<modbus_t, decltype(&modbus_free)> context{nullptr, modbus_free};
    struct stat device{};

    explicit Session(const std::filesystem::path& endpoint, const struct stat* expected = nullptr) {
        fd.value = ::open(endpoint.c_str(), O_RDWR | O_NOCTTY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        require_io(fd.value, "open lab PTY");
        if (fd.value >= FD_SETSIZE) { throw std::invalid_argument("lab PTY descriptor exceeds libmodbus select capacity"); }
        struct statfs filesystem{};
        require_io(::fstat(fd.value, &device), "identify lab PTY");
        require_io(::fstatfs(fd.value, &filesystem), "identify devpts");
        if (!S_ISCHR(device.st_mode) || filesystem.f_type != DEVPTS_SUPER_MAGIC) {
            throw std::invalid_argument("lab endpoint is not a devpts terminal");
        }
        if (expected && (device.st_dev != expected->st_dev || device.st_rdev != expected->st_rdev ||
                device.st_uid != expected->st_uid || device.st_gid != expected->st_gid ||
                device.st_mode != expected->st_mode)) {
            throw std::invalid_argument("replacement lab PTY does not match the configured endpoint");
        }
        require_io(::flock(fd.value, LOCK_EX | LOCK_NB), "own lab PTY");
        termios settings{};
        require_io(::tcgetattr(fd.value, &settings), "read lab tty format");
        fd.original = settings;
        ::cfmakeraw(&settings);
        settings.c_cflag &= ~static_cast<tcflag_t>(CSTOPB | CRTSCTS);
        settings.c_cflag |= CLOCAL | CREAD;
        require_io(::cfsetispeed(&settings, B9600), "set lab baud rate");
        require_io(::cfsetospeed(&settings, B9600), "set lab baud rate");
        require_io(::tcsetattr(fd.value, TCSAFLUSH, &settings), "configure lab tty");
        context.reset(modbus_new_rtu(endpoint.c_str(), baud_rate, 'N', 8, 1));
        if (!context) { throw std::runtime_error("allocate lab RTU context"); }
        require_io(modbus_set_socket(context.get(), fd.value), "attach lab RTU descriptor");
        require_io(modbus_set_byte_timeout(context.get(), 0, 0), "disable RTU byte timeout");
        require_io(modbus_set_error_recovery(context.get(), MODBUS_ERROR_RECOVERY_NONE), "disable RTU retry");
    }

    [[nodiscard]] bool disconnected() const noexcept {
        pollfd status{fd.value, 0, 0};
        return ::poll(&status, 1, 0) == 1 && (status.revents & POLLHUP) != 0;
    }
};

struct Bus {
    const std::filesystem::path endpoint;
    std::unique_ptr<Session> session;
    const struct stat identity;
    std::mutex transaction;
    std::atomic_bool quarantined{};
    platform::MonotonicClock::TimePoint recover_after{};

    explicit Bus(const std::filesystem::path& path)
        : endpoint(path), session(std::make_unique<Session>(path)), identity(session->device) {}
};

ReadStatus interruption(const platform::ResourceOperation& operation) {
    const auto error = operation.interruption();
    if (!error) { return ReadStatus::ok; }
    if (*error == domain::ResourceErrorCode::resource_operation_cancelled) { return ReadStatus::cancelled; }
    if (*error == domain::ResourceErrorCode::resource_deadline_exceeded) { return ReadStatus::timeout; }
    return ReadStatus::invalid_request;
}
}  // namespace

struct PtyRtuPool::Impl {
    std::map<std::string, std::unique_ptr<Bus>, std::less<>> buses;
};

PtyRtuPool::PtyRtuPool(const domain::HardwareProfile& profile, std::span<const PtyBinding> bindings)
    : impl_(std::make_unique<Impl>()) {
    const auto& inventory = profile.inventory();
    if (inventory.environment != domain::Environment::lab || inventory.rs485_ports.size() != bindings.size()) {
        throw std::invalid_argument("lab PTY mapping must cover the RS485 inventory");
    }
    std::set<std::string_view> ids;
    std::set<std::filesystem::path> endpoints;
    for (const auto& binding : bindings) {
        const auto port = std::ranges::find(inventory.rs485_ports, binding.port_id, &domain::Rs485Port::id);
        if (port == inventory.rs485_ports.end() || port->adapter != "mock_rs485" ||
            !valid_pty_path(binding.endpoint.native()) || !ids.insert(binding.port_id).second ||
            !endpoints.insert(binding.endpoint).second) {
            throw std::invalid_argument("invalid or duplicate lab PTY binding");
        }
    }
    for (const auto& binding : bindings) {
        impl_->buses.emplace(binding.port_id, std::make_unique<Bus>(binding.endpoint));
    }
}

PtyRtuPool::~PtyRtuPool() = default;

std::chrono::microseconds PtyRtuPool::minimum_read_time(std::size_t words) noexcept {
    const auto bounded_words = static_cast<int>(std::min(words, std::size_t{MODBUS_MAX_READ_REGISTERS}));
    const auto bytes = read_request_bytes + read_response_overhead_bytes + 2 * bounded_words + frame_spacing_chars;
    const auto bits = static_cast<std::int64_t>(bytes * frame_bits_per_byte);
    return std::chrono::microseconds{(bits * 1'000'000 + baud_rate - 1) / baud_rate};
}

bool PtyRtuPool::quarantined(std::string_view port_id) const noexcept {
    const auto found = impl_->buses.find(port_id);
    return found != impl_->buses.end() && found->second->quarantined.load();
}

bool PtyRtuPool::try_recover(std::string_view port_id, const platform::ResourceOperation& operation) {
    const auto found = impl_->buses.find(port_id);
    if (found == impl_->buses.end()) { return false; }
    auto& bus = *found->second;
    const std::unique_lock lock(bus.transaction, std::try_to_lock);
    if (!lock || interruption(operation) != ReadStatus::ok) { return false; }
    if (!bus.quarantined) { return true; }
    const auto now = operation.clock.now();
    if (now < bus.recover_after) { return false; }
    bus.recover_after = now + reconnect_delay;
    // A flushed stream can still receive another late frame while its master lives.
    if (bus.session && !bus.session->disconnected()) { return false; }
    bus.session.reset();
    try {
        auto replacement = std::make_unique<Session>(bus.endpoint, &bus.identity);
        if (replacement->disconnected() || interruption(operation) != ReadStatus::ok) { return false; }
        bus.session = std::move(replacement);
        bus.quarantined = false;
        return true;
    } catch (const std::system_error&) {
        return false;
    } catch (const std::invalid_argument&) {
        return false;
    }
}

ReadStatus PtyRtuPool::read_holding(std::string_view port_id, std::uint8_t unit, std::uint16_t first,
    std::span<std::uint16_t> output, const platform::ResourceOperation& operation) {
    return read_registers(false, port_id, unit, first, output, operation);
}

ReadStatus PtyRtuPool::read_input(std::string_view port_id, std::uint8_t unit, std::uint16_t first,
    std::span<std::uint16_t> output, const platform::ResourceOperation& operation) {
    return read_registers(true, port_id, unit, first, output, operation);
}

ReadStatus PtyRtuPool::read_registers(bool input, std::string_view port_id, std::uint8_t unit, std::uint16_t first,
    std::span<std::uint16_t> output, const platform::ResourceOperation& operation) {
    if (unit == 0 || unit > 247 || output.empty() || output.size() > MODBUS_MAX_READ_REGISTERS ||
        output.size() - 1 > static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max() - first)) {
        return ReadStatus::invalid_request;
    }
    const auto found = impl_->buses.find(port_id);
    if (found == impl_->buses.end()) { return ReadStatus::unknown_bus; }
    if (const auto status = interruption(operation); status != ReadStatus::ok) { return status; }
    auto& bus = *found->second;
    const std::unique_lock lock(bus.transaction, std::try_to_lock);
    if (!lock) { return ReadStatus::busy; }
    if (bus.quarantined) { return ReadStatus::quarantined; }

    const auto now = operation.clock.now();
    if (operation.cancellation.stop_requested()) { return ReadStatus::cancelled; }
    if (now >= operation.deadline) { return ReadStatus::timeout; }
    const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(operation.deadline - now);
    if (remaining < minimum_read_time(output.size())) { return ReadStatus::timeout; }
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(remaining);
    if (seconds.count() > std::numeric_limits<std::uint32_t>::max()) { return ReadStatus::invalid_request; }
    auto* const context = bus.session->context.get();
    if (modbus_set_slave(context, unit) < 0 || modbus_set_response_timeout(context,
        static_cast<std::uint32_t>(seconds.count()), static_cast<std::uint32_t>((remaining - seconds).count())) < 0) {
        return ReadStatus::io_error;
    }

    std::array<std::uint16_t, MODBUS_MAX_READ_REGISTERS> response{};
    const auto read = input ? modbus_read_input_registers : modbus_read_registers;
    const auto count = read(context, first, static_cast<int>(output.size()), response.data());
    const int error = errno;
    const bool complete = count == static_cast<int>(output.size());
    const bool exception = count == -1 && error >= EMBXILFUN && error <= EMBXGTAR;
    if (!complete && !exception) { bus.quarantined = true; }
    if (const auto status = interruption(operation); status != ReadStatus::ok) { return status; }
    if (complete) {
        std::copy_n(response.begin(), output.size(), output.begin());
        return ReadStatus::ok;
    }
    if (exception) { return ReadStatus::exception; }
    return error == ETIMEDOUT ? ReadStatus::timeout : ReadStatus::io_error;
}

}  // namespace sbk::edge::modbus
