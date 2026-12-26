#pragma once

// OP06 · Cầu nối BoundedScanner -> bus owner RS485 (AGENTS.md §4: mỗi bus vật lý đúng một owner).
// Adapter chỉ đọc (FC03 holding / FC04 input), không có đường ghi và không mở transport riêng:
// mọi truy cập đi qua RegisterBusOwner do Runtime cung cấp (ví dụ PtyRtuPool).

#include <sbk_edge/commissioning/bounded_scanner.hpp>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::commissioning {

enum class BusReadError : std::uint8_t {
    none,
    unknown_bus,
    quarantined,
    timeout,
    io_error,
    crc_error,
    exception_response,
    cancelled
};

struct BusReadOutcome {
    BusReadError error{BusReadError::io_error};
    std::uint32_t rtt_ms{0};
    std::uint8_t modbus_exception{0};  // != 0 khi error == exception_response
};

enum class RegisterBank : std::uint8_t { holding, input };

// Năng lực đọc chỉ đọc của bus owner. Cài đặt phải tôn trọng timeout_ms và stop.
class RegisterBusOwner {
public:
    virtual ~RegisterBusOwner() = default;
    [[nodiscard]] virtual bool owns_bus(std::string_view bus_id) const noexcept = 0;
    [[nodiscard]] virtual bool bus_quarantined(std::string_view bus_id) const noexcept = 0;
    [[nodiscard]] virtual BusReadOutcome read_registers(std::string_view bus_id, RegisterBank bank,
                                                        std::uint8_t unit_id, std::uint16_t start_register,
                                                        std::span<std::uint16_t> output, std::uint32_t timeout_ms,
                                                        std::stop_token stop) = 0;
};

struct ProbeSignature {
    std::string model_hint;
    RegisterBank bank{RegisterBank::holding};
    std::uint16_t start_register{0};
    std::uint16_t word_count{1};  // 1..16
    std::optional<std::uint16_t> expected_first_word;
};

inline constexpr std::uint16_t kMaxProbeSignatureWords = 16;
inline constexpr const char* kGenericModbusRtuHint = "generic_modbus_rtu";

class BusOwnerScanAdapter final : public ScanProbeBackend {
public:
    // Ném std::invalid_argument khi signatures rỗng, word_count ngoài 1..16 hoặc model_hint rỗng/có ký tự điều khiển.
    BusOwnerScanAdapter(RegisterBusOwner& owner, std::vector<ProbeSignature> signatures, ScanClock& clock);

    [[nodiscard]] ProbeResult probe(const Endpoint& endpoint, std::uint32_t timeout_ms,
                                    std::stop_token stop) override;

    [[nodiscard]] std::uint64_t probe_count() const noexcept { return probe_count_.load(); }

private:
    struct BusLock {
        std::mutex mutex;
    };
    std::shared_ptr<BusLock> lock_for(const std::string& bus_id);

    RegisterBusOwner& owner_;
    std::vector<ProbeSignature> signatures_;
    ScanClock& clock_;
    std::mutex locks_mutex_;
    std::map<std::string, std::shared_ptr<BusLock>, std::less<>> locks_;
    std::atomic<std::uint64_t> probe_count_{0};
};

}  // namespace sbk::edge::commissioning
