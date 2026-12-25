#include "support/durable_test_support.hpp"
#include "support/vpn_pki_test_support.hpp"

#include <sbk_edge/vpn/credential_store.hpp>

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <sys/stat.h>

namespace sbk::edge::vpn {
namespace {

using Status = CredentialStoreStatus;
using Error = CredentialValidationError;
using platform::linux::open_durable_files;
using vpn_test::kIdentity;
using vpn_test::kVerifyTime;
using vpn_test::PkiFixture;

TEST(CredentialStoreV2Test, MigrateV1LifecycleRotateRollbackRevokeAndPurge) {
    const auto pki = PkiFixture::create();
    file_test::TempRoot root;
    const std::array<std::string_view, 1> anchors{pki.issuer_der};
    const std::array<std::string_view, 1> remote_cas{pki.remote_ca_der};
    const std::array<std::string_view, 1> remote_crls{pki.remote_crl_der};
    const CredentialValidationPolicy policy{anchors, kIdentity, kVerifyTime};

    // 1. Initialize in format v1, confirm v2 APIs require explicit migration.
    auto opened = CredentialStore::open(open_durable_files(root.path).files);
    ASSERT_EQ(opened.status, Status::ok);
    auto& store = *opened.store;
    ASSERT_TRUE(store.initialize(0).ok());
    ASSERT_EQ(store.inspect()->format_version, 1U);
    EXPECT_TRUE(store.supports_reader_format(1));

    const CredentialMaterialView mat1{pki.leaf1_der, pki.leaf1_key_der, {}};
    const RemoteTrustMaterialView trust_ok{remote_cas, remote_crls, true};
    EXPECT_EQ(store.stage_v2(1, "gw-main", "hub-ca", "site-issuer", 1, mat1, trust_ok, policy).status,
              Status::migration_required);

    // 2. Explicit CAS migration v1 -> v2; old reader v1 is now rejected by OTA admission check.
    ASSERT_TRUE(store.migrate_to_v2(1).ok());
    ASSERT_EQ(store.inspect()->format_version, 2U);
    ASSERT_EQ(store.inspect()->revision, 2U);
    EXPECT_FALSE(store.supports_reader_format(1));
    EXPECT_TRUE(store.supports_reader_format(2));

    // 3. Stage gen 1 -> trial -> commit active.
    ASSERT_TRUE(store.stage_v2(2, "gw-main", "hub-ca", "site-issuer", 1, mat1, trust_ok, policy).ok());
    const auto gen1 = store.inspect()->staged_v2->generation;
    const auto digest1 = store.inspect()->staged_v2->binding_digest;
    ASSERT_TRUE(store.begin_trial(3, "op-init-1", 10, "site-issuer", 1, policy, true).ok());
    EXPECT_EQ(store.inspect()->binding_digest, digest1);
    ASSERT_TRUE(store.commit_trial(4, "op-init-1").ok());
    ASSERT_TRUE(store.inspect()->active.has_value());
    EXPECT_EQ(store.inspect()->active->generation, gen1);
    EXPECT_FALSE(store.inspect()->previous.has_value());
    EXPECT_FALSE(store.inspect()->trial.has_value());

    // 4. Rotate to gen 2: stage -> begin_trial -> commit -> gen1 moves to previous, digest changes.
    const CredentialMaterialView mat2{pki.leaf2_der, pki.leaf2_key_der, {}};
    ASSERT_TRUE(store.stage_v2(5, "gw-main", "hub-ca", "site-issuer", 1, mat2, trust_ok, policy).ok());
    const auto gen2 = store.inspect()->staged_v2->generation;
    const auto digest2 = store.inspect()->staged_v2->binding_digest;
    EXPECT_NE(digest1, digest2);
    ASSERT_TRUE(store.begin_trial(6, "op-rot-2", 10, "site-issuer", 1, policy, true).ok());
    ASSERT_TRUE(store.commit_trial(7, "op-rot-2").ok());
    ASSERT_TRUE(store.inspect()->active.has_value());
    ASSERT_TRUE(store.inspect()->previous.has_value());
    EXPECT_EQ(store.inspect()->active->generation, gen2);
    EXPECT_EQ(store.inspect()->previous->generation, gen1);

    // 5. Reopen simulates reboot: active, previous and manifest digests stay intact and redacted.
    opened.store.reset();
    const auto manifest_text = file_test::get(root.path / "manifest.json");
    EXPECT_EQ(manifest_text.find(pki.leaf1_key_der), std::string::npos);
    EXPECT_EQ(manifest_text.find(pki.leaf2_key_der), std::string::npos);

    auto reopened = CredentialStore::open(open_durable_files(root.path).files);
    ASSERT_EQ(reopened.status, Status::ok);
    auto& store2 = *reopened.store;
    ASSERT_TRUE(store2.inspect()->active.has_value());
    ASSERT_TRUE(store2.inspect()->previous.has_value());
    EXPECT_EQ(store2.inspect()->active->generation, gen2);
    EXPECT_EQ(store2.inspect()->previous->generation, gen1);

    // 6. Revoke previous (gen1) -> rollback_to_previous must fail and re-staging revoked leaf1 must fail.
    ASSERT_TRUE(store2.revoke_generation(8, gen1).ok());
    EXPECT_FALSE(store2.inspect()->previous.has_value());
    EXPECT_EQ(store2.inspect()->revocations.size(), 1U);
    EXPECT_EQ(store2.rollback_to_previous(9, policy, true).status, Status::no_previous);
    EXPECT_EQ(store2.stage_v2(9, "gw-main", "hub-ca", "site-issuer", 1, mat1, trust_ok, policy).status,
              Status::revoked_generation);

    // 7. Purge all site credentials (factory reset) wipes active/previous/staged and directories.
    ASSERT_TRUE(store2.purge_all_site_credentials(9).ok());
    EXPECT_FALSE(store2.inspect()->active.has_value());
    EXPECT_FALSE(store2.inspect()->previous.has_value());
    EXPECT_FALSE(store2.inspect()->staged_v2.has_value());
    EXPECT_FALSE(std::filesystem::exists(root.path / ("g-" + std::to_string(gen2))));
}

TEST(CredentialStoreV2Test, RejectsMissingOrExpiredCrlAndRevalidatesOnTrialAndRollback) {
    const auto pki = PkiFixture::create();
    file_test::TempRoot root;
    const std::array<std::string_view, 1> anchors{pki.issuer_der};
    const std::array<std::string_view, 1> remote_cas{pki.remote_ca_der};
    const std::array<std::string_view, 1> good_crls{pki.remote_crl_der};
    const std::array<std::string_view, 1> expired_crls{pki.expired_crl_der};
    const CredentialValidationPolicy policy_ok{anchors, kIdentity, kVerifyTime};
    const CredentialValidationPolicy policy_no_time{anchors, kIdentity, std::nullopt};
    const CredentialValidationPolicy policy_expired_time{anchors, kIdentity, kVerifyTime + std::chrono::hours{48}};

    auto opened = CredentialStore::open(open_durable_files(root.path).files);
    ASSERT_EQ(opened.status, Status::ok);
    auto& store = *opened.store;
    ASSERT_TRUE(store.initialize(0).ok());
    ASSERT_TRUE(store.migrate_to_v2(1).ok());

    const CredentialMaterialView mat1{pki.leaf1_der, pki.leaf1_key_der, {}};
    // Missing CRL rejected under strict mode; expired CRL rejected; untrusted time rejected.
    EXPECT_EQ(store.stage_v2(2, "gw-main", "hub-ca", "site-issuer", 1, mat1,
                             RemoteTrustMaterialView{remote_cas, {}, true}, policy_ok).status,
              Status::rejected_material);
    EXPECT_EQ(store.stage_v2(2, "gw-main", "hub-ca", "site-issuer", 1, mat1,
                             RemoteTrustMaterialView{remote_cas, expired_crls, true}, policy_ok).status,
              Status::rejected_material);
    EXPECT_EQ(store.stage_v2(2, "gw-main", "hub-ca", "site-issuer", 1, mat1,
                             RemoteTrustMaterialView{remote_cas, good_crls, true}, policy_no_time).status,
              Status::rejected_material);

    // Stage valid gen1 + commit active; stage gen2 -> begin_trial fails if UTC advanced past expiry or policy mismatch.
    const RemoteTrustMaterialView trust_ok{remote_cas, good_crls, true};
    ASSERT_TRUE(store.stage_v2(2, "gw-main", "hub-ca", "site-issuer", 1, mat1, trust_ok, policy_ok).ok());
    ASSERT_TRUE(store.begin_trial(3, "op-1", 1, "site-issuer", 1, policy_ok, true).ok());
    ASSERT_TRUE(store.commit_trial(4, "op-1").ok());

    const CredentialMaterialView mat2{pki.leaf2_der, pki.leaf2_key_der, {}};
    ASSERT_TRUE(store.stage_v2(5, "gw-main", "hub-ca", "site-issuer", 1, mat2, trust_ok, policy_ok).ok());
    EXPECT_EQ(store.begin_trial(6, "op-2", 1, "site-issuer", 2, policy_ok, true).status,
              Status::policy_mismatch);
    EXPECT_EQ(store.begin_trial(6, "op-2", 1, "site-issuer", 1, policy_expired_time, true).status,
              Status::rejected_material);

    // Commit gen2, then verify rollback_to_previous works with valid time and fails when time expired.
    ASSERT_TRUE(store.begin_trial(6, "op-2", 1, "site-issuer", 1, policy_ok, true).ok());
    ASSERT_TRUE(store.commit_trial(7, "op-2").ok());
    EXPECT_EQ(store.rollback_to_previous(8, policy_expired_time, true).status, Status::rejected_material);
    ASSERT_TRUE(store.rollback_to_previous(8, policy_ok, true).ok());
    EXPECT_EQ(store.inspect()->active->generation, 3U);
}

TEST(CredentialStoreV2Test, CrashDuringTrialPreservesPendingIntentAndCleansOrphansOnReopen) {
    const auto pki = PkiFixture::create();
    file_test::TempRoot root;
    const std::array<std::string_view, 1> anchors{pki.issuer_der};
    const std::array<std::string_view, 1> remote_cas{pki.remote_ca_der};
    const std::array<std::string_view, 1> good_crls{pki.remote_crl_der};
    const CredentialValidationPolicy policy{anchors, kIdentity, kVerifyTime};

    {
        auto opened = CredentialStore::open(open_durable_files(root.path).files);
        ASSERT_EQ(opened.status, Status::ok);
        ASSERT_TRUE(opened.store->initialize(0).ok());
        ASSERT_TRUE(opened.store->migrate_to_v2(1).ok());
        ASSERT_TRUE(opened.store->stage_v2(2, "gw-main", "hub-ca", "site-issuer", 1,
            CredentialMaterialView{pki.leaf1_der, pki.leaf1_key_der, {}},
            RemoteTrustMaterialView{remote_cas, good_crls, true}, policy).ok());
        ASSERT_TRUE(opened.store->begin_trial(3, "op-crash", 42, "site-issuer", 1, policy, true).ok());
    }
    // Simulate orphan staging directory (0700/0600) left by an interrupted DurableFiles write.
    std::filesystem::create_directory(root.path / "staging");
    ASSERT_EQ(::chmod((root.path / "staging").c_str(), 0700), 0);
    file_test::put(root.path / "staging/leaf", "partial");
    ASSERT_EQ(::chmod((root.path / "staging/leaf").c_str(), 0600), 0);

    auto reopened = CredentialStore::open(open_durable_files(root.path).files);
    ASSERT_EQ(reopened.status, Status::ok);
    EXPECT_FALSE(std::filesystem::exists(root.path / "staging"));
    ASSERT_TRUE(reopened.store->inspect()->trial.has_value());
    EXPECT_EQ(reopened.store->inspect()->trial->operation_id, "op-crash");
    EXPECT_FALSE(reopened.store->inspect()->active.has_value());

    // Abort pending trial cleanly after restart.
    ASSERT_TRUE(reopened.store->abort_trial(4, "op-crash", true).ok());
    EXPECT_FALSE(reopened.store->inspect()->trial.has_value());
    EXPECT_FALSE(reopened.store->inspect()->staged_v2.has_value());
}

}  // namespace
}  // namespace sbk::edge::vpn
