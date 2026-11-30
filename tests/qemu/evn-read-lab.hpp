#pragma once

#include <sbk_edge/modbus/evn_read_tcp.hpp>
#include <sbk_edge/modbus/solarbk_control.hpp>
#include <sbk_edge/modbus/solarbk_registers.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include "evn-control-lab.hpp"

#include <arpa/inet.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace sbk::edge::lab {

class EvnReadLab final {
public:
    struct SolarBkCapture {
        modbus::SolarBkInputMap map;
        std::chrono::steady_clock::time_point valid_until;
    };

    EvnReadLab(const std::string& address, std::uint16_t port, const std::string& device, modbus::EvnUnitRoutes routes,
        const std::string& writer_address, std::uint8_t solarbk_unit, std::optional<EvnControlLab::SolarBkLimits> solarbk_limits)
        : routes_(routes), solarbk_unit_(solarbk_unit), solarbk_control_(solarbk_limits.has_value()) {
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons(port);
        if (!routes.valid() || solarbk_unit > 247 || solarbk_unit == routes.legacy || solarbk_unit == routes.current ||
            (solarbk_control_ && (solarbk_unit == 0 || writer_address.empty())) ||
            port == 0 || device.empty() || device.size() >= IFNAMSIZ ||
            if_nametoindex(device.c_str()) == 0 || inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1 ||
            endpoint.sin_addr.s_addr == INADDR_ANY) {
            throw std::runtime_error("invalid EVN LAN fixture");
        }
        if (!writer_address.empty()) {
            if (inet_pton(AF_INET, writer_address.c_str(), &writer_address_) != 1 || writer_address_.s_addr == INADDR_ANY) {
                throw std::runtime_error("invalid EVN lab writer address");
            }
            control_.emplace(solarbk_limits);
        }
        listener_.fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listener_.fd < 0 || ::setsockopt(listener_.fd, SOL_SOCKET, SO_BINDTODEVICE, device.c_str(),
                static_cast<socklen_t>(device.size() + 1)) != 0 ||
            ::bind(listener_.fd, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) != 0 ||
            ::listen(listener_.fd, static_cast<int>(max_clients)) != 0) {
            throw std::runtime_error("bind EVN LAN fixture failed");
        }
        worker_ = std::jthread([this](std::stop_token stop) {
            try { run(stop); }
            catch (...) { failed_.store(true); }
        });
    }

    void publish(northbound::EvnProjection view, bool ready, std::optional<SolarBkCapture> solarbk) {
        latest_.store(std::make_shared<const Capture>(Capture{std::move(view), ready, std::move(solarbk)}));
    }

    [[nodiscard]] unsigned replies() const noexcept { return replies_.load(); }
    [[nodiscard]] unsigned timed_out() const noexcept { return timed_out_.load(); }
    [[nodiscard]] unsigned high_watermark() const noexcept { return high_watermark_.load(); }
    [[nodiscard]] bool failed() const noexcept { return failed_.load(); }
    [[nodiscard]] EvnControlLab* command_control() noexcept { return control_ ? &*control_ : nullptr; }
    [[nodiscard]] std::optional<EvnControlLab::Report> control_report() const {
        return control_ ? std::optional(control_->report()) : std::nullopt;
    }
    [[nodiscard]] bool pause_control(bool paused) noexcept {
        if (!control_) { return false; }
        control_->pause(paused);
        return true;
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t max_clients = 4;
    static constexpr auto frame_timeout = std::chrono::milliseconds(500);
    static constexpr auto idle_timeout = std::chrono::seconds(3);

    struct Socket {
        int fd{-1};
        ~Socket() { close(); }
        void close() noexcept {
            if (fd >= 0) { ::close(std::exchange(fd, -1)); }
        }
    };
    struct Client {
        Socket socket;
        std::array<std::uint8_t, modbus::modbus_tcp_max_adu> input;
        std::size_t have{};
        std::size_t need{modbus::modbus_tcp_length_prefix};
        modbus::EvnTcpReply reply;
        std::size_t sent{};
        Clock::time_point deadline{};
        modbus::EvnControlSession control;
        std::uint64_t connection{};
        bool write_allowed{};
        [[nodiscard]] EvnControlLab::Peer control_peer() const noexcept {
            return {control::CommandSource::modbus, connection};
        }
    };
    struct Capture {
        northbound::EvnProjection view;
        bool control_ready;
        std::optional<SolarBkCapture> solarbk;
    };

    [[nodiscard]] static bool fresh(const Capture* sample, Clock::time_point now) noexcept {
        if (!sample || now < sample->view.capture.captured_at ||
            now - sample->view.capture.captured_at > sample->view.capture.max_age) { return false; }
        const auto& view = sample->view;
        for (std::size_t i = 0; i < view.fields.size(); ++i) {
            if (i == static_cast<std::size_t>(northbound::EvnMetric::previous_day_kwh)) { continue; }
            const auto& field = view.fields[i];
            if (field.value && field.oldest_sample_at && now - *field.oldest_sample_at > view.capture.max_age) {
                // A new capture is needed to recompute per-device availability.
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] static std::uint16_t wire_word(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
        return static_cast<std::uint16_t>((static_cast<unsigned>(bytes[offset]) << 8U) | bytes[offset + 1]);
    }

    [[nodiscard]] static modbus::EvnTcpReply register_reply(std::span<const std::uint8_t> bytes,
        std::span<const std::uint16_t> words) noexcept {
        modbus::EvnTcpReply result;
        result.size = 9 + 2U * words.size();
        std::ranges::copy(bytes.first(8), result.bytes.begin());
        result.bytes[5] = static_cast<std::uint8_t>(result.size - modbus::modbus_tcp_length_prefix);
        result.bytes[8] = static_cast<std::uint8_t>(2U * words.size());
        for (std::size_t i = 0; i < words.size(); ++i) {
            result.bytes[9 + 2 * i] = static_cast<std::uint8_t>(words[i] >> 8U);
            result.bytes[10 + 2 * i] = static_cast<std::uint8_t>(words[i]);
        }
        return result;
    }

    [[nodiscard]] bool ready_for_control(const Capture* sample, Clock::time_point now) const noexcept {
        return sample && sample->control_ready &&
            (!solarbk_control_ || (sample->solarbk && now <= sample->solarbk->valid_until));
    }

    void overlay_solarbk_state(std::uint16_t address, std::span<std::uint16_t> words) const noexcept {
        if (!solarbk_control_) { return; }
        const auto policy = control_->state();
        const bool external_mode = policy.mode == control::SitePolicyMode::external_slave;
        constexpr auto flag = [](modbus::SolarBkFeedbackFlag value) { return static_cast<std::uint16_t>(value); };
        const auto merge = [&](std::uint16_t at, std::uint16_t mask, std::uint16_t value) {
            if (at >= address && static_cast<std::size_t>(at - address) < words.size()) {
                auto& current = words[at - address];
                current = static_cast<std::uint16_t>((current & ~mask) | value);
            }
        };
        constexpr auto split = flag(modbus::SolarBkFeedbackFlag::split_target_writes);
        constexpr auto mode = flag(modbus::SolarBkFeedbackFlag::external_mode);
        constexpr auto heartbeat = flag(modbus::SolarBkFeedbackFlag::heartbeat_alive);
        constexpr std::uint16_t heartbeat_expired = 1U << 4U;
        std::uint16_t flags = split;
        if (external_mode) { flags |= mode; }
        if (policy.external) { flags |= heartbeat; }
        merge(42, split | mode | heartbeat, flags);
        merge(55, heartbeat_expired, external_mode && !policy.external ? heartbeat_expired : 0);
    }

    [[nodiscard]] modbus::EvnTcpReply solarbk_write(Client& client, std::span<const std::uint8_t> bytes, bool ready) {
        using Exception = modbus::EvnException;
        const auto error = [&](Exception code) { return modbus::evn_exception_reply(bytes, code); };
        if (!client.write_allowed || !solarbk_control_) { return error(Exception::illegal_function); }
        const bool single = bytes[7] == 6;
        if ((single && bytes.size() != 12) || (!single && bytes.size() < 13)) { return error(Exception::illegal_value); }
        const auto quantity = single ? 1U : wire_word(bytes, 10);
        if (!single && (quantity == 0 || quantity > 123 || bytes[12] != 2U * quantity ||
            bytes.size() != 13U + 2U * quantity)) { return error(Exception::illegal_value); }
        std::array<std::uint16_t, 4> words;
        if (quantity > words.size()) { return error(Exception::illegal_address); }
        const auto start = single ? 10U : 13U;
        for (std::size_t i = 0; i < quantity; ++i) { words[i] = wire_word(bytes, start + 2U * i); }
        const auto policy = control_->state();
        const auto prepared = modbus::decode_solarbk_holding_write({policy, true, true, true, true, false},
            wire_word(bytes, 8), std::span(words).first(quantity));
        switch (prepared.status) {
            case modbus::SolarBkWriteStatus::illegal_address: return error(Exception::illegal_address);
            case modbus::SolarBkWriteStatus::illegal_value: return error(Exception::illegal_value);
            case modbus::SolarBkWriteStatus::unavailable: return error(Exception::unavailable);
            case modbus::SolarBkWriteStatus::ok: break;
        }
        if (!prepared.change) { return error(Exception::unavailable); }
        if (const auto rejected = control_->submit(client.control_peer(), *prepared.change, ready)) { return error(*rejected); }
        modbus::EvnTcpReply echo;
        echo.size = 12;
        std::ranges::copy(bytes.first(echo.size), echo.bytes.begin());
        echo.bytes[5] = 6;
        return echo;
    }

    [[nodiscard]] modbus::EvnTcpReply solarbk_reply(Client& client, std::span<const std::uint8_t> bytes,
        Clock::time_point now, bool ready, const Capture* sample) {
        using Exception = modbus::EvnException;
        const auto error = [&](Exception code) { return modbus::evn_exception_reply(bytes, code); };
        const auto function = bytes[7];
        if (function == 6 || function == 16) { return solarbk_write(client, bytes, ready); }
        if (function != 4 && !(function == 3 && solarbk_control_)) { return error(Exception::illegal_function); }
        if (bytes.size() != 12) { return error(Exception::illegal_value); }
        const auto address = wire_word(bytes, 8);
        const auto quantity = wire_word(bytes, 10);
        if (quantity == 0 || quantity > modbus::solarbk_max_read_words) { return error(Exception::illegal_value); }
        std::array<std::uint16_t, modbus::solarbk_max_read_words> storage;
        const auto words = std::span(storage).first(quantity);
        if (function == 3) {
            const auto policy = control_->state();
            const modbus::SolarBkControlView view{policy, true, true, true, true, false};
            if (!modbus::read_solarbk_holding_registers(view, address, words)) { return error(Exception::illegal_address); }
            return register_reply(bytes, words);
        }
        if (!modbus::solarbk_valid_input_window(address, quantity)) { return error(Exception::illegal_address); }
        if (!sample || !sample->solarbk || now > sample->solarbk->valid_until ||
            !sample->solarbk->map.read(address, words, now)) { return error(Exception::unavailable); }
        overlay_solarbk_state(address, words);
        return register_reply(bytes, words);
    }

    [[nodiscard]] modbus::EvnTcpReply reply(Client& client, std::span<const std::uint8_t> bytes, Clock::time_point now) {
        const auto sample = latest_.load();
        const auto* current_sample = fresh(sample.get(), now) ? sample.get() : nullptr;
        const bool ready = ready_for_control(current_sample, now);
        if (control_) { control_->refresh(ready); }
        if (solarbk_unit_ != 0 && bytes[6] == solarbk_unit_) {
            // A request on a different route must invalidate any staged EVN half-word.
            client.control.reset();
            return solarbk_reply(client, bytes, now, ready, sample.get());
        }
        const auto* view = current_sample ? &current_sample->view : nullptr;
        if (!control_) { return modbus::read_evn_tcp_adu(bytes, routes_, view); }
        const auto capacity_w = control_->context(ready).controllable_capacity_w;
        if (client.write_allowed) {
            const auto prepared = client.control.prepare(bytes, routes_, capacity_w, now);
            if (prepared.reply.size != 0) {
                if (prepared.command) {
                    const auto& command = *prepared.command;
                    const control::GridLimitChange change{command.target_import_w, command.enable,
                        command.requires_enabled, command.percentage_basis_w};
                    const auto error = control_->submit(client.control_peer(), change, ready);
                    if (error) { return modbus::evn_exception_reply(bytes, *error); }
                }
                return prepared.reply;
            }
        }
        const auto policy = control_->state().grid;
        const modbus::EvnControlView readback{policy.stored_import_w, policy.setpoint_enabled, capacity_w};
        if (!view) { return modbus::read_evn_tcp_adu(bytes, routes_, nullptr, &readback); }
        auto current = *view;
        current.enable_applied = policy.setpoint_enabled && ready;
        current.limit_applied_kw = {domain::PointQuality::good, northbound::evn_export_kw(policy.effective_import_w()), now, now};
        return modbus::read_evn_tcp_adu(bytes, routes_, &current, &readback);
    }

    void close(Client& client) {
        if (control_) { control_->close(client.control_peer()); }
        client.control.reset();
        client.socket.close();
    }

    void read(Client& client, Clock::time_point now) {
        const auto received = ::recv(client.socket.fd, client.input.data() + client.have, client.need - client.have, 0);
        if (received <= 0) {
            if (received == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { close(client); }
            return;
        }
        if (client.have == 0) { client.deadline = now + frame_timeout; }
        client.have += static_cast<std::size_t>(received);
        if (client.have != client.need) { return; }
        if (client.have == modbus::modbus_tcp_length_prefix) {
            client.need = modbus::evn_tcp_adu_size(std::span(client.input).first(client.have));
            if (client.need == 0) { close(client); }
            return;
        }
        client.reply = reply(client, std::span(client.input).first(client.have), now);
        if (client.reply.size == 0) { close(client); }
        client.deadline = now + frame_timeout;
    }

    void flush(Client& client, Clock::time_point now) {
        const auto sent = ::send(client.socket.fd, client.reply.bytes.data() + client.sent, client.reply.size - client.sent,
            MSG_NOSIGNAL);
        if (sent <= 0) {
            if (sent == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { close(client); }
            return;
        }
        client.sent += static_cast<std::size_t>(sent);
        if (client.sent == client.reply.size) {
            ++replies_;
            client.have = client.sent = client.reply.size = 0;
            client.need = modbus::modbus_tcp_length_prefix;
            client.deadline = now + idle_timeout;
        }
    }

    void accept(Clock::time_point now) noexcept {
        sockaddr_in source{};
        socklen_t source_size = sizeof(source);
        const auto fd = ::accept4(listener_.fd, reinterpret_cast<sockaddr*>(&source), &source_size, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) { return; }
        Client* spare = nullptr;
        unsigned active = 0;
        for (auto& slot : clients_) {
            if (slot.socket.fd >= 0) { ++active; }
            else if (!spare) { spare = &slot; }
        }
        if (!spare || connection_sequence_ == std::numeric_limits<std::uint64_t>::max()) { ::close(fd); return; }
        spare->socket.fd = fd;
        spare->connection = ++connection_sequence_;
        spare->write_allowed = control_ && source_size == sizeof(source) && source.sin_family == AF_INET &&
            source.sin_addr.s_addr == writer_address_.s_addr;
        spare->have = spare->sent = spare->reply.size = 0;
        spare->need = modbus::modbus_tcp_length_prefix;
        spare->deadline = now + idle_timeout;
        high_watermark_.store(std::max(high_watermark_.load(), active + 1U));
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::array<pollfd, max_clients + 1> events;
            events[0] = {listener_.fd, POLLIN, 0};
            for (std::size_t i = 0; i < clients_.size(); ++i) {
                const auto& client = clients_[i];
                events[i + 1] = {client.socket.fd, static_cast<short>(client.reply.size != 0 ? POLLOUT : POLLIN), 0};
            }
            if (::poll(events.data(), events.size(), 15) < 0) {
                if (errno == EINTR) { continue; }
                failed_.store(true);
                return;
            }
            const auto now = Clock::now();
            for (std::size_t i = 0; i < clients_.size(); ++i) {
                auto& client = clients_[i];
                const auto ready = events[i + 1].revents;
                if (client.socket.fd < 0) { continue; }
                if (now >= client.deadline) {
                    ++timed_out_;
                    close(client);
                } else if ((ready & (POLLERR | POLLNVAL)) != 0) { close(client); }
                else if ((ready & POLLOUT) != 0) { flush(client, now); }
                else if ((ready & POLLIN) != 0) { read(client, now); }
                else if ((ready & POLLHUP) != 0) { close(client); }
            }
            if ((events[0].revents & POLLIN) != 0) { accept(now); }
            if (control_) {
                const auto sample = latest_.load();
                control_->tick(ready_for_control(fresh(sample.get(), now) ? sample.get() : nullptr, now));
            }
        }
    }

    modbus::EvnUnitRoutes routes_;
    std::uint8_t solarbk_unit_;
    bool solarbk_control_;
    Socket listener_;
    std::array<Client, max_clients> clients_;
    std::atomic<std::shared_ptr<const Capture>> latest_;
    std::optional<EvnControlLab> control_;
    in_addr writer_address_{};
    std::uint64_t connection_sequence_{};
    std::atomic<unsigned> replies_{}, timed_out_{}, high_watermark_{};
    std::atomic<bool> failed_{};
    std::jthread worker_;
};

}  // namespace sbk::edge::lab
