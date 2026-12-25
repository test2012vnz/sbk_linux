#include "support/durable_test_support.hpp"
#include "support/vpn_pki_test_support.hpp"

#include <sbk_edge/manager/credential_owner.hpp>
#include <sbk_edge/net_agent/ipsec_credential_coordinator.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

namespace sbk::edge::net_agent {
namespace {

using namespace std::chrono_literals;
namespace mc = ipc::manager_config;
using platform::linux::open_durable_files;
using vpn_test::kIdentity;
using vpn_test::kVerifyTime;
using vpn_test::PkiFixture;

class StaticIssuerProvider final : public manager::IssuerPolicyProvider {
public:
    explicit StaticIssuerProvider(manager::IssuerPolicySnapshot snap) : snap_(std::move(snap)) {}
    std::optional<manager::IssuerPolicySnapshot> current_policy() const override { return snap_; }
private:
    manager::IssuerPolicySnapshot snap_;
};

class MutableUtcProvider final : public manager::UtcTimeProvider {
public:
    explicit MutableUtcProvider(std::optional<std::chrono::sys_seconds> t) : utc_(t) {}
    void set(std::optional<std::chrono::sys_seconds> t) { utc_ = t; }
    std::optional<std::chrono::sys_seconds> trusted_utc() const override { return utc_; }
private:
    std::optional<std::chrono::sys_seconds> utc_;
};

// In-memory lease wrapping a CredentialBundleMaterial pin (zeroized on destruction).
class PinBundleLease final : public mc::CredentialBundleLease {
public:
    PinBundleLease(std::span<const std::byte> bytes, std::shared_ptr<const void> pin,
                   mc::CredentialBundleDescriptor desc)
        : bytes_(bytes), pin_(std::move(pin)), desc_(desc) {}
    std::span<const std::byte> bytes() const noexcept override { return bytes_; }
    mc::CredentialBundleResult parse() const noexcept override {
        return mc::parse_credential_bundle(bytes_, desc_);
    }
private:
    std::span<const std::byte> bytes_;
    std::shared_ptr<const void> pin_;
    mc::CredentialBundleDescriptor desc_;
};

class DirectOwnerFetcher final : public CredentialBundleFetcher {
public:
    explicit DirectOwnerFetcher(std::shared_ptr<mc::CredentialBundleSource> src) : src_(std::move(src)) {}
    std::optional<mc::CredentialBundleDelivery> fetch(
        const mc::CredentialBundleRequest& req, const OperationWindow&) override {
        mc::RequestContext ctx{};
        auto mat = src_->read(ctx, req);
        if (!mat) {
            return std::nullopt;
        }
        const auto desc = mc::describe_credential_bundle(mat->bytes);
        if (!desc) {
            return std::nullopt;
        }
        mc::CredentialBundleDelivery del{};
        del.delivery_id = {1, 2, 3, 4};
        del.generation = mat->generation;
        del.credential_ref = mat->credential_ref;
        del.trust_ref = mat->trust_ref;
        del.descriptor = *desc;
        del.bundle = std::make_unique<PinBundleLease>(mat->bytes, std::move(mat->pin), *desc);
        return del;
    }
    bool ack(const mc::CredentialBundleAckRequest&, const OperationWindow&) override {
        ++ack_count;
        return true;
    }
    int ack_count{};
private:
    std::shared_ptr<mc::CredentialBundleSource> src_;
};

class FakeIpsecAndVici final : public IpsecBackend, public CredentialViciLoader {
public:
    std::uint64_t epoch{10};
    std::uint64_t obs_gen{1};
    bool guard_closed{false};
    bool connection_present{false};
    bool fail_verify_child{false};
    bool drop_epoch_on_load{false};
    bool fail_reconcile{false};
    bool return_stale_binding{false};
    std::optional<mc::DeliveryKey> loaded_key;
    std::array<unsigned char, 32> loaded_binding{};
    std::array<unsigned char, 32> stale_binding{};
    int loaded_entries_count{};
    int cancel_calls{};
    int guard_close_calls{};

