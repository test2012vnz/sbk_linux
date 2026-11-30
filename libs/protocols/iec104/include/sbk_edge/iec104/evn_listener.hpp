#pragma once

#include <sbk_edge/iec104/evn_control.hpp>
#include <sbk_edge/iec104/evn_listener_ports.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include <cs104_slave.h>

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace sbk::edge::iec104 {

class EvnListener final {
public:
    using Clock = std::chrono::steady_clock;
    inline static constexpr int max_slots = 4;
    inline static constexpr int apci_window = 8;

    struct ControlBinding {
        EvnCommandPort& owner;
        std::string writer_address;
        bool direct_operate_allowed;
    };

    struct Config {
        std::string address;
        std::uint16_t port;
        std::uint16_t common_address;
        iec104::EvnProfile profile;
        std::int16_t offset_minutes;
        std::chrono::milliseconds period;
        int clients;
        UtcSource utc_now{};
        std::optional<ControlBinding> control{};
        EvnArchiveFeed* archive{};
        std::string archive_peer{};
    };

    struct Report {
        unsigned opened{};
        unsigned closed{};
        unsigned activated{};
        unsigned deactivated{};
        unsigned max_open{};
        unsigned interrogations{};
        unsigned rejected{};
        unsigned periodic_batches{};
        unsigned skipped_batches{};
        unsigned selects{}, accepted{}, committed{}, denied{}, retired{};
    };

    explicit EvnListener(Config config) : config_(std::move(config)) {
        using namespace std::chrono_literals;
        in_addr address{};
        if (inet_pton(AF_INET, config_.address.c_str(), &address) != 1 || address.s_addr == INADDR_ANY ||
            config_.port == 0 || config_.common_address == 0 || config_.common_address == UINT16_MAX ||
            config_.clients < 1 || config_.clients > max_slots || config_.period < 100ms || config_.period > 1min ||
            config_.offset_minutes < -840 || config_.offset_minutes > 840 || !slave_) {
            throw std::invalid_argument("invalid IEC104 lab config");
        }
        if (config_.control && (inet_pton(AF_INET, config_.control->writer_address.c_str(), &writer_) != 1 ||
            writer_.s_addr == INADDR_ANY)) {
            throw std::invalid_argument("invalid IEC104 lab writer address");
        }
        if (config_.archive && (config_.archive->station().common_address != config_.common_address ||
            inet_pton(AF_INET, config_.archive_peer.c_str(), &archive_peer_) != 1 ||
            archive_peer_.s_addr == INADDR_ANY)) { throw std::invalid_argument("invalid IEC104 replay peer"); }
        const auto slave = slave_.get();
        CS104_Slave_setLocalAddress(slave, config_.address.c_str());
        CS104_Slave_setLocalPort(slave, config_.port);
        CS104_Slave_setMaxOpenConnections(slave, config_.clients);
        CS104_Slave_setServerMode(slave, CS104_MODE_CONNECTION_IS_REDUNDANCY_GROUP);
        const auto parameters = CS104_Slave_getConnectionParameters(slave);
        *parameters = {apci_window, 4, 5, 3, 1, 10};
        CS104_Slave_setAllowedCAHandler(slave, [](void* context, int ca) {
            return ca == static_cast<EvnListener*>(context)->config_.common_address;
        }, this);
        CS104_Slave_setInterrogationHandler(slave, [](void* context, IMasterConnection peer, CS101_ASDU request, std::uint8_t qoi) {
            return static_cast<EvnListener*>(context)->interrogate(peer, request, qoi);
        }, this);
        CS104_Slave_setConnectionEventHandler(slave, [](void* context, IMasterConnection peer, CS104_PeerConnectionEvent event) {
            static_cast<EvnListener*>(context)->on_connection(peer, event);
        }, this);
        if (config_.archive) {
            CS104_Slave_setRawMessageHandler(slave, [](void* context, IMasterConnection peer, std::uint8_t* frame, int bytes, bool sent) {
                static_cast<EvnListener*>(context)->observe_replay_frame(peer, frame, bytes, sent);
            }, this);
        }
        if (config_.control) {
            CS104_Slave_setASDUHandler(slave, [](void* context, IMasterConnection peer, CS101_ASDU request) {
                return static_cast<EvnListener*>(context)->command(peer, request);
            }, this);
        }
        CS104_Slave_startThreadless(slave);
        if (!CS104_Slave_isRunning(slave)) { throw std::runtime_error("cannot bind IEC104 lab listener"); }
        worker_ = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                CS104_Slave_tick(slave_.get());
                complete_command();
                const auto now = Clock::now();
                periodic(now);
                if (config_.archive) { run_archive(now); }
                std::this_thread::sleep_for(5ms);
            }
        });
    }

    ~EvnListener() {
        worker_.request_stop();
        worker_.join();
        CS104_Slave_stopThreadless(slave_.get());
        for (auto& slot : slots_) { release_command(slot); }
    }

    void publish(const northbound::EvnProjection& projection, bool control_ready = false) {
        latest_.store(std::make_shared<const Capture>(Capture{projection, control_ready}));
    }

    void clear_snapshot() noexcept { latest_.store(nullptr); }

    [[nodiscard]] Report report() const {
        const std::scoped_lock lock(report_mutex_);
        return report_;
    }

