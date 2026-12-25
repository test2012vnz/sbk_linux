#include <sbk_edge/update/signing_policy.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace sbk::edge::update {
namespace {

using Json = nlohmann::json;
using KeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

constexpr std::int64_t kNowUtc = 1750000000;

std::string read_fixture(std::string_view rel) {
    std::ifstream in(std::string(SBK_EDGE_SOURCE_ROOT) + "/" + std::string(rel), std::ios::binary);
    EXPECT_TRUE(in.is_open()) << rel;
    return {std::istreambuf_iterator<char>(in), {}};
}

KeyPtr make_ec_p256() {
    KeyPtr key{EVP_EC_gen("P-256"), EVP_PKEY_free};
    EXPECT_NE(key, nullptr);
    return key;
}

KeyPtr make_rsa_2048() {
    KeyPtr key{EVP_RSA_gen(2048), EVP_PKEY_free};
    EXPECT_NE(key, nullptr);
    return key;
}

std::string encode_spki_der(EVP_PKEY* key) {
    const int len = i2d_PUBKEY(key, nullptr);
    EXPECT_GT(len, 0);
    std::string der(static_cast<std::size_t>(len), '\0');
    auto* ptr = reinterpret_cast<unsigned char*>(der.data());
    EXPECT_EQ(i2d_PUBKEY(key, &ptr), len);
    return der;
}

std::string encode_pkcs8_der(EVP_PKEY* key) {
    const std::unique_ptr<PKCS8_PRIV_KEY_INFO, decltype(&PKCS8_PRIV_KEY_INFO_free)> info{
        EVP_PKEY2PKCS8(key), PKCS8_PRIV_KEY_INFO_free};
    EXPECT_NE(info, nullptr);
    const int len = i2d_PKCS8_PRIV_KEY_INFO(info.get(), nullptr);
    EXPECT_GT(len, 0);
    std::string der(static_cast<std::size_t>(len), '\0');
    auto* ptr = reinterpret_cast<unsigned char*>(der.data());
    EXPECT_EQ(i2d_PKCS8_PRIV_KEY_INFO(info.get(), &ptr), len);
    return der;
}

ReleaseSignatureEnvelope sign_manifest(
    EVP_PKEY* key, std::string key_id, SigningChannel channel,
    SignatureAlgorithm algo, std::string_view manifest_bytes) {
    const EVP_MD* md = (algo == SignatureAlgorithm::rsa_pss_sha384 || algo == SignatureAlgorithm::ecdsa_p384_sha384)
        ? EVP_sha384()
        : (algo == SignatureAlgorithm::rsa_pss_sha512 ? EVP_sha512() : EVP_sha256());

    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
    EXPECT_NE(ctx, nullptr);
    EVP_PKEY_CTX* pctx = nullptr;
    EXPECT_EQ(EVP_DigestSignInit(ctx.get(), &pctx, md, nullptr, key), 1);
    if (algo == SignatureAlgorithm::rsa_pss_sha256 ||
        algo == SignatureAlgorithm::rsa_pss_sha384 ||
        algo == SignatureAlgorithm::rsa_pss_sha512) {
        EXPECT_GT(EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING), 0);
        EXPECT_GT(EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST), 0);
    }
    EXPECT_EQ(EVP_DigestSignUpdate(ctx.get(), release_signing_domain_prefix.data(),
                                   release_signing_domain_prefix.size()), 1);
    EXPECT_EQ(EVP_DigestSignUpdate(ctx.get(), manifest_bytes.data(), manifest_bytes.size()), 1);
    std::size_t sig_len = 0;
    EXPECT_EQ(EVP_DigestSignFinal(ctx.get(), nullptr, &sig_len), 1);
    std::vector<std::uint8_t> sig(sig_len);
    EXPECT_EQ(EVP_DigestSignFinal(ctx.get(), sig.data(), &sig_len), 1);
    sig.resize(sig_len);
    return ReleaseSignatureEnvelope{std::move(key_id), channel, algo, std::move(sig)};
}

TrustedSigningKey make_trusted_key(
    std::string id, SigningChannel channel, SigningKeyState state, EVP_PKEY* key,
    std::int64_t nb = kNowUtc - 86400, std::int64_t na = kNowUtc + 86400) {
    const auto spki = encode_spki_der(key);
    const auto digest = compute_spki_sha256(spki);
    EXPECT_TRUE(digest.has_value());
    return TrustedSigningKey{std::move(id), channel, state, spki, *digest, nb, na};
}