    bool close_guard(const NetworkV2Plan&, const OperationWindow&) override {
        ++guard_close_calls;
        guard_closed = true;
        return true;
    }
    std::optional<IpsecObservation> observe(const NetworkV2Plan&, const OperationWindow&) override {
        IpsecObservation obs{};
        obs.stamp = current_stamp();
        obs.guard_closed = guard_closed;
        obs.ownership_verified = true;
        obs.connection_present = connection_present;
        obs.loaded = loaded_key;
        obs.policy_and_routes_verified = true;
        obs.peer_and_selectors_verified = !fail_verify_child;
        obs.loaded_credential_binding = return_stale_binding ? stale_binding : loaded_binding;
        if (connection_present && !fail_verify_child) {
            obs.child = IpsecChild{11, 22, IpsecPath{5, 0x1001, 0x2002}};
            obs.kernel_path = obs.child->path;
        }
        return obs;
    }
    IpsecCommandResult reconcile(const IpsecObservation&, const OperationWindow&) override {
        if (fail_reconcile) {
            return IpsecCommandResult::indeterminate;
        }
        connection_present = false;
        loaded_key.reset();
        return IpsecCommandResult::acknowledged;
    }
    IpsecCommandResult configure(const NetworkV2Plan& plan, std::uint64_t se, const OperationWindow&) override {
        if (se != epoch) {
            return IpsecCommandResult::rejected;
        }
        connection_present = plan.policy.ipsec && plan.policy.ipsec->enabled;
        loaded_key = plan.key;
        ++obs_gen;
        return IpsecCommandResult::acknowledged;
    }
    IpsecCommandResult initiate(std::uint64_t se, const OperationWindow&) override {
        return se == epoch ? IpsecCommandResult::acknowledged : IpsecCommandResult::rejected;
    }
    void cancel_wait() noexcept override { ++cancel_calls; }
    IpsecObservationStamp current_stamp() const noexcept override {
        return IpsecObservationStamp{epoch, obs_gen, return_stale_binding ? stale_binding : loaded_binding};
    }

