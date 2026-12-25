#include "support/durable_test_support.hpp"
#include "support/vpn_pki_test_support.hpp"

#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/manager/credential_owner.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace sbk::edge::manager {
namespace {

using namespace std::chrono_literals;
namespace mc = ipc::manager_config;
using platform::linux::open_durable_files;
using vpn_test::kIdentity;
using vpn_test::kVerifyTime;
using vpn_test::PkiFixture;

class StaticIssuerProvider final : public IssuerPolicyProvider {
public:
    explicit StaticIssuerProvider(IssuerPolicySnapshot snap) : snap_(std::move(snap)) {}
    void set(std::optional<IssuerPolicySnapshot> next) {
        std::lock_guard<std::mutex> lock(mu_);
        snap_ = std::move(next);
    }
    std::optional<IssuerPolicySnapshot> current_policy() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return snap_;
    }

private:
    mutable std::mutex mu_;
    std::optional<IssuerPolicySnapshot> snap_;
};

class StaticUtcProvider final : public UtcTimeProvider {
public:
    explicit StaticUtcProvider(std::optional<std::chrono::sys_seconds> t) : utc_(t) {}
    void set(std::optional<std::chrono::sys_seconds> t) {
        std::lock_guard<std::mutex> lock(mu_);
        utc_ = t;
    }
    std::optional<std::chrono::sys_seconds> trusted_utc() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return utc_;
    }

private:
    mutable std::mutex mu_;
    std::optional<std::chrono::sys_seconds> utc_;
};

class MinimalStatusHandler final : public mc::Handler {
public:
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload&) override {
        return mc::Unavailable{mc::UnavailableReason::owner_not_ready, std::nullopt};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
};

