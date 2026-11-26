#pragma once
#include "manager/owner_fixture.hpp"
#include <openssl/rand.h>

namespace reset_test {
using namespace owner_test;
inline OwnerId random_session() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) { throw std::runtime_error("lab reset entropy failed"); }
    OwnerId out{}; constexpr char digits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) { out[2*i] = digits[bytes[i] >> 4]; out[2*i+1] = digits[bytes[i] & 15]; }
    if (!valid_owner_id(out)) { throw std::runtime_error("invalid lab session"); } return out;
}
class LivePermit final : public AdmissionLease {
public:
    std::atomic<bool> live{true};
    bool valid() const noexcept override { return live.load(); }
};
// Deliberately lab-only; the purge is a sentinel file, not a real service/database.
class LabResetPeer final : public ResetParticipant {
public:
    explicit LabResetPeer(std::filesystem::path sentinel = {}, bool random = false)
        : sentinel_(std::move(sentinel)), session_(std::make_shared<const OwnerId>(random ? random_session() : id(90))) {}
    OwnerId session_epoch() const noexcept override { return *session_.load(); }
    void replace_session(OwnerId next) { session_.store(std::make_shared<const OwnerId>(next)); }
    std::optional<ResetStepReceipt> step(const ResetStepRequest& request) const override {
        if (observe) { observe(request); }
        if ((request.step == ResetStep::quiesce && stall_quiesce.load()) || (request.step != ResetStep::quiesce && stall_purge.load())) { return {}; }
        if (request.step == ResetStep::verify && stall_verify.load()) { return {}; }
        ResetStepReceipt receipt; static_cast<ResetStepRequest&>(receipt) = request;
        receipt.sequence = sequence.fetch_add(1) + 1;
        if (request.step == ResetStep::quiesce) { quiesced.store(true); }
        if (request.step == ResetStep::purge) {
            ++purges;
            if (!sentinel_.empty()) {
                std::error_code ec; std::filesystem::remove(sentinel_, ec);
                if (ec) { receipt.outcome = ResetStepOutcome::failed; }
            }
        }
        if (request.step == ResetStep::verify && (fail_verify.load() || (!sentinel_.empty() && std::filesystem::exists(sentinel_)))) {
            receipt.outcome = ResetStepOutcome::failed;
        }
        if (bad_receipt.load()) { receipt.operation = id(999); }
        if (fail.load()) { receipt.outcome = ResetStepOutcome::failed; }
        return receipt;
    }
    void finish_attempt(ResetDisposition value) const noexcept override {
        disposition.store(value);
        if (value != ResetDisposition::pending) { ++terminal_notifications; }
        if (value == ResetDisposition::aborted_before_intent) { quiesced.store(false); }
    }
    std::atomic<bool> stall_quiesce{}, stall_purge{}, stall_verify{}, fail_verify{}, bad_receipt{}, fail{};
    mutable std::atomic<bool> quiesced{};
    mutable std::atomic<unsigned> purges{};
    mutable std::atomic<unsigned> terminal_notifications{};
    mutable std::atomic<std::uint64_t> sequence{};
    mutable std::atomic<ResetDisposition> disposition{ResetDisposition::aborted_before_intent};
    std::function<void(const ResetStepRequest&)> observe;
private:
    std::filesystem::path sentinel_;
    std::atomic<std::shared_ptr<const OwnerId>> session_;
};
class LabResetEnvironment final : public ResetEnvironment {
public:
    LabResetEnvironment(Harness& h, std::filesystem::path sentinel = {}, bool random = false) {
        safety = std::make_shared<LabResetPeer>(std::filesystem::path{}, random);
        site_state = std::make_shared<LabResetPeer>(std::move(sentinel), random);
        auto site = h.site; site["site_id"] = nullptr;
        const auto a = site.dump(), b = h.network.dump();
        const std::array docs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
        auto defaults = config::SiteConfigLoader{}.load(docs, h.hardware);
        if (!defaults.valid()) { throw std::runtime_error("lab defaults failed"); }
        catalog = std::make_shared<ResetCatalog>(); catalog->defaults = std::move(defaults.bundle);
        catalog->bindings = {"local"}; catalog->participants = {{"config_store", {}}, {"runtime_safety", safety}, {"site_state", site_state}};
        catalog->namespaces = {{"factory.identity", "provisioner", ResetDataClass::factory_preserve},
            {"site.config", "config_store", ResetDataClass::site_reset}, {"site.runtime", "runtime_safety", ResetDataClass::site_reset},
            {"site.state", "site_state", ResetDataClass::site_reset}};
    }
    std::optional<ResetAdmission> admit(const ResetAdmissionRequest& request) const override {
        if (observe) { observe(request); }
        if (!allow.load()) { return {}; }
        return ResetAdmission{permit, catalog, readers.load()};
    }
    std::shared_ptr<ResetCatalog> catalog;
    std::shared_ptr<LabResetPeer> safety, site_state;
    std::shared_ptr<LivePermit> permit = std::make_shared<LivePermit>();
    std::atomic<bool> allow{true}, readers{true};
    std::function<void(const ResetAdmissionRequest&)> observe;
};
inline std::filesystem::path config_directory(const std::filesystem::path& parent) {
    const auto path = parent / "config";
    std::filesystem::create_directory(path);
    if (::chmod(path.c_str(), 0700) != 0) { throw std::runtime_error("private config directory failed"); } return path;
}
inline FactoryResetContext request(const storage::ConfigVersion& expected, unsigned operation = 400,
    Clock::time_point deadline = {}) {
    return {admin(), id(operation), id(operation + 10000), &expected, deadline};
}
inline void await_ready(Harness& h) {
    const auto deadline = Clock::now() + 6s;
    while (Clock::now() < deadline) {
        auto v = h.view();
        if (v.lease && v.lease.view().authoritative() && v.lease.view().status().reset.phase == ResetRunPhase::completed) { return; }
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("lab reset recovery did not complete");
}
}  // namespace reset_test