    IpsecCommandResult load_bundle(
        std::uint64_t se, const mc::CredentialBundleView& bundle,
        const std::array<unsigned char, 32>& binding_digest, const OperationWindow&) override {
        if (se != epoch) {
            return IpsecCommandResult::rejected;
        }
        loaded_entries_count = static_cast<int>(bundle.count);
        if (drop_epoch_on_load) {
            ++epoch;
            return IpsecCommandResult::indeterminate;
        }
        loaded_binding = binding_digest;
        return IpsecCommandResult::acknowledged;
    }
    IpsecCommandResult purge_keys(std::uint64_t se, const OperationWindow&) override {
        return se == epoch ? IpsecCommandResult::acknowledged : IpsecCommandResult::rejected;
    }
};

NetworkV2Plan make_enabled_plan(const std::array<unsigned char, 32>& binding) {
    NetworkV2Plan plan{};
    plan.key.version.revision = 1;
    plan.policy.ipsec.emplace();
    plan.policy.ipsec->enabled = true;
    plan.credential_binding_digest = binding;
    return plan;
}

TEST(IpsecCredentialLifecycleTest, RotateVerifyCommitRollbackRevokeAndRestartReconcile) {
    const auto pki = PkiFixture::create();
    file_test::TempRoot root;
    auto opened = vpn::CredentialStore::open(open_durable_files(root.path).files);
    ASSERT_EQ(opened.status, vpn::CredentialStoreStatus::ok);
    ASSERT_TRUE(opened.store->initialize(0).ok());

    auto issuer = std::make_shared<StaticIssuerProvider>(
        manager::IssuerPolicySnapshot{"site-issuer", 1, {pki.issuer_der}});
    auto clock = std::make_shared<MutableUtcProvider>(kVerifyTime);
    auto owner = manager::CredentialOwner::create(manager::CredentialOwnerOptions{
        std::move(opened.store), issuer, clock, true, {}});
    ASSERT_TRUE(owner->migrate_to_v2(1).ok());

    const std::array<std::string_view, 1> cas{pki.remote_ca_der};
    const std::array<std::string_view, 1> crls{pki.remote_crl_der};

    // 1. Stage gen 1 -> trial -> coordinator verifies -> Manager commits active.
    ASSERT_TRUE(owner->stage_candidate(2, "gw-main", "hub-ca", kIdentity,
        vpn::CredentialMaterialView{pki.leaf1_der, pki.leaf1_key_der, {}},
        vpn::RemoteTrustMaterialView{cas, crls, true}).ok());
    ASSERT_TRUE(owner->begin_trial(3, "op-1", 10).ok());

    FakeIpsecAndVici backend;
    DirectOwnerFetcher fetcher(owner->bundle_source());
    IpsecCredentialCoordinator coord(backend, fetcher, backend);
    const OperationWindow win{{}, Clock::now() + 5s, nullptr, {}};

    const auto binding1 = owner->current_binding_digest();
    const auto res1 = coord.run_trial(
        make_enabled_plan(binding1), mc::CredentialBundleRequest{3, "gw-main", "hub-ca"}, win);
    ASSERT_TRUE(res1.ok());
    EXPECT_TRUE(res1.delivery_acked);
    EXPECT_EQ(backend.loaded_entries_count, 4);
    EXPECT_EQ(res1.verified_stamp.credential_binding_digest, binding1);
    ASSERT_TRUE(owner->commit_trial(4, "op-1").ok());

    // 2. Credential-only rotation (same network.json DeliveryKey!) rejects stale binding observation.
    ASSERT_TRUE(owner->stage_candidate(5, "gw-main", "hub-ca", kIdentity,
        vpn::CredentialMaterialView{pki.leaf2_der, pki.leaf2_key_der, {}},
        vpn::RemoteTrustMaterialView{cas, crls, true}).ok());
    ASSERT_TRUE(owner->begin_trial(6, "op-2", 10).ok());
    const auto binding2 = owner->current_binding_digest();
    ASSERT_NE(binding1, binding2);

    backend.return_stale_binding = true;
    backend.stale_binding = binding1;
    const auto stale_res = coord.run_trial(
        make_enabled_plan(binding2), mc::CredentialBundleRequest{6, "gw-main", "hub-ca"}, win);
    EXPECT_EQ(stale_res.status, CredentialTrialStatus::verify_failed);
    EXPECT_TRUE(stale_res.guard_contained);
    backend.return_stale_binding = false;

    // 3. Daemon epoch change mid-trial contains guard -> abort trial -> rollback to active gen1.
    backend.drop_epoch_on_load = true;
    const auto epoch_res = coord.run_trial(
        make_enabled_plan(binding2), mc::CredentialBundleRequest{6, "gw-main", "hub-ca"}, win);
    EXPECT_EQ(epoch_res.status, CredentialTrialStatus::epoch_changed);
    EXPECT_TRUE(epoch_res.guard_contained);
    backend.drop_epoch_on_load = false;

    // Complete rotation gen 2 cleanly so gen 1 is previous, then verify active revoke & daemon restart request.
    const auto ok2 = coord.run_trial(
        make_enabled_plan(binding2), mc::CredentialBundleRequest{6, "gw-main", "hub-ca"}, win);
    ASSERT_TRUE(ok2.ok());
    ASSERT_TRUE(owner->commit_trial(7, "op-2").ok());

    // Revoke active gen2: tombstone committed first, coordinator cleans under guard.
    ASSERT_TRUE(owner->revoke_generation(8, 6).ok());
    EXPECT_EQ(coord.handle_revocation(make_enabled_plan(binding2), win),
              CredentialRevokeStatus::cleaned_under_guard);

    // If VICI reconcile cannot prove clean inventory, coordinator demands daemon restart under guard.
    backend.fail_reconcile = true;
    EXPECT_EQ(coord.reconcile_after_restart(make_enabled_plan(binding1), win),
              CredentialRevokeStatus::need_daemon_restart);
    EXPECT_TRUE(backend.guard_closed);
}

}  // namespace
}  // namespace sbk::edge::net_agent