ReleaseTarget compatible_target(const ReleaseManifest& m) {
    ReleaseTarget t;
    t.platform = m.platform;
    t.current_release = t.fallback_release = "sbk-edge-linux.fixture-r1";
    t.minimum_version = {0, 1, 0};
    t.current_security_version = t.fallback_security_version = t.security_floor = 1;
    t.hardware_schema = 1;
    t.hardware = {10};
    t.config = {11};
    t.data = {12};
    t.hardware_capabilities = m.hardware_capabilities;
    t.required_components = t.required_services = t.available_health_services = {"manager", "runtime", "connector"};
    for (const auto& owner : m.owners) {
        t.owners.push_back({owner.id, owner.schema_id, 1, 1, {1, 1}, {13}});
    }
    t.minimum_probation_ms = 5000;
    t.maximum_deadline_ms = 120000;
    t.maximum_health_age_ms = 2000;
    t.maximum_health_gap_ms = 1500;
    t.maximum_suspend_ms = 5;
    return t;
}

TEST(ReleaseSigningPolicyTest, SeparatesDevLabAndReleaseChannelsAndForbidsPrivateKeys) {
    const auto manifest_bytes = read_fixture("tests/fixtures/update/release-v1.json");
    const auto dev_key = make_ec_p256();
    const auto rel_key = make_ec_p256();

    SigningKeyring prod_ring{};
    prod_ring.device_channel = SigningChannel::release;
    prod_ring.keys = {
        make_trusted_key("dev-key-1", SigningChannel::dev, SigningKeyState::active, dev_key.get()),
        make_trusted_key("rel-key-1", SigningChannel::release, SigningKeyState::active, rel_key.get()),
    };

    // Dev key signed manifest is rejected on a production device even when signature is valid.
    const auto dev_env_declared_dev = sign_manifest(
        dev_key.get(), "dev-key-1", SigningChannel::dev, SignatureAlgorithm::ecdsa_p256_sha256, manifest_bytes);
    EXPECT_EQ(verify_release_signature(manifest_bytes, dev_env_declared_dev, prod_ring, kNowUtc).error,
              SigningVerifyError::channel_mismatch);

    const auto dev_env_spoofed_rel = sign_manifest(
        dev_key.get(), "dev-key-1", SigningChannel::release, SignatureAlgorithm::ecdsa_p256_sha256, manifest_bytes);
    EXPECT_EQ(verify_release_signature(manifest_bytes, dev_env_spoofed_rel, prod_ring, kNowUtc).error,
              SigningVerifyError::channel_mismatch);

    // Release key passes on production device.
    const auto rel_env = sign_manifest(
        rel_key.get(), "rel-key-1", SigningChannel::release, SignatureAlgorithm::ecdsa_p256_sha256, manifest_bytes);
    const auto ok = verify_release_signature(manifest_bytes, rel_env, prod_ring, kNowUtc);
    EXPECT_TRUE(ok.ok());
    EXPECT_EQ(ok.matched_key_id, "rel-key-1");

    // Tampering a single byte invalidates the signature immediately.
    std::string tampered = manifest_bytes;
    tampered.back() = (tampered.back() == '\n') ? ' ' : '\n';
    EXPECT_EQ(verify_release_signature(tampered, rel_env, prod_ring, kNowUtc).error,
              SigningVerifyError::signature_invalid);

    // Placing private key DER into a gateway keyring is rejected fail-closed.
    SigningKeyring bad_ring = prod_ring;
    bad_ring.keys[1].public_key_spki_der = encode_pkcs8_der(rel_key.get());
    EXPECT_EQ(verify_release_signature(manifest_bytes, rel_env, bad_ring, kNowUtc).error,
              SigningVerifyError::private_key_material_forbidden);
}

