#include <sbk_edge/domain/storage_command_trace.hpp>
#include <sbk_edge/domain/storage_feedback.hpp>
#include <sbk_edge/modbus/tcp_pool.hpp>
#include <sbk_edge/profiles/eh12_health.hpp>
#include <sbk_edge/profiles/modbus_read_profile.hpp>
#include <sbk_edge/transport/transaction_scheduler.hpp>

#include <sbk_edge/control/command_arbitration.hpp>
#include <sbk_edge/control/bess_dispatch.hpp>
#include "device-snapshot-lab.hpp"
#include "site-power-projection-lab.hpp"
#include "profiles/eh12_golden.hpp"
#include <modbus.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using Json = nlohmann::json;
using namespace std::chrono_literals;
using modbus::ReadStatus;
namespace golden = fixtures::eh12;
namespace eh12 = profiles::eh12;
using Words = std::array<std::uint16_t, 2>;
constexpr Words untouched{0xaaaa, 0xbbbb};
constexpr Words registers{100, 200};
constexpr auto retry_delay = 500ms;
constexpr std::array peer_ids{std::string_view{"healthy"}, std::string_view{"slow"}};
constexpr std::string_view pcs_id = "pcs";
constexpr domain::StoragePowerLimits pcs_limits{2000.0, 5000.0};
enum class PcsScenario : unsigned { discharging, charging, idle, invalid, faulted_pcs, alarm, missing_health, inactive, count };

constexpr auto bess_first_poll = static_cast<unsigned>(PcsScenario::count);

PcsScenario scenario_at(unsigned poll_count, bool bess = false) noexcept {
    if (bess && poll_count == bess_first_poll + 1U) { return PcsScenario::idle; }
    if (bess && poll_count == bess_first_poll + 3U) { return PcsScenario::charging; }
    return static_cast<PcsScenario>(poll_count % static_cast<unsigned>(PcsScenario::count));
}

void require(bool condition, const char* message) {
    if (!condition) { throw std::runtime_error(message); }
}

class ArbitrationProbe {
public:
    using TimePoint = domain::DeviceSnapshot::TimePoint;
    using Source = control::CommandSource;
    using Admission = control::CommandAdmission;
    using Completion = control::DispatchCompletion;

    explicit ArbitrationProbe(domain::DeviceSnapshotBinding binding)
        : target_{binding, 1}, arbiter_(target_, 2s, {5, 5, 4, 3, 3, 2, 1}) {
        require(arbiter_.activate({target_, Source::schedule, 1}) &&
            arbiter_.activate({target_, Source::web, 1}), "EH12 lab lease activation failed");
    }

    void begin(const domain::DeviceSnapshot& view, TimePoint now) {
        const auto safe = permission(view, now);
        const control::PowerIntent schedule{{target_, Source::schedule, 1}, 1, 0, now + 2s};
        const control::PowerIntent web{{target_, Source::web, 1}, 1, -200, now + 2s};
        require(arbiter_.submit(schedule, now, safe) == Admission::accepted &&
            arbiter_.submit(web, now, safe) == Admission::accepted &&
            arbiter_.submit(web, now, safe) == Admission::duplicate, "EH12 priority or replay handling failed");
        first_ = arbiter_.claim(now, safe);
        require(first_ == web, "EH12 arbiter did not dispatch the priority owner");
    }

    void check_evidence(const domain::DeviceSnapshot& view, TimePoint now) {
        require(first_ && arbiter_.is_current(*first_, now, permission(view, now)), "EH12 evidence has retired authority");
    }

    void complete_first(const domain::DeviceSnapshot& view, TimePoint now) {
        require(first_ && arbiter_.complete(*first_, now, permission(view, now)) == Completion::current,
            "EH12 adapter did not complete the current dispatch");
    }

    void retire_owner(const domain::DeviceSnapshot& view, TimePoint now) {
        const auto safe = permission(view, now);
        const control::PowerIntent next{{target_, Source::web, 1}, 2, 0, now + 2s};
        require(arbiter_.submit(next, now, safe) == Admission::accepted, "EH12 owner follow-up failed");
        retired_ = arbiter_.claim(now, safe);
        require(retired_ == next && arbiter_.revoke(next.lease) && !arbiter_.is_current(next, now, safe),
            "EH12 owner loss accepted old evidence");
        const control::PowerIntent competing{{target_, Source::schedule, 1}, 2, 0, now + 2s};
        require(arbiter_.submit(competing, now, safe) == Admission::dispatch_busy,
            "EH12 owner loss freed adapter before quiescence");
    }

    void rebind(const domain::DeviceSnapshot& view, TimePoint now) {
        const control::CommandTarget successor{view.stamp().binding, target_.authority_generation + 1};
        require(successor.binding.runtime_epoch != target_.binding.runtime_epoch && arbiter_.replace_target(successor),
            "EH12 arbiter did not adopt the new snapshot epoch");
        const auto safe = permission(view, now);
        require(retired_ && arbiter_.submit(*retired_, now, safe) == Admission::lease_inactive &&
            arbiter_.complete(*retired_, now, safe) == Completion::retired && !arbiter_.claim(now, safe),
            "EH12 late completion or replay survived owner replacement");
        target_ = successor;
        retired_.reset();
    }

    void verify_recovery(const domain::DeviceSnapshot& view, TimePoint now) {
        const auto safe = permission(view, now);
        const control::CommandLease owner{target_, Source::local, 1};
        require(arbiter_.activate(owner), "EH12 new epoch failed to activate owner");
        require(arbiter_.submit({owner, 1, 0, now}, now, safe) == Admission::expired, "EH12 expired intent accepted");
        const control::PowerIntent fresh{owner, 2, 0, now + 2s};
        require(arbiter_.submit(fresh, now, safe) == Admission::accepted && arbiter_.claim(now, safe) == fresh &&
            arbiter_.complete(fresh, now, safe) == Completion::current, "EH12 valid intent failed in the new epoch");
    }