private:
    struct Slot {
        IMasterConnection peer{};
        bool active{};
        Clock::time_point due{};
        std::uint64_t session{};
        bool write_allowed{};
        bool replay_allowed{};
        iec104::EvnSelectGate gate;
    };
    struct Capture {
        northbound::EvnProjection projection;
        bool control_ready;
    };
    struct PendingCommand {
        IMasterConnection peer;
        std::uint64_t session;
        CS101_ASDU reply;
        EvnCommandPort::Completion completion;
    };

    [[nodiscard]] static bool fresh(const Capture* sample, Clock::time_point now) noexcept {
        return sample && now >= sample->projection.capture.captured_at &&
            now - sample->projection.capture.captured_at <= sample->projection.capture.max_age;
    }

    [[nodiscard]] bool command_ready(Clock::time_point now) const noexcept {
        const auto sample = latest_.load();
        if (!fresh(sample.get(), now) || !sample->control_ready) { return false; }
        for (std::size_t i = 0; i < sample->projection.fields.size(); ++i) {
            if (i == static_cast<std::size_t>(northbound::EvnMetric::previous_day_kwh)) { continue; }
            const auto& field = sample->projection.fields[i];
            if (field.value && field.oldest_sample_at && now - *field.oldest_sample_at > sample->projection.capture.max_age) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] northbound::EvnProjection snapshot_at(Clock::time_point now) const noexcept {
        const auto sample = latest_.load();
        if (!fresh(sample.get(), now)) {
            northbound::EvnProjection unavailable{};
            unavailable.device_status_fault = true;
            return unavailable;
        }
        auto capture = sample->projection;
        const auto expired = [&](const auto& field) {
            return field.oldest_sample_at && now - *field.oldest_sample_at > capture.capture.max_age;
        };
        for (std::size_t i = 0; i < capture.fields.size(); ++i) {
            if (i != static_cast<std::size_t>(northbound::EvnMetric::previous_day_kwh) && expired(capture.fields[i])) {
                capture.fields[i] = {domain::PointQuality::stale, {}, {}, {}};
                if (i == static_cast<std::size_t>(northbound::EvnMetric::active_out_kw)) {
                    capture.device_status_fault = true;
                }
            }
        }
        if (capture.device_status_fault) { capture.enable_applied = false; }
        if (expired(capture.limit_applied_kw)) {
            capture.enable_applied = false;
            capture.limit_applied_kw = {domain::PointQuality::stale, {}, {}, {}};
        }
        if (config_.control) {
            const auto policy = config_.control->owner.state();
            const auto grid = policy.grid;
            capture.enable_applied = grid.setpoint_enabled && sample->control_ready && !capture.device_status_fault;
            const bool export_policy = policy.mode == control::SitePolicyMode::evn_export_limit ||
                policy.mode == control::SitePolicyMode::export_limit || policy.mode == control::SitePolicyMode::no_limit;
            if (export_policy && !expired(capture.limit_applied_kw)) {
                capture.limit_applied_kw = {domain::PointQuality::good, northbound::evn_export_kw(grid.effective_import_w()), now, now};
            } else {
                capture.limit_applied_kw = {};
            }
        }
        return capture;
    }

    [[nodiscard]] bool encode(iec104::MonitoringCause cause, Clock::time_point now) noexcept {
        const EvnStationTime station{config_.utc_now ? config_.utc_now() : std::nullopt, config_.offset_minutes};
        return batch_.encode(config_.profile, cause, config_.common_address, snapshot_at(now), station);
    }

    bool interrogate(IMasterConnection peer, CS101_ASDU request, std::uint8_t qoi) {
        const bool wrong_ca = CS101_ASDU_getCA(request) != config_.common_address;
        if (wrong_ca || qoi != 20 || CS101_ASDU_getNumberOfElements(request) != 1 ||
            CS101_ASDU_getCOT(request) != CS101_COT_ACTIVATION || CS101_ASDU_isTest(request) || CS101_ASDU_isNegative(request)) {
            bool sent;
            if (wrong_ca) {
                CS101_ASDU_setCOT(request, CS101_COT_UNKNOWN_CA);
                CS101_ASDU_setNegative(request, true);
                sent = IMasterConnection_sendASDU(peer, request);
            } else {
                sent = IMasterConnection_sendACT_CON(peer, request, true);
            }
            if (!sent) { IMasterConnection_close(peer); }
            const std::scoped_lock lock(report_mutex_);
            ++report_.rejected;
            return true;
        }
        if (!encode(iec104::MonitoringCause::station_interrogation, Clock::now())) {
            if (!IMasterConnection_sendACT_CON(peer, request, true)) { IMasterConnection_close(peer); }
            return true;
        }
        if (!IMasterConnection_sendACT_CON(peer, request, false) || !IMasterConnection_sendASDU(peer, batch_.measurements()) ||
            (batch_.status() && !IMasterConnection_sendASDU(peer, batch_.status())) ||
            !IMasterConnection_sendACT_TERM(peer, request)) {
            IMasterConnection_close(peer);
            return true;
        }
        const std::scoped_lock lock(report_mutex_);
        ++report_.interrogations;
        return true;
    }

    [[nodiscard]] static bool from_peer(IMasterConnection peer, in_addr expected) noexcept {
        std::array<char, 64> address{};
        const auto length = IMasterConnection_getPeerAddress(peer, address.data(), static_cast<int>(address.size()));
        if (length <= 0 || static_cast<std::size_t>(length) >= address.size()) { return false; }
        const std::string_view endpoint(address.data(), static_cast<std::size_t>(length));
        const auto colon = endpoint.find(':');
        in_addr remote{};
        if (colon == std::string_view::npos) { return false; }
        address[colon] = '\0';
        return inet_pton(AF_INET, address.data(), &remote) == 1 && remote.s_addr == expected.s_addr;
    }

    void confirm(IMasterConnection peer, CS101_ASDU request, bool accepted, bool terminate = false) {
        if (!IMasterConnection_sendACT_CON(peer, request, !accepted) ||
            (terminate && !IMasterConnection_sendACT_TERM(peer, request))) { IMasterConnection_close(peer); }
    }

    bool command(IMasterConnection peer, CS101_ASDU request) {
        const auto type = CS101_ASDU_getTypeID(request);
        if (type != C_SC_NA_1 && type != C_SE_NC_1) { return false; }
        const auto slot = std::ranges::find(slots_, peer, &Slot::peer);
        const auto deny = [&] {
            if (slot != slots_.end()) { slot->gate.reset(); }
            confirm(peer, request, false);
            const std::scoped_lock lock(report_mutex_);
            ++report_.denied;
            return true;
        };
        const auto now = Clock::now();
        if (slot == slots_.end() || !slot->active || !slot->write_allowed || !command_ready(now)) { return deny(); }
        auto& control = *config_.control;
        const auto view = control.owner.state();
        const auto context = control.owner.context(true);
        const auto decoded = iec104::decode_evn_grid_command(config_.profile, request, config_.common_address,
            context.controllable_capacity_w);
        if (!decoded.command || !control::propose_grid_limit(view.grid, decoded.command->change, context)) { return deny(); }
        const auto& command = *decoded.command;
        if (command.select) {
            if (!slot->gate.select(command, view.grid.revision, now)) { return deny(); }
            confirm(peer, request, true);
            const std::scoped_lock lock(report_mutex_);
            ++report_.selects;
            return true;
        }
        if (!slot->gate.execute(command, view.grid.revision, now, control.direct_operate_allowed) || pending_) { return deny(); }
        const auto copy = CS101_ASDU_clone(request, &command_storage_);
        if (!copy) { return deny(); }
        EvnCommandPort::Completion completion;
        try { completion = std::make_shared<std::atomic<EvnCommandPort::Outcome>>(EvnCommandPort::Outcome::pending); }
        catch (const std::bad_alloc&) { return deny(); }
        if (!control.owner.admit_iec104(slot->session, command.change, view.grid.revision, completion)) { return deny(); }
        pending_ = PendingCommand{peer, slot->session, copy, std::move(completion)};
        const std::scoped_lock lock(report_mutex_);
        ++report_.accepted;
        return true;
    }

    void complete_command() {
        if (!pending_) { return; }
        const auto outcome = pending_->completion->load();
        if (outcome == EvnCommandPort::Outcome::pending) { return; }
        const auto item = std::exchange(pending_, std::nullopt);
        const bool committed = outcome == EvnCommandPort::Outcome::committed;
        confirm(item->peer, item->reply, committed, committed);
        const std::scoped_lock lock(report_mutex_);
        if (committed) { ++report_.committed; }
        else { ++report_.retired; }
    }

    void release_command(Slot& slot) {
        slot.gate.reset();
        if (!slot.session || !config_.control) { return; }
        config_.control->owner.close_iec104(slot.session);
        if (pending_ && pending_->session == slot.session) {
            const bool committed = pending_->completion->load() == EvnCommandPort::Outcome::committed;
            pending_.reset();
            const std::scoped_lock lock(report_mutex_);
            if (committed) { ++report_.committed; }
            else { ++report_.retired; }
        }
    }

    void on_connection(IMasterConnection peer, CS104_PeerConnectionEvent event) {
        using namespace std::chrono_literals;
        auto slot = std::ranges::find(slots_, peer, &Slot::peer);
        if (event == CS104_CON_EVENT_CONNECTION_OPENED) {
            if (slot != slots_.end()) { return; }
            slot = std::ranges::find(slots_, nullptr, &Slot::peer);
            if (slot == slots_.end()) { IMasterConnection_close(peer); return; }
            if (session_ == std::numeric_limits<std::uint64_t>::max()) { IMasterConnection_close(peer); return; }
            slot->peer = peer;
            slot->session = ++session_;
            slot->write_allowed = config_.control && from_peer(peer, writer_);
            slot->replay_allowed = config_.archive && from_peer(peer, archive_peer_);
            const auto open = std::ranges::count_if(slots_, [](const Slot& item) { return item.peer != nullptr; });
            const std::scoped_lock lock(report_mutex_);
            ++report_.opened;
            report_.max_open = std::max(report_.max_open, static_cast<unsigned>(open));
            return;
        }
        if (slot == slots_.end()) { return; }
        if (event == CS104_CON_EVENT_CONNECTION_CLOSED || event == CS104_CON_EVENT_DEACTIVATED) {
            release_command(*slot);
            if (replay_ && replay_->peer == peer) { replay_.reset(); }
        }
        const std::scoped_lock lock(report_mutex_);
        switch (event) {
            case CS104_CON_EVENT_CONNECTION_CLOSED: *slot = {}; ++report_.closed; break;
            case CS104_CON_EVENT_ACTIVATED: slot->active = true; slot->due = Clock::now() + 500ms; ++report_.activated; break;
            case CS104_CON_EVENT_DEACTIVATED: slot->active = false; ++report_.deactivated; break;
            case CS104_CON_EVENT_CONNECTION_OPENED: break;
        }
    }

    void periodic(Clock::time_point now) {
        const auto is_due = [now](const Slot& slot) { return slot.active && now >= slot.due; };
        if (std::ranges::none_of(slots_, is_due) || !encode(iec104::MonitoringCause::periodic, now)) { return; }
        unsigned sent = 0, skipped = 0;
        for (auto& slot : slots_) {
            if (!is_due(slot)) { continue; }
            slot.due = now + config_.period;
            // A full APCI window never queues another periodic batch.
            if (IMasterConnection_sendASDUEx(slot.peer, batch_.measurements(), true) &&
                (!batch_.status() || IMasterConnection_sendASDUEx(slot.peer, batch_.status(), true))) {
                ++sent;
            } else {
                ++skipped;
            }
        }
        const std::scoped_lock lock(report_mutex_);
        report_.periodic_batches += sent;
        report_.skipped_batches += skipped;
    }

    struct PendingReplay {
        IMasterConnection peer;
        std::uint64_t sequence;
        std::optional<unsigned> first_ack;
        unsigned latest_ack{};
        bool acknowledged{};
        bool ack_seen_on_previous_tick{};
    };

    static constexpr unsigned apci_mask = (1U << 15) - 1U;

    // The pinned threadless library's bypass result only reports an attempt.
    // Observe N(S)/N(R) for this one replay. Let the next tick report a closed
    // connection if the stack rejected the incoming message or a socket write.
    void observe_replay_frame(IMasterConnection peer, const std::uint8_t* frame, int bytes, bool sent) noexcept {
        if (!replay_ || replay_->peer != peer || bytes < 6 || frame[0] != 0x68 || frame[1] != bytes - 2) { return; }
        const bool i_frame = bytes >= 12 && (frame[2] & 1U) == 0;
        const auto sequence_at = [frame](int start) {
            return (static_cast<unsigned>(frame[start + 1]) << 7) | (static_cast<unsigned>(frame[start]) >> 1);
        };
        auto& replay = *replay_;
        if (sent) {
            if (!i_frame) { return; }
            const auto next = (sequence_at(2) + 1U) & apci_mask;
            if (!replay.first_ack && frame[6] == M_ME_TF_1) { replay.first_ack = next; }
            if (replay.first_ack) { replay.latest_ack = next; }
            return;
        }
        const bool s_frame = bytes == 6 && frame[2] == 1 && frame[3] == 0;
        if (!replay.first_ack || (!s_frame && !i_frame) || (frame[4] & 1U) != 0) { return; }
        const auto delta = (sequence_at(4) - *replay.first_ack) & apci_mask;
        const auto window = (replay.latest_ack - *replay.first_ack) & apci_mask;
        if (window < apci_window && delta <= window) { replay.acknowledged = true; }
    }

    void run_archive(Clock::time_point now) {
        using namespace std::chrono_literals;
        auto& archive = *config_.archive;
        if (archive.capture_due(now)) {
            const auto sample = latest_.load();
            if (fresh(sample.get(), now)) { archive.capture(snapshot_at(now), now); }
        }
        if (replay_) {
            if (std::exchange(replay_->ack_seen_on_previous_tick, replay_->acknowledged)) {
                last_replayed_ = replay_->sequence;
                archive.accepted(last_replayed_);
                replay_.reset();
            }
            return;
        }
        if (now < replay_due_) { return; }
        const auto slot = std::ranges::find_if(slots_, [](const Slot& item) { return item.active && item.replay_allowed; });
        if (slot == slots_.end()) { return; }
        replay_due_ = now + 250ms;
        const auto record = archive.head();
        if (!record || record->sequence <= last_replayed_) { return; }
        const auto cutoff = archive.cutoff();
        if (!cutoff || record->utc_milliseconds < *cutoff) { return; }
        const auto asdu = history_asdu_.encode(*record, archive.station());
        if (!asdu) { return; }
        replay_.emplace(PendingReplay{slot->peer, record->sequence, {}});
        if (!IMasterConnection_sendASDUEx(slot->peer, asdu, true) || !replay_ || !replay_->first_ack) { replay_.reset(); }
    }

    in_addr archive_peer_{};
    Clock::time_point replay_due_{};
    std::uint64_t last_replayed_{};
    std::optional<PendingReplay> replay_;
    iec104::EvnArchiveAsdu history_asdu_;

    const Config config_;
    std::array<Slot, max_slots> slots_{};
    std::atomic<std::shared_ptr<const Capture>> latest_;
    in_addr writer_{};
    std::uint64_t session_{};
    sCS101_StaticASDU command_storage_{};
    std::optional<PendingCommand> pending_;
    iec104::EvnMonitoringAsdus batch_;
    mutable std::mutex report_mutex_;
    Report report_;
    std::unique_ptr<sCS104_Slave, decltype(&CS104_Slave_destroy)> slave_{CS104_Slave_create(2, 4), CS104_Slave_destroy};
    std::jthread worker_;
};

}  // namespace sbk::edge::iec104
