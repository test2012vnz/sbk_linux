#pragma once

#include <sbk_edge/manager/polling_owner.hpp>
#include <sbk_edge/config/site_config_loader.hpp>
#include <sbk_edge/platform/file_input.hpp>
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
#include <sbk_edge/manager/journal_reset_participant.hpp>
#endif
#include <nlohmann/json.hpp>
#include <atomic>
#include <algorithm>
#include <unistd.h>

namespace sbk::edge::manager::development {
// Trusted local development composition. It does not expose a remote reset API.
class MaintenancePermit final : public AdmissionLease {
public:
    std::atomic<std::shared_ptr<const OwnerId>> operation;
    bool valid() const noexcept override { return operation.load() != nullptr; }
};
class MaintenanceLease final : public AdmissionLease {
public:
    MaintenanceLease(std::shared_ptr<MaintenancePermit> permit, std::shared_ptr<const OwnerId> operation)
        : permit_(std::move(permit)), operation_(std::move(operation)) {}
    bool valid() const noexcept override { return permit_->operation.load() == operation_; }
private:
    std::shared_ptr<MaintenancePermit> permit_;
    std::shared_ptr<const OwnerId> operation_;
};
class MaintenanceSafety final : public ResetParticipant {
public:
    MaintenanceSafety(std::shared_ptr<MaintenancePermit> permit, OwnerId session) : permit_(std::move(permit)), session_(session) {}
    OwnerId session_epoch() const noexcept override { return session_; }
    std::optional<ResetStepReceipt> step(const ResetStepRequest& request) const override {
        const auto operation = permit_->operation.load();
        if (!operation || *operation != request.operation || request.session != session_ || sequence_ == UINT64_MAX) { return {}; }
        ResetStepReceipt receipt;
        static_cast<ResetStepRequest&>(receipt) = request;
        receipt.sequence = ++sequence_;
        return receipt;
    }
    void finish_attempt(ResetDisposition) const noexcept override {}
private:
    std::shared_ptr<MaintenancePermit> permit_;
    OwnerId session_;
    mutable std::uint64_t sequence_{};
};
class GatewayResetEnvironment final : public ResetEnvironment {
public:
    GatewayResetEnvironment(std::shared_ptr<PollingConfigOwner> polling, std::shared_ptr<const config::ValidatedSiteBundle> defaults,
        std::filesystem::path proof
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        , std::shared_ptr<JournalResetParticipant> journal = {}
#endif
        ) : proof_(std::move(proof)), permit_(std::make_shared<MaintenancePermit>()) {
        auto catalog = std::make_shared<ResetCatalog>();
        catalog->defaults = std::move(defaults);
        catalog->bindings = {"local"};
        catalog->participants = {{"config_store", {}}, {"polling_store", polling},
            {"runtime_safety", std::make_shared<MaintenanceSafety>(permit_, polling->session_epoch())}};
        catalog->namespaces = {{"factory.identity", "provisioner", ResetDataClass::factory_preserve},
            {"site.config", "config_store", ResetDataClass::site_reset}, {"site.polling", "polling_store", ResetDataClass::site_reset},
            {"site.runtime", "runtime_safety", ResetDataClass::site_reset}};
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        if (journal) {
            journal_ = std::move(journal);
            catalog->participants.push_back({std::string(journal_reset_id), journal_});
            catalog->namespaces.push_back({"site.observability", std::string(journal_reset_id), ResetDataClass::site_reset});
        }
#endif
        catalog_ = std::move(catalog);
        (void)refresh();
    }
    bool refresh() {
        const auto denied = [&] { permit_->operation.store(nullptr); proof_operation_.reset(); aborted_ = false; return false; };
        try {
            const auto proof = platform::read_regular_file(proof_, 4096);
            const auto boot = platform::read_regular_file("/proc/sys/kernel/random/boot_id", 128);
            if (!proof.successful() || !boot.successful()) { return denied(); }
            const auto marker = nlohmann::json::parse(proof.bytes);
            auto boot_id = boot.bytes;
            if (!boot_id.empty() && boot_id.back() == '\n') { boot_id.pop_back(); }
            if (marker.at("schema_version") != 1 || marker.at("supervisor_pid") != ::getppid() || marker.at("boot_id") != boot_id ||
                (marker.at("phase") != "quiesced" && marker.at("phase") != "completed" && marker.at("phase") != "aborted")) { return denied(); }
            const auto services = marker.at("services").get<std::vector<std::string>>();
            if (std::find(services.begin(), services.end(), "runtime") == services.end() ||
                std::find(services.begin(), services.end(), "connector") == services.end()) { return denied(); }
            const auto token = marker.at("token").get<std::string>();
            const auto operation = parse_owner_id(token);
            if (!operation) { return denied(); }
            token_ = token;
            proof_operation_ = operation;
            aborted_ = marker.at("phase") == "aborted";
            const auto previous = permit_->operation.load();
            if (aborted_) { permit_->operation.store(nullptr); }
            else if (!previous || *previous != *operation) { permit_->operation.store(std::make_shared<const OwnerId>(*operation)); }
            return true;
        } catch (...) { return denied(); }
    }
    std::string token() const { return token_; }
    bool reset_permitted() const noexcept { return permit_->valid(); }
    bool completed_for(const FactoryResetStatus& status) const noexcept {
        const auto operation = permit_->operation.load();
        return operation && status.phase == ResetRunPhase::completed && status.operation == *operation;
    }
    bool aborted_for(const FactoryResetStatus& status) const noexcept {
        return aborted_ && proof_operation_ && (status.phase == ResetRunPhase::idle ||
            (status.phase == ResetRunPhase::completed && status.operation != *proof_operation_));
    }
    std::optional<ResetAdmission> admit(const ResetAdmissionRequest& request) const override {
        const auto operation = permit_->operation.load();
        if (!operation || *operation != request.operation) { return {}; }
        auto lease = std::make_shared<MaintenanceLease>(permit_, operation);
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
        if (journal_ && !journal_->bind_admission(request, lease)) { return {}; }
#endif
        return ResetAdmission{std::move(lease), catalog_, true};
    }
private:
    std::filesystem::path proof_;
    std::shared_ptr<MaintenancePermit> permit_;
    std::shared_ptr<const ResetCatalog> catalog_;
#ifdef SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY
    std::shared_ptr<JournalResetParticipant> journal_;
#endif
    std::string token_; // Main composition thread only.
    std::optional<OwnerId> proof_operation_; // Main composition thread only.
    bool aborted_{};
};
}  // namespace sbk::edge::manager::development