    std::pair<control::CommandArbiter&, control::CommandLease> start_bess() {
        const control::CommandLease lease{target_, Source::schedule, 1};
        require(arbiter_.revoke({target_, Source::local, 1}) && arbiter_.activate(lease),
            "EH12 failed to pass Runtime ownership to BESS scenario");
        return {arbiter_, lease};
    }

private:
    static std::optional<control::PowerPermission> permission(const domain::DeviceSnapshot& view, TimePoint at) {
        const auto feedback = domain::assess_eh12_storage_feedback(view, view.stamp().binding, pcs_limits, at, 1s);
        if (feedback.readiness != domain::StorageReadiness::ready || !feedback.measurement) { return std::nullopt; }
        const auto& limits = feedback.measurement->effective_limits;
        return control::PowerPermission{static_cast<std::int32_t>(std::ceil(-limits.charge_w)),
            static_cast<std::int32_t>(std::floor(limits.discharge_w))};
    }

    control::CommandTarget target_;
    control::CommandArbiter arbiter_;
    std::optional<control::PowerIntent> first_, retired_;
};

struct Socket {
    int fd{-1};
    ~Socket() { close(); }
    void close() {
        if (fd >= 0) { ::close(std::exchange(fd, -1)); }
    }
};

class FixturePeer {
public:
    explicit FixturePeer(bool pcs = false, bool bess = false, std::uint16_t requested_port = 0) : pcs_(pcs), bess_(bess) {
        listener_.fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(requested_port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int reuse = 1;
        require(::setsockopt(listener_.fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) == 0, "configure simulator listener");
        require(listener_.fd >= 0 && ::bind(listener_.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
            ::listen(listener_.fd, 1) == 0, "create loopback listener");
        socklen_t size = sizeof(address);
        require(::getsockname(listener_.fd, reinterpret_cast<sockaddr*>(&address), &size) == 0, "read listener port");
        port = ntohs(address.sin_port);
        server_.reset(modbus_new_tcp("127.0.0.1", port));
        if (pcs_) {
            constexpr auto input_count = golden::health_address - golden::aggregate_address + golden::health_clean.size();
            values_.reset(modbus_mapping_new_start_address(0, 0, 0, 0, golden::fixture_readback_address,
                static_cast<unsigned>(golden::matching_readback.size()), golden::aggregate_address, static_cast<unsigned>(input_count)));
        } else {
            values_.reset(modbus_mapping_new(0, 0, static_cast<int>(registers.size()), 0));
        }
        require(server_ && values_ && modbus_set_indication_timeout(server_.get(), 2, 0) == 0, "configure loopback peer");
        if (!pcs_) { std::ranges::copy(registers, values_->tab_registers); }
    }

    bool accept_for(int timeout_ms) {
        require(session_.fd < 0, "test must release old session before accepting");
        pollfd ready{listener_.fd, POLLIN, 0};
        const int observed = ::poll(&ready, 1, timeout_ms);
        if (observed == 0 || (observed < 0 && errno == EINTR)) { return false; }
        require(observed == 1 && (ready.revents & POLLIN) != 0, "wait for client connection");
        session_.fd = ::accept4(listener_.fd, nullptr, nullptr, SOCK_CLOEXEC);
        require(session_.fd >= 0 && session_.fd < FD_SETSIZE && modbus_set_socket(server_.get(), session_.fd) == 0,
            "accept lab client");
        ++connections;
        return true;
    }

    void accept() { require(accept_for(2000), "client did not connect"); }

    bool receive() {
        size_ = modbus_receive(server_.get(), request_.data());
        if (size_ < 0 && errno == ECONNRESET) {
            session_.close();
            return false;
        }
        require(size_ == 12 && request_[6] == 1, "bad TCP request");
        const auto address = request_address();
        const auto count = (static_cast<unsigned>(request_[10]) << 8U) | request_[11];
        if (pcs_ && request_[7] == MODBUS_FC_READ_HOLDING_REGISTERS) {
            require(address == golden::fixture_readback_address && count == golden::matching_readback.size(), "bad lab readback span");
        } else if (pcs_) {
            require(request_[7] == MODBUS_FC_READ_INPUT_REGISTERS, "unexpected EH12 function");
            require((address == golden::aggregate_address && count == golden::discharging.size()) ||
                (address == golden::faulted_pcs_address && count == 1) ||
                (address == golden::health_address && count == golden::health_clean.size()), "bad EH12 request span");
        } else {
            require(request_[7] == MODBUS_FC_READ_HOLDING_REGISTERS && address == 0 && count == registers.size(), "bad mock TCP request span");
        }
        return true;
    }

    void reply(bool exception = false) {
        if (pcs_ && request_[7] == MODBUS_FC_READ_HOLDING_REGISTERS) {
            require(readbacks_ < (bess_ ? 4U : 2U), "unexpected additional EH12 lab readback");
            constexpr Words zero{};
            const auto index = readbacks_++;
            const auto& words = index == 0U ? golden::mismatched_readback : index == 2U ? zero : golden::matching_readback;
            std::ranges::copy(words, values_->tab_registers);
        } else if (pcs_) { exception = update_pcs_words(); }
        const int sent = exception ? modbus_reply_exception(server_.get(), request_.data(), MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS)
                                   : modbus_reply(server_.get(), request_.data(), size_, values_.get());
        require(sent > 0, "send TCP reply");
    }

    void confirm_client_disconnect() {
        pollfd ready{session_.fd, POLLIN, 0};
        require(::poll(&ready, 1, 2000) == 1, "wait for TCP reset");
        char byte{};
        require(::recv(session_.fd, &byte, sizeof(byte), MSG_DONTWAIT) == 0, "client stream remained open");
        session_.close();
    }

    void serve(std::stop_token stop, bool silent, std::atomic<unsigned>& received) {
        while (!stop.stop_requested()) {
            if (session_.fd < 0 && !accept_for(50)) { continue; }
            pollfd ready{session_.fd, POLLIN, 0};
            const int observed = ::poll(&ready, 1, 50);
            if (observed == 0 || (observed < 0 && errno == EINTR)) { continue; }
            require(observed == 1, "poll loopback client");
            if (!receive()) { continue; }
            ++received;
            if (!silent) { reply(); }
        }
    }

    std::uint16_t port{};
    unsigned connections{};

private:
    std::uint16_t request_address() const noexcept {
        return static_cast<std::uint16_t>((static_cast<unsigned>(request_[8]) << 8U) | request_[9]);
    }

    bool update_pcs_words() {
        auto* const input = values_->tab_input_registers;
        const auto address = request_address();
        if (address == golden::aggregate_address) {
            const auto scenario = scenario_at(pcs_polls_++, bess_);
            auto aggregate = scenario == PcsScenario::charging ? golden::charging : golden::discharging;
            if (scenario == PcsScenario::idle) { aggregate = golden::idle; }
            if (scenario == PcsScenario::invalid) { aggregate[4] = 1001; }
            if (scenario == PcsScenario::inactive) { aggregate[21] = 1; }
            std::ranges::copy(aggregate, input);
            input[golden::faulted_pcs_address - golden::aggregate_address] = scenario == PcsScenario::faulted_pcs ? 1 : 0;
            const auto& health = scenario == PcsScenario::alarm ? golden::health_alarm : golden::health_clean;
            std::ranges::copy(health, input + (golden::health_address - golden::aggregate_address));
        }
        return address == golden::health_address && scenario_at(pcs_polls_ - 1, bess_) == PcsScenario::missing_health;
    }

    const bool pcs_;
    const bool bess_;
    unsigned pcs_polls_{};
    unsigned readbacks_{};
    Socket listener_, session_;
    std::unique_ptr<modbus_t, decltype(&modbus_free)> server_{nullptr, modbus_free};
    std::unique_ptr<modbus_mapping_t, decltype(&modbus_mapping_free)> values_{nullptr, modbus_mapping_free};
    std::array<std::uint8_t, MODBUS_TCP_MAX_ADU_LENGTH> request_{};
    int size_{};
};

void check() {
    FixturePeer healthy, slow;
    platform::SteadyClock clock;
    const std::array endpoints{modbus::TcpEndpoint{"healthy", "127.0.0.1", healthy.port},
                               modbus::TcpEndpoint{"slow", "127.0.0.1", slow.port}};
    try {
        modbus::TcpPool excessive(clock, endpoints, {1, retry_delay});
        throw std::runtime_error("endpoint capacity was ignored");
    } catch (const std::invalid_argument&) {}
    auto duplicate = endpoints;
    duplicate.back().port = duplicate.front().port;
    try {
        modbus::TcpPool repeated(clock, duplicate, {2, retry_delay});
        throw std::runtime_error("duplicate endpoint accepted");
    } catch (const std::invalid_argument&) {}

    modbus::TcpPool pool(clock, endpoints, {2, retry_delay});
    const auto read = [&](std::string_view id, Words& output, auto timeout) {
        return pool.read_holding(id, 1, 0, output, {clock, clock.now() + timeout});
    };
    const auto exchange_with_peer = [&](FixturePeer& peer, std::string_view id, bool connect, bool exception = false) {
        Words output = untouched;
        auto response = std::async(std::launch::async, [&] { return read(id, output, 700ms); });
        if (connect) { peer.accept(); }
        require(peer.receive(), "connection closed before request");
        peer.reply(exception);
        require(response.get() == (exception ? ReadStatus::exception : ReadStatus::ok), "unexpected TCP status");
        require(output == (exception ? untouched : registers), "bad TCP output");
    };

    Words output = untouched;
    std::stop_source cancelled;
    cancelled.request_stop();
    require(pool.read_holding("healthy", 1, 0, output, {clock, clock.now() + 1s, cancelled.get_token()}) == ReadStatus::cancelled &&
        read("healthy", output, 0ms) == ReadStatus::timeout && output == untouched, "expired or cancelled read changed output");
    exchange_with_peer(healthy, "healthy", true);
    exchange_with_peer(healthy, "healthy", false, true);
    exchange_with_peer(healthy, "healthy", false);

    auto pending = std::async(std::launch::async, [&] { return read("slow", output, 1500ms); });
    slow.accept();
    require(slow.receive(), "silent peer did not receive request");
    Words competing = untouched;
    require(read("slow", competing, 600ms) == ReadStatus::busy && competing == untouched, "parallel read admitted to same peer");
    exchange_with_peer(healthy, "healthy", false);
    require(pending.wait_for(0ms) == std::future_status::timeout, "healthy endpoint stalled behind silent peer");
    require(pending.get() == ReadStatus::timeout && output == untouched, "silent peer did not expire safely");
    require(read("slow", output, 600ms) == ReadStatus::backoff && output == untouched, "timeout did not throttle reconnect");
    slow.confirm_client_disconnect();
    std::this_thread::sleep_for(retry_delay);
    exchange_with_peer(slow, "slow", true);
    require(healthy.connections == 1 && slow.connections == 2, "unexpected TCP connection count");
    std::cout << "{\"event\":\"tcp_check\",\"healthy_connections\":1,\"silent_peer_connections\":2,\"isolated_timeout\":true}\n";
}

void poll_eh12(modbus::TcpPool& pool, const profiles::ModbusReadProfile& profile, const platform::ResourceOperation& operation,
    std::vector<domain::PointSample>& samples) {
    const auto& block = profile.blocks().front();
    std::array<std::uint16_t, profiles::max_registers_per_block> input{};
    const auto words = std::span(input).first(block.count);
    const auto aggregate = pool.read_input(pcs_id, 1, block.address, words, operation);
    if (operation.cancellation.stop_requested()) { return; }
    require(aggregate == ReadStatus::ok, "EH12 aggregate FC04 failed");
    const auto decoded = profile.decode_block(0, profiles::BlockRead::received, words, operation.clock.now(), samples);
    require(decoded == profile.point_count(), "EH12 aggregate decode dimensions");

    std::array<std::uint16_t, eh12::faulted_pcs_words> faults{};
    const auto fault_status = pool.read_input(pcs_id, 1, eh12::faulted_pcs_address, faults, operation);
    if (operation.cancellation.stop_requested()) { return; }
    require(fault_status == ReadStatus::ok, "EH12 fleet health FC04 failed");
    const auto fault_sample_at = operation.clock.now();
    std::array<std::uint16_t, eh12::health_words> health{};
    const auto health_status = pool.read_input(pcs_id, 1, eh12::health_address, health, operation);
    if (operation.cancellation.stop_requested()) { return; }
    require(health_status == ReadStatus::ok || health_status == ReadStatus::exception, "EH12 alarm health FC04 failed");
    const auto health_words = health_status == ReadStatus::ok ? std::span<const std::uint16_t>(health) : std::span<const std::uint16_t>{};
    samples.back() = eh12::battery_fault(faults, health_words, fault_sample_at);
}

void verify_pcs_snapshot(const domain::DeviceSnapshot& view, PcsScenario scenario, domain::DeviceSnapshot::TimePoint now) {
    using namespace domain;
    const auto feedback = assess_eh12_storage_feedback(view, view.stamp().binding, pcs_limits, now, 1s);
    const auto expected = scenario <= PcsScenario::idle ? StorageReadiness::ready :
        (scenario == PcsScenario::faulted_pcs || scenario == PcsScenario::alarm) ? StorageReadiness::faulted :
        scenario == PcsScenario::inactive ? StorageReadiness::inactive : StorageReadiness::unavailable;
    require(feedback.readiness == expected, "EH12 storage readiness mismatch");
    if (expected == StorageReadiness::ready) {
        const auto power = scenario == PcsScenario::discharging ? 1700.0 : scenario == PcsScenario::charging ? -200.0 : 0.0;
        require(feedback.measurement && feedback.measurement->active_power_w == power && feedback.measurement->state_of_charge_percent == 67.5 &&
            feedback.measurement->state_of_health_percent == 98.0 && feedback.measurement->effective_limits.charge_w == 2000.0 &&
            feedback.measurement->effective_limits.discharge_w == 5000.0, "EH12 canonical measurement mismatch");
    }
    if (scenario == PcsScenario::invalid) {
        const auto soc = view.read({PointId::battery_state_of_charge}, now, 1s);
        require(soc && soc->quality == PointQuality::invalid_value && !soc->value, "EH12 invalid SOC carried a value");
    }
    if (scenario == PcsScenario::missing_health) {
        const auto fault = view.read({PointId::battery_fault}, now, 1s);
        require(fault && fault->quality == PointQuality::communication_error && !fault->value, "EH12 missing health inferred zero faults");
    }
    const auto stale = assess_eh12_storage_feedback(view, view.stamp().binding, pcs_limits, now + 2s, 1s);
    require(stale.readiness == StorageReadiness::unavailable && !stale.measurement, "EH12 stale snapshot was usable");
}

std::optional<std::int32_t> read_fixture_setpoint(modbus::TcpPool& pool, transport::TransactionScheduler& scheduler,
    const platform::SteadyClock& clock, std::stop_token stop) {
    std::array<std::uint16_t, golden::matching_readback.size()> words{};
    ReadStatus status = ReadStatus::invalid_request;
    auto job = scheduler.submit(pcs_id, {clock, clock.now() + 500ms, stop}, [&](const auto& operation) {
        status = pool.read_holding(pcs_id, 1, golden::fixture_readback_address, words, operation);
    });
    if (stop.stop_requested() && job.admission != transport::Admission::accepted) { return std::nullopt; }
    require(job.admission == transport::Admission::accepted, "EH12 lab readback admission failed");
    const auto completion = job.completion.get();
    if (stop.stop_requested()) { return std::nullopt; }
    require(completion == transport::Completion::completed && status == ReadStatus::ok, "EH12 lab readback failed");
    const auto bits = (static_cast<std::uint32_t>(words[0]) << 16U) | words[1];
    return std::bit_cast<std::int32_t>(bits);
}

struct BessReport {
    std::int32_t charge_w{};
    std::int32_t discharge_budget_w{};
    std::int64_t zero_effect_us{};
    std::int64_t charge_effect_us{};
    bool complete{};
};

class BessPlayback {
public:
    using TimePoint = domain::DeviceSnapshot::TimePoint;
    using Progress = domain::StorageCommandProgress;
    using Decision = control::BessDirectionState;

    BessPlayback(control::CommandArbiter& arbiter, control::CommandLease lease)
        : arbiter_(arbiter), scope_{lease, policy_revision, 1}, schedule_(build_schedule()) {}

    void step(unsigned poll, const domain::DeviceSnapshot& view, TimePoint now, modbus::TcpPool& pool,
        transport::TransactionScheduler& scheduler, const platform::SteadyClock& clock, std::stop_token stop, BessReport& report) {
        const control::BessDevice device{view.stamp().binding, capability, &view, poll < bess_first_poll + 4U};
        const auto charge = current_request(false);
        switch (poll - bess_first_poll) {
            case 0: {
                auto capped = device;
                capped.policy.maximum_soc_percent = 67.5;
                require(plan(capped, charge, now).devices()[0].state == control::BessDeviceState::soc_limited,
                    "BESS maximum SOC did not block charging");
                const auto allocation = plan(device, charge, now);
                require(allocation.total_w == -200 && allocation.unallocated_w == -1000, "BESS PV-only budget mismatch");
                report.charge_w = allocation.total_w;
                const auto zero = guard_.evaluate(scope_, device, allocation.total_w, now, 1s);
                require(zero.state == Decision::zero_required && zero.target_w == 0, "BESS skipped the zero setpoint");
                dispatch(view, 1, 0, now, pool, scheduler, clock, stop);
                require(!guard_.confirm_zero(scope_, *trace_, arbiter_, clock.now(), 1s, permission),
                    "BESS reopened the opposite direction on readback alone");
                break;
            }
            case 1: {
                observe_effect(view, now);
                require(guard_.confirm_zero(scope_, *trace_, arbiter_, now, 1s, permission),
                    "BESS failed to confirm exact zero telemetry");
                report.zero_effect_us = std::chrono::duration_cast<std::chrono::microseconds>(now - admitted_at_).count();
                require(guard_.evaluate(scope_, device, report.charge_w, now, 1s).state == Decision::repeated_sample,
                    "BESS reused the zero effect snapshot for the opposite setpoint");
                break;
            }
            case 2: {
                const auto next = guard_.evaluate(scope_, device, report.charge_w, now, 1s);
                require(next.state == Decision::setpoint && next.target_w == report.charge_w,
                    "BESS did not propose the authorized opposite direction");
                dispatch(view, 2, report.charge_w, now, pool, scheduler, clock, stop);
                break;
            }
            case 3:
                observe_effect(view, now);
                report.charge_effect_us = std::chrono::duration_cast<std::chrono::microseconds>(now - admitted_at_).count();
                break;
            case 4: {
                auto faulted = device;
                faulted.owner_available = true;
                const auto blocked = plan(faulted, charge, now);
                require(blocked.devices()[0].state == control::BessDeviceState::faulted &&
                    !blocked.devices()[0].target_w, "BESS fault retained a setpoint");
                require(arbiter_.revoke(scope_.lease) && !guard_.evaluate(scope_, device, report.charge_w, now, 1s).target_w &&
                    !arbiter_.is_current(*intent_, now, permission), "BESS owner loss retained an active command");
                const auto stale = schedule_.evaluate({charge_at, scope_.clock_generation, true});
                require(!control::current_tou_request(stale, policy_revision, scope_.clock_generation + 1) &&
                    !control::current_tou_request(schedule_.evaluate({charge_at, scope_.clock_generation, false}),
                        policy_revision, scope_.clock_generation), "BESS accepted an invalid clock generation");
                break;
            }
            case 6: {
                auto missing = device;
                missing.owner_available = true;
                require(plan(missing, charge, now).devices()[0].state == control::BessDeviceState::unavailable,
                    "BESS inferred missing health as ready");
                break;
            }
            case 8: {
                ++scope_.lease.generation;
                ++scope_.clock_generation;
                require(arbiter_.activate(scope_.lease), "BESS could not activate fresh owner");
                auto restored = device;
                restored.owner_available = true;
                const auto allocation = plan(restored, current_request(true), now);
                report.discharge_budget_w = allocation.total_w;
                require(report.discharge_budget_w == 500 && allocation.unallocated_w == 1000, "BESS PCC budget mismatch");
                require(guard_.evaluate(scope_, restored, report.discharge_budget_w, now, 1s).state == Decision::zero_required,
                    "BESS recovered an earlier direction authorization after lease loss");
                report.complete = true;
                break;
            }
            default: break;
        }
    }

private:
    static constexpr control::BessPowerPolicy capability{2000, 5000, 100, 20.0, 85.0, true};
    static constexpr control::PowerPermission permission{-2000, 5000};
    static constexpr std::uint64_t policy_revision = 9;
    static constexpr auto charge_at = std::chrono::sys_days{std::chrono::year{2000} / std::chrono::January / 3} + 1h;

    static control::TouSchedule build_schedule() {
        using control::TouChargePriority;
        const std::array windows{
            control::TouWindow{1, 1, 8 * 60, 9 * 60, -1200, TouChargePriority::charge_first, true, false},
            control::TouWindow{2, 1, 9 * 60, 10 * 60, 1500, TouChargePriority::load_first, true, false},
        };
        auto built = control::TouSchedule::build({policy_revision, 420, control::TouOutsideMode::follow_strategy, true}, windows);
        require(built.schedule.has_value(), "invalid BESS test TOU");
        return *built.schedule;
    }

    control::BessRequest current_request(bool discharge) const {
        const auto at = discharge ? charge_at + 1h : charge_at;
        const auto match = schedule_.evaluate({at, scope_.clock_generation, true});
        const auto request = control::current_tou_request(match, policy_revision, scope_.clock_generation);
        require(request.has_value(), "BESS schedule request unavailable");
        return *request;
    }

    static control::BessPlan plan(const control::BessDevice& device, control::BessRequest request, TimePoint at) {
        constexpr control::BessSiteBudget budgets{1000, 200, 100, 500};
        return control::allocate_bess_power(std::span(&device, 1), request, budgets, at, 1s);
    }

    void dispatch(const domain::DeviceSnapshot& view, std::uint64_t id, std::int32_t watts, TimePoint now,
        modbus::TcpPool& pool, transport::TransactionScheduler& scheduler, const platform::SteadyClock& clock,
        std::stop_token stop) {
        intent_ = control::PowerIntent{scope_.lease, id, watts, now + 2s};
        using control::CommandAdmission;
        require(arbiter_.submit(*intent_, now, permission) == CommandAdmission::accepted &&
            arbiter_.claim(now, permission) == intent_, "BESS acceptance or claim failed");
        const domain::StorageCommandOwner owner{view.stamp().binding, scope_.lease.target.authority_generation};
        trace_ = domain::StorageCommandTrace::accept({owner, id, watts, 0, intent_->deadline}, view, pcs_limits, now, 1s);
        admitted_at_ = now;
        require(trace_ && trace_->progress() == Progress::accepted &&
            trace_->mark_dispatched(owner, clock.now()), "BESS simulated dispatch failed");
        if (watts == 0) {
            require(guard_.track_zero_claim(scope_, *intent_, *trace_, arbiter_, clock.now(), permission),
                "BESS zero claim did not match the direction gate");
        }
        const auto readback = read_fixture_setpoint(pool, scheduler, clock, stop);
        const auto read_at = clock.now();
        require(readback && arbiter_.is_current(*intent_, read_at, permission) &&
            trace_->verify_readback(owner, {id, *readback, read_at}, read_at) &&
            arbiter_.complete(*intent_, read_at, permission) == control::DispatchCompletion::current,
            "BESS readback or quiescence verification failed");
    }

    void observe_effect(const domain::DeviceSnapshot& view, TimePoint now) {
        require(intent_ && trace_ && arbiter_.is_current(*intent_, now, permission) &&
            trace_->observe_effect(trace_->request().owner, view, now), "BESS output effect was not observed");
    }

    control::CommandArbiter& arbiter_;
    control::BessDirectionScope scope_;
    control::TouSchedule schedule_;
    control::BessDirectionGuard guard_;
    std::optional<control::PowerIntent> intent_;
    std::optional<domain::StorageCommandTrace> trace_;
    TimePoint admitted_at_{};
};

void serve_simulator(std::uint16_t port = 0) {
    FixturePeer peer(true, false, port);
    std::atomic<unsigned> received{};
    std::atomic_bool failed{};
    std::jthread server([&](std::stop_token stop) {
        try { peer.serve(stop, false, received); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; failed = true; }
    });
    std::cout << Json{{"event", "tcp_simulator_ready"}, {"endpoint", {{"id", "pcs"}, {"address", "127.0.0.1"}, {"port", peer.port}}}}
        .dump() << '\n' << std::flush;
    std::string command;
    require(std::getline(std::cin, command) && command == "quit", "invalid TCP simulator command");
    server.request_stop(); server.join();
    require(!failed, "TCP simulator failed");
    std::cout << Json{{"event", "tcp_simulator_stopped"}, {"received", received.load()}}.dump() << '\n' << std::flush;
}

void serve(bool snapshots, const profiles::ModbusReadProfile* pcs_profile = nullptr,
    bool site_power = false, bool arbitration = false, bool bess = false) {
    FixturePeer healthy, slow;
    std::optional<FixturePeer> pcs;
    platform::SteadyClock clock;
    std::vector endpoints{modbus::TcpEndpoint{"healthy", "127.0.0.1", healthy.port},
                          modbus::TcpEndpoint{"slow", "127.0.0.1", slow.port}};
    std::vector ids(peer_ids.begin(), peer_ids.end());
    if (pcs_profile) {
        pcs.emplace(true, bess);
        endpoints.push_back({std::string(pcs_id), "127.0.0.1", pcs->port});
        ids.push_back(pcs_id);
    }
    using namespace transport;
    std::atomic<unsigned> healthy_reads{}, silent_timeouts{}, received_healthy{}, received_silent{};
    std::atomic<unsigned> pcs_reads{}, received_pcs{};
    std::atomic<bool> accepted_intent{}, simulated_dispatch{}, rejected_mismatch{}, verified_readback{}, observed_effect{};
    std::atomic<bool> arbitration_recovered{};
    BessReport bess_report;
    std::atomic<std::int64_t> readback_us{}, effect_us{};
    std::array<std::atomic<unsigned>, static_cast<std::size_t>(PcsScenario::count)> pcs_scenarios{};
    std::atomic<bool> failed{};
    lab::DeviceSnapshotProbe::Latest pcs_power;
    modbus::TcpPool pool(clock, endpoints, {endpoints.size(), 100ms});
    TransactionScheduler scheduler(clock, ids, {2, endpoints.size(), 500ms});

    const auto peer_work = [&](std::stop_token stop, FixturePeer& peer, bool silent, std::atomic<unsigned>& received) {
        try { peer.serve(stop, silent, received); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; failed = true; }
    };
    std::jthread healthy_peer(peer_work, std::ref(healthy), false, std::ref(received_healthy));
    std::jthread silent_peer(peer_work, std::ref(slow), true, std::ref(received_silent));
    std::jthread pcs_peer;
    if (pcs_profile) { pcs_peer = std::jthread(peer_work, std::ref(*pcs), false, std::ref(received_pcs)); }

    const auto request_work = [&](std::stop_token stop, bool silent) {
        try {
            const std::string_view id = peer_ids[silent ? 1U : 0U];
            std::optional<lab::DeviceSnapshotProbe> snapshot;
            if (snapshots) { snapshot.emplace(silent ? 202U : 201U); }
            while (!stop.stop_requested() && !failed) {
                Words output = untouched;
                ReadStatus code = ReadStatus::invalid_request;
                const auto deadline = clock.now() + (silent ? 200ms : 500ms);
                auto result = scheduler.submit(id, {clock, deadline, stop}, [&](const auto& operation) {
                    code = pool.read_holding(id, 1, 0, output, operation);
                });
                if (stop.stop_requested() && result.admission != Admission::accepted) { return; }
                require(result.admission == Admission::accepted, "TCP workload admission failed");
                const auto completion = result.completion.get();
                if (stop.stop_requested()) { return; }
                const auto observed_at = clock.now();
                if (silent) {
                    require(code == ReadStatus::timeout && output == untouched &&
                        (completion == Completion::expired || completion == Completion::completed), "silent peer response mismatch");
                    if (snapshot) { snapshot->observe(observed_at, observed_at, std::nullopt); }
                    ++silent_timeouts;
                } else {
                    require(code == ReadStatus::ok && completion == Completion::completed && output == registers, "healthy TCP read failed");
                    if (snapshot) { snapshot->observe(observed_at, observed_at, output); }
                    ++healthy_reads;
                }
                std::this_thread::sleep_for(125ms);
            }
        } catch (...) { failed = true; }
    };
    std::jthread healthy_reads_thread(request_work, false);
    std::jthread silent_reads_thread(request_work, true);
    std::jthread pcs_reads_thread;
    if (pcs_profile) {
        pcs_reads_thread = std::jthread([&](std::stop_token stop) {
            try {
                lab::DeviceSnapshotProbe snapshot(203, site_power ? &pcs_power : nullptr);
                std::optional<domain::StorageCommandTrace> trace;
                std::optional<ArbitrationProbe> arbiter;
                std::optional<BessPlayback> bess_playback;
                domain::DeviceSnapshot::TimePoint accepted_at;
                while (!stop.stop_requested() && !failed) {
                    std::vector<domain::PointSample> samples(pcs_profile->point_count() + 1);
                    auto job = scheduler.submit(pcs_id, {clock, clock.now() + 500ms, stop}, [&](const auto& operation) {
                        poll_eh12(pool, *pcs_profile, operation, samples);
                    });
                    if (stop.stop_requested() && job.admission != Admission::accepted) { return; }
                    require(job.admission == Admission::accepted, "EH12 poll admission failed");
                    const auto completed = job.completion.get();
                    if (stop.stop_requested()) { return; }
                    require(completed == Completion::completed, "EH12 scheduled poll failed");
                    const auto now = clock.now();
                    const auto view = snapshot.publish(now, std::move(samples));
                    const auto poll = pcs_reads.load();
                    const auto scenario = scenario_at(poll, bess);
                    verify_pcs_snapshot(*view, scenario, now);
                    const domain::StorageCommandOwner owner{view->stamp().binding, 1};
                    if (pcs_reads == 0) {
                        constexpr std::uint64_t command_id = 1;
                        if (arbitration) {
                            arbiter.emplace(view->stamp().binding);
                            arbiter->begin(*view, now);
                        }
                        trace = domain::StorageCommandTrace::accept({owner, command_id, -200, 0.0, now + 2s}, *view,
                            pcs_limits, now, 1s);
                        require(trace && trace->progress() == domain::StorageCommandProgress::accepted, "EH12 intent admission failed");
                        accepted_intent = true;
                        accepted_at = now;
                        require(trace->mark_dispatched(owner, clock.now()), "simulated EH12 dispatch failed");
                        simulated_dispatch = true;
                        for (const bool correct : {false, true}) {
                            const auto watts = read_fixture_setpoint(pool, scheduler, clock, stop);
                            if (!watts) { return; }
                            const auto read_at = clock.now();
                            if (arbiter) { arbiter->check_evidence(*view, read_at); }
                            require(trace->verify_readback(owner, {command_id, *watts, read_at}, read_at) == correct,
                                "EH12 readback mismatch handling failed");
                            if (correct) {
                                verified_readback = true;
                                readback_us = std::chrono::duration_cast<std::chrono::microseconds>(read_at - accepted_at).count();
                            }
                            else { rejected_mismatch = trace->progress() == domain::StorageCommandProgress::dispatched; }
                        }
                        if (arbiter) { arbiter->complete_first(*view, clock.now()); }
                    } else if (pcs_reads == 1) {
                        if (arbiter) { arbiter->check_evidence(*view, now); }
                        require(trace && trace->observe_effect(owner, *view, now), "EH12 effect lacked fresh TCP telemetry");
                        observed_effect = true;
                        effect_us = std::chrono::duration_cast<std::chrono::microseconds>(now - accepted_at).count();
                        if (arbiter) { arbiter->retire_owner(*view, now); }
                    } else if (arbiter && pcs_reads == 3) {
                        arbiter->rebind(*view, now);
                    } else if (arbiter && pcs_reads == static_cast<unsigned>(PcsScenario::count)) {
                        arbiter->verify_recovery(*view, now);
                        arbitration_recovered = true;
                        if (bess) {
                            auto [command_arbiter, lease] = arbiter->start_bess();
                            bess_playback.emplace(command_arbiter, lease);
                        }
                    }
                    if (bess_playback && !bess_report.complete) {
                        bess_playback->step(poll, *view, now, pool, scheduler, clock, stop, bess_report);
                    }
                    ++pcs_scenarios[static_cast<std::size_t>(scenario)];
                    ++pcs_reads;
                    std::this_thread::sleep_for(125ms);
                }
            } catch (const std::exception& error) { std::cerr << error.what() << '\n'; failed = true; }
        });
    }

    const auto deadline = clock.now() + 3s;
    const auto ready = [&] { return healthy_reads > 0 && silent_timeouts > 0 && (!pcs_profile || pcs_reads > 0); };
    while (!failed && clock.now() < deadline && !ready()) {
        std::this_thread::sleep_for(10ms);
    }
    require(!failed && ready(), "TCP workload did not start");
    const auto emit = [&](std::string_view event) {
        std::cout << "{\"event\":\"" << event << "\",\"healthy_reads\":" << healthy_reads.load()
                  << ",\"silent_timeouts\":" << silent_timeouts.load() << ",\"snapshot_probe\":"
                  << (snapshots ? "true" : "false");
        if (pcs_profile) {
            constexpr std::array names{"discharging", "charging", "idle", "invalid", "faulted_pcs", "alarm", "missing_health", "inactive"};
            static_assert(names.size() == static_cast<std::size_t>(PcsScenario::count));
            std::cout << ",\"pcs_reads\":" << pcs_reads.load() << ",\"pcs_scenarios\":{";
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (i) { std::cout << ','; }
                std::cout << '"' << names[i] << "\":" << pcs_scenarios[i].load();
            }
            std::cout << "},\"pcs_feedback\":{\"accepted\":" << (accepted_intent ? "true" : "false")
                      << ",\"simulated_dispatch\":" << (simulated_dispatch ? "true" : "false")
                      << ",\"rejected_mismatch\":" << (rejected_mismatch ? "true" : "false")
                      << ",\"readback_verified\":" << (verified_readback ? "true" : "false")
                      << ",\"effect_observed\":" << (observed_effect ? "true" : "false") << '}';
        }
        if (arbitration) {
            std::cout << ",\"arbitration\":{\"recovered\":" << (arbitration_recovered ? "true" : "false")
                      << ",\"readback_us\":" << readback_us.load() << ",\"effect_us\":" << effect_us.load() << '}';
        }
        if (bess && event == "tcp_stopped") {
            std::cout << ",\"bess\":{\"complete\":" << (bess_report.complete ? "true" : "false")
                      << ",\"charge_w\":" << bess_report.charge_w << ",\"discharge_budget_w\":" << bess_report.discharge_budget_w
                      << ",\"zero_effect_us\":" << bess_report.zero_effect_us
                      << ",\"charge_effect_us\":" << bess_report.charge_effect_us << '}';
        }
        std::cout << "}\n" << std::flush;
    };
    emit("tcp_ready");
    std::string command;
    while (std::getline(std::cin, command) && command != "quit") {
        require(!failed, "TCP fixture failed before stats");
        if (site_power && command == "site-power") {
            const auto sample = lab::project_site_power(pcs_power, domain::PointId::battery_active_power);
            std::cout << nlohmann::json{{"event", "tcp_power"}, {"sample", sample}}.dump() << '\n' << std::flush;
        } else {
            require(command == "stats", "expected stats from active TCP workload");
            emit("tcp_stats");
        }
    }
    require(command == "quit", "expected workload shutdown");
    healthy_reads_thread.request_stop();
    silent_reads_thread.request_stop();
    pcs_reads_thread.request_stop();
    scheduler.shutdown();
    healthy_reads_thread.join();
    silent_reads_thread.join();
    if (pcs_reads_thread.joinable()) { pcs_reads_thread.join(); }
    healthy_peer.request_stop();
    silent_peer.request_stop();
    pcs_peer.request_stop();
    healthy_peer.join();
    silent_peer.join();
    if (pcs_peer.joinable()) { pcs_peer.join(); }
    require(!failed && received_healthy >= healthy_reads && received_silent >= silent_timeouts,
        "TCP workload lost peer-side evidence");
    if (snapshots) { require(healthy_reads >= 4 && silent_timeouts >= 4, "TCP snapshot did not publish a new epoch"); }
    if (pcs_profile) {
        require(received_pcs >= 3U * pcs_reads.load() + (bess ? 4U : 2U) && rejected_mismatch && verified_readback && observed_effect &&
            std::ranges::all_of(pcs_scenarios, [](const auto& value) { return value.load() > 0; }),
            "EH12 snapshot scenario coverage incomplete");
    }
    require(!arbitration || arbitration_recovered, "EH12 arbitration scenario coverage incomplete");
    require(!bess || bess_report.complete, "EH12 BESS scenario coverage incomplete");
    emit("tcp_stopped");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "check")) { check(); }
        else if (argc == 2 && std::string_view(argv[1]) == "serve") { serve(false); }
        else if (argc == 2 && std::string_view(argv[1]) == "serve-simulator") { serve_simulator(); }
        else if (argc == 3 && std::string_view(argv[1]) == "serve-simulator") {
            const auto port = std::stoul(argv[2]);
            require(port > 0 && port <= UINT16_MAX, "invalid simulator port");
            serve_simulator(static_cast<std::uint16_t>(port));
        }
        else if (argc == 2 && std::string_view(argv[1]) == "serve-snapshot") { serve(true); }
        else if (argc == 3 && (std::string_view(argv[1]) == "serve-pcs" ||
            std::string_view(argv[1]) == "serve-site-power" || std::string_view(argv[1]) == "serve-arbitration" ||
            std::string_view(argv[1]) == "serve-bess")) {
            const auto loaded = profiles::load_modbus_read_profile_file(argv[2]);
            require(loaded.profile && loaded.profile->id() == "eh12.emu" && loaded.profile->transport() == profiles::ReadTransport::tcp &&
                loaded.profile->function() == profiles::ReadFunction::input_registers && loaded.profile->blocks().size() == 1,
                "invalid EH12 profile");
            const std::string_view mode = argv[1];
            serve(true, loaded.profile.get(), mode != "serve-pcs", mode == "serve-arbitration" || mode == "serve-bess",
                mode == "serve-bess");
        } else { throw std::runtime_error("usage: sbk-edge-dv02-tcp-lab check|serve|serve-snapshot|serve-pcs PROFILE|serve-site-power PROFILE|serve-arbitration PROFILE|serve-bess PROFILE"); }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
