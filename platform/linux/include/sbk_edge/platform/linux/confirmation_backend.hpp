#pragma once
#include <sbk_edge/update/backend.hpp>
#include <memory>

namespace sbk::edge::platform::linux {
// Serial, exclusive endpoint inherited from the privileged launcher. Duplicates
// the descriptor CLOEXEC; caller closes its original. Destruction/fencing shuts
// down the endpoint, including aliases. Peer must be the live Root creator; the
// client's boot/time/mount/PID context is pinned. The Root owner must verify the
// caller's birth and shared namespaces (unprivileged clients cannot inspect Root
// /proc namespace links). No named socket or reconnect fallback.
// The Root owner must independently prove admission, health and readback at the
// effect boundary. The channel authenticates that owner, not its implementation.
// A fully sent confirm may outlive its reply budget. Keep at most one pending
// frame, forbid another confirm until a fresh inspect, and discard authenticated
// late responses before a new read-only request. ACK never supplies a receipt.
class ConfirmationChannelBackend final : public update::UpdateBackend {
public:
    ConfirmationChannelBackend(int channel, const update::UpdateWindow&);
    ~ConfirmationChannelBackend();
    ConfirmationChannelBackend(const ConfirmationChannelBackend&) = delete;
    ConfirmationChannelBackend& operator=(const ConfirmationChannelBackend&) = delete;
    [[nodiscard]] update::BackendObservation inspect(const update::UpdateWindow&) override;
    [[nodiscard]] update::BackendAction confirm(const update::TrialBinding&, const update::Identity&, const update::UpdateWindow&) override;
    [[nodiscard]] update::BackendAction request_rollback(const update::TrialBinding&, const update::Identity&, const update::UpdateWindow&) override;
    [[nodiscard]] const update::Identity& boot() const noexcept;
    [[nodiscard]] bool available() const noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