TEST(CredentialOwnerTest, DeliversZeroizedBundleOverCurveIpcEnforcesRolesAndResetParticipant) {
    const auto pki = PkiFixture::create();
    file_test::TempRoot store_root, ipc_dir, keys_dir, external_issuer_dir;
    file_test::put(external_issuer_dir.path / "issuer-anchor.der", pki.issuer_der);

    auto opened = vpn::CredentialStore::open(open_durable_files(store_root.path).files);
    ASSERT_EQ(opened.status, vpn::CredentialStoreStatus::ok);
    ASSERT_TRUE(opened.store->initialize(0).ok());

    auto issuer = std::make_shared<StaticIssuerProvider>(
        IssuerPolicySnapshot{"site-issuer", 1, {pki.issuer_der}});
    auto clock = std::make_shared<StaticUtcProvider>(kVerifyTime);
    const OwnerId reset_epoch{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    auto owner = CredentialOwner::create(CredentialOwnerOptions{
        std::move(opened.store), issuer, clock, true, reset_epoch});
    ASSERT_NE(owner, nullptr);

    ASSERT_TRUE(owner->migrate_to_v2(1).ok());
    EXPECT_FALSE(owner->check_ota_reader_admission(2, 1));  // rollback slot v1 rejected
    EXPECT_TRUE(owner->check_ota_reader_admission(2, 2));

    const std::array<std::string_view, 1> remote_cas{pki.remote_ca_der};
    const std::array<std::string_view, 1> remote_crls{pki.remote_crl_der};
    ASSERT_TRUE(owner->stage_candidate(
        2, "gw-main", "hub-ca", kIdentity,
        vpn::CredentialMaterialView{pki.leaf1_der, pki.leaf1_key_der, {}},
        vpn::RemoteTrustMaterialView{remote_cas, remote_crls, true}).ok());
    ASSERT_TRUE(owner->begin_trial(3, "op-trial-1", 100).ok());

    // Start real ZeroMQ + CURVE Manager::Server backed by CredentialOwner::bundle_source().
    const auto old_umask = ::umask(0177);
    struct RestoreUmask { mode_t m; ~RestoreUmask() { ::umask(m); } } restore_umask{old_umask};
    ipc::create_lab_keypair(keys_dir.path, "server");
    ipc::create_lab_keypair(keys_dir.path, "net-consumer");
    ipc::create_lab_keypair(keys_dir.path, "net-only");

    mc::ServerOptions srv_opts{
        ipc_dir.path,
        keys_dir.path / "server.secret",
        {
            {keys_dir.path / "net-consumer.public", "net-consumer",
             static_cast<unsigned>(mc::Role::status_reader) | static_cast<unsigned>(mc::Role::credential_consumer)},
            {keys_dir.path / "net-only.public", "net-only",
             static_cast<unsigned>(mc::Role::status_reader) | static_cast<unsigned>(mc::Role::network_owner)},
        },
        std::make_shared<MinimalStatusHandler>(),
        {},
        "vp03-test",
    };
    srv_opts.credential_source = owner->bundle_source();
    mc::Server server(std::move(srv_opts));
    server.start();

    // 1. Peer with network_owner ONLY (without credential_consumer) must be rejected.
    {
        mc::ClientOptions opts{ipc_dir.path, keys_dir.path / "net-only.secret",
                               keys_dir.path / "net-only.public", keys_dir.path / "server.public", {}, {}};
        opts.offer_credential_delivery = true;
        mc::Client client(opts);
        auto call = client.get_credential_bundle(
            mc::CredentialBundleRequest{3, "gw-main", "hub-ca"}, std::chrono::steady_clock::now() + 2s);
        EXPECT_FALSE(call.successful());
        client.stop();
    }

    // 2. Peer with credential_consumer receives valid SBKC v1 bundle and ACKs it.
    {
        mc::ClientOptions opts{ipc_dir.path, keys_dir.path / "net-consumer.secret",
                               keys_dir.path / "net-consumer.public", keys_dir.path / "server.public", {}, {}};
        opts.offer_credential_delivery = true;
        mc::Client client(opts);
        auto call = client.get_credential_bundle(
            mc::CredentialBundleRequest{3, "gw-main", "hub-ca"}, std::chrono::steady_clock::now() + 2s);
        ASSERT_TRUE(call.successful());
        const auto parsed = call.delivery->bundle->parse();
        ASSERT_TRUE(parsed.successful());
        EXPECT_EQ(parsed.value->count, 4U);  // key + leaf + remote_ca + remote_crl
        EXPECT_EQ(parsed.value->entries[0].type, mc::CredentialEntryType::private_key);
        EXPECT_EQ(parsed.value->entries[1].type, mc::CredentialEntryType::local_leaf);
        EXPECT_EQ(parsed.value->entries[2].type, mc::CredentialEntryType::remote_ca);
        EXPECT_EQ(parsed.value->entries[3].type, mc::CredentialEntryType::remote_crl);
        const auto ack = client.acknowledge_credential_bundle(
            *call.delivery, std::chrono::steady_clock::now() + 2s);
        ASSERT_TRUE(ack.value.has_value());
        EXPECT_TRUE(std::holds_alternative<mc::CredentialBundleAckReply>(ack.value->payload));

        // 3. Untrusted UTC blocks further bundle delivery immediately.
        clock->set(std::nullopt);
        auto blocked = client.get_credential_bundle(
            mc::CredentialBundleRequest{3, "gw-main", "hub-ca"}, std::chrono::steady_clock::now() + 2s);
        EXPECT_FALSE(blocked.successful());
        clock->set(kVerifyTime);
        client.stop();
    }
    server.stop();

    // Commit trial so gen 3 becomes active, then exercise Factory Reset participant.
    ASSERT_TRUE(owner->commit_trial(4, "op-trial-1").ok());
    EXPECT_EQ(owner->status().delivery_count, 1U);

    auto participant = owner->reset_participant();
    EXPECT_EQ(participant->session_epoch(), reset_epoch);
    ResetStepRequest req{};
    req.participant = std::string(CredentialOwner::reset_participant_id);
    req.session = reset_epoch;
    req.step = ResetStep::quiesce;
    const auto r_quiesce = participant->step(req);
    ASSERT_TRUE(r_quiesce.has_value());
    EXPECT_EQ(r_quiesce->outcome, ResetStepOutcome::done);
    EXPECT_TRUE(owner->status().quiesced);

    // While quiesced, bundle source refuses reads.
    mc::RequestContext dummy_ctx{};
    EXPECT_FALSE(owner->bundle_source()->read(
        dummy_ctx, mc::CredentialBundleRequest{3, "gw-main", "hub-ca"}).has_value());

    req.step = ResetStep::purge;
    const auto r_purge = participant->step(req);
    ASSERT_TRUE(r_purge.has_value());
    EXPECT_EQ(r_purge->outcome, ResetStepOutcome::done);

    req.step = ResetStep::verify;
    const auto r_verify = participant->step(req);
    ASSERT_TRUE(r_verify.has_value());
    EXPECT_EQ(r_verify->outcome, ResetStepOutcome::done);
    participant->finish_attempt(ResetDisposition::completed);

    // Fence stays active after completed reset; external issuer fixture is untouched.
    EXPECT_TRUE(owner->status().quiesced);
    EXPECT_FALSE(owner->status().snapshot->active.has_value());
    EXPECT_EQ(file_test::get(external_issuer_dir.path / "issuer-anchor.der"), pki.issuer_der);
}

TEST(CredentialOwnerTest, ConcurrentReadsAndStatusInspectionAreRaceFree) {
    const auto pki = PkiFixture::create();
    file_test::TempRoot store_root;
    auto opened = vpn::CredentialStore::open(open_durable_files(store_root.path).files);
    ASSERT_EQ(opened.status, vpn::CredentialStoreStatus::ok);
    ASSERT_TRUE(opened.store->initialize(0).ok());

    auto issuer = std::make_shared<StaticIssuerProvider>(
        IssuerPolicySnapshot{"site-issuer", 1, {pki.issuer_der}});
    auto clock = std::make_shared<StaticUtcProvider>(kVerifyTime);
    auto owner = CredentialOwner::create(CredentialOwnerOptions{
        std::move(opened.store), issuer, clock, true, {}});
    ASSERT_TRUE(owner->migrate_to_v2(1).ok());
    const std::array<std::string_view, 1> remote_cas{pki.remote_ca_der};
    const std::array<std::string_view, 1> remote_crls{pki.remote_crl_der};
    ASSERT_TRUE(owner->stage_candidate(
        2, "gw-main", "hub-ca", kIdentity,
        vpn::CredentialMaterialView{pki.leaf1_der, pki.leaf1_key_der, {}},
        vpn::RemoteTrustMaterialView{remote_cas, remote_crls, true}).ok());
    ASSERT_TRUE(owner->begin_trial(3, "op-tsan", 1).ok());
    ASSERT_TRUE(owner->commit_trial(4, "op-tsan").ok());

    auto source = owner->bundle_source();
    std::atomic<bool> stop{false};
    std::atomic<int> bundle_ok{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) {
        workers.emplace_back([&, i] {
            mc::RequestContext ctx{};
            for (int iter = 0; iter < 12 && !stop.load(); ++iter) {
                if ((i % 2) == 0) {
                    auto mat = source->read(ctx, mc::CredentialBundleRequest{3, "gw-main", "hub-ca"});
                    if (mat.has_value()) {
                        ++bundle_ok;
                    }
                } else {
                    const auto st = owner->status();
                    (void)st.delivery_count;
                    (void)owner->current_binding_digest();
                }
            }
        });
    }
    for (auto& t : workers) {
        t.join();
    }
    EXPECT_GT(bundle_ok.load(), 0);
}

}  // namespace
}  // namespace sbk::edge::manager