TEST(ReleaseSigningPolicyTest, SupportsKeyRotationOverlapRetiringRevocationAndRsaPss) {
    const auto manifest_bytes = read_fixture("tests/fixtures/update/release-v1.json");
    const auto k_old = make_ec_p256();
    const auto k_new = make_rsa_2048();

    SigningKeyring ring{};
    ring.device_channel = SigningChannel::release;
    ring.allow_retiring_keys = true;
    ring.keys = {
        make_trusted_key("rel-2025-q4", SigningChannel::release, SigningKeyState::retiring, k_old.get()),
        make_trusted_key("rel-2026-q1", SigningChannel::release, SigningKeyState::overlap, k_new.get()),
    };

    const auto env_old = sign_manifest(
        k_old.get(), "rel-2025-q4", SigningChannel::release, SignatureAlgorithm::ecdsa_p256_sha256, manifest_bytes);
    const auto env_new = sign_manifest(
        k_new.get(), "rel-2026-q1", SigningChannel::release, SignatureAlgorithm::rsa_pss_sha256, manifest_bytes);

    // During rotation overlap, both retiring old key and overlap new RSA-PSS key verify.
    EXPECT_TRUE(verify_release_signature(manifest_bytes, env_old, ring, kNowUtc).ok());
    EXPECT_TRUE(verify_release_signature(manifest_bytes, env_new, ring, kNowUtc).ok());

    // Disabling retiring keys cuts off the old key cleanly while new key continues working.
    ring.allow_retiring_keys = false;
    EXPECT_EQ(verify_release_signature(manifest_bytes, env_old, ring, kNowUtc).error,
              SigningVerifyError::key_retiring_disallowed);
    EXPECT_TRUE(verify_release_signature(manifest_bytes, env_new, ring, kNowUtc).ok());

    // Revoking by SPKI digest blocks the key even if its key state was still overlap.
    ring.revoked_spki_digests.push_back(ring.keys[1].spki_sha256);
    EXPECT_EQ(verify_release_signature(manifest_bytes, env_new, ring, kNowUtc).error,
              SigningVerifyError::key_revoked);

    // Untrusted time and expired/future key windows fail closed.
    ring.revoked_spki_digests.clear();
    EXPECT_EQ(verify_release_signature(manifest_bytes, env_new, ring, std::nullopt).error,
              SigningVerifyError::untrusted_time);
    EXPECT_EQ(verify_release_signature(manifest_bytes, env_new, ring, kNowUtc - 100000).error,
              SigningVerifyError::key_not_yet_valid);
    EXPECT_EQ(verify_release_signature(manifest_bytes, env_new, ring, kNowUtc + 100000).error,
              SigningVerifyError::key_expired);
}

TEST(ReleaseSigningPolicyTest, EnforcesFullAdmissionVersionAntiDowngradeAndBoardAbiLayoutSchema) {
    const auto manifest_bytes = read_fixture("tests/fixtures/update/release-v1.json");
    const auto parsed = parse_release_manifest(manifest_bytes);
    ASSERT_TRUE(parsed.document != nullptr);
    const auto& manifest = parsed.document->manifest();

    const auto rel_key = make_ec_p256();
    SigningKeyring ring{};
    ring.device_channel = SigningChannel::release;
    ring.keys = {make_trusted_key("rel-key-1", SigningChannel::release, SigningKeyState::active, rel_key.get())};
    const auto env = sign_manifest(
        rel_key.get(), "rel-key-1", SigningChannel::release, SignatureAlgorithm::ecdsa_p256_sha256, manifest_bytes);

    VersionPolicy vpol{};
    vpol.current_version = {0, 1, 0};
    vpol.minimum_version = {0, 1, 0};
    vpol.current_security_version = 1;
    vpol.security_floor = 1;
    vpol.allow_same_version_reinstall = false;
    vpol.allow_semver_downgrade = false;

    const auto base_target = compatible_target(manifest);

    // 1. Happy path: valid release signature + version upgrade + compatible board/ABI/layout/schema -> admitted.
    const auto ok = evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, vpol, base_target);
    EXPECT_TRUE(ok.admitted());
    EXPECT_EQ(ok.status, ReleaseAdmissionStatus::admitted);

    // 2. Anti-downgrade & reinstall protection.
    VersionPolicy same_ver = vpol;
    same_ver.current_version = manifest.version;
    const auto r_same = evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, same_ver, base_target);
    EXPECT_EQ(r_same.status, ReleaseAdmissionStatus::rejected_version_policy);

    VersionPolicy sec_down = vpol;
    sec_down.current_security_version = manifest.security_version + 1;
    const auto r_sec = evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, sec_down, base_target);
    EXPECT_EQ(r_sec.status, ReleaseAdmissionStatus::rejected_version_policy);

    // 3. Reject mismatched board compatible, ABI, partition layout digest, and hardware schema.
    auto wrong_board = base_target;
    wrong_board.platform.compatible = "vendor,other-board";
    EXPECT_EQ(evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, vpol, wrong_board).status,
              ReleaseAdmissionStatus::rejected_compatibility);

    auto wrong_abi = base_target;
    wrong_abi.platform.abi = "armv7-eabihf";
    EXPECT_EQ(evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, vpol, wrong_abi).status,
              ReleaseAdmissionStatus::rejected_compatibility);

    auto wrong_layout = base_target;
    wrong_layout.platform.layout[0] ^= 0xFFU;
    EXPECT_EQ(evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, vpol, wrong_layout).status,
              ReleaseAdmissionStatus::rejected_compatibility);

    auto wrong_hw_schema = base_target;
    wrong_hw_schema.hardware_schema = 99;
    EXPECT_EQ(evaluate_release_admission(manifest_bytes, env, ring, kNowUtc, vpol, wrong_hw_schema).status,
              ReleaseAdmissionStatus::rejected_compatibility);
}

}  // namespace
}  // namespace sbk::edge::update
