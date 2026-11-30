#include "credential_manifest.hpp"
#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/x509v3.h>

#include <array>
#include <cerrno>
#include <ctime>
#include <sys/wait.h>

namespace sbk::edge::vpn {
namespace {

using namespace std::chrono;
using Status = CredentialStoreStatus;
using Error = CredentialValidationError;
using file_test::get;
using file_test::put;
using platform::linux::LinuxFileIo;
using platform::linux::open_durable_files;
using Cert = std::unique_ptr<X509, decltype(&X509_free)>;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

constexpr sys_seconds verify_time = sys_days{year{2025}/6/1};
constexpr std::string_view identity = "edge.example";

void extension(X509* cert, X509* issuer, int nid, const char* value) {
    X509V3_CTX context{};
    X509V3_set_ctx(&context, issuer, cert, nullptr, nullptr, 0);
    const std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> ext{
        X509V3_EXT_conf_nid(nullptr, &context, nid, value), X509_EXTENSION_free};
    ASSERT_TRUE(ext);
    ASSERT_EQ(X509_add_ext(cert, ext.get(), -1), 1);
}

void make_cert(X509* cert, EVP_PKEY* key, const char* cn, long serial,
               X509* issuer, EVP_PKEY* signing_key) {
    ASSERT_NE(cert, nullptr);
    ASSERT_NE(key, nullptr);
    ASSERT_EQ(X509_set_version(cert, 2), 1);
    ASSERT_EQ(ASN1_INTEGER_set(X509_get_serialNumber(cert), serial), 1);
    const auto utc = static_cast<std::time_t>(verify_time.time_since_epoch().count());
    constexpr std::time_t validity_seconds = 86400;
    ASSERT_NE(ASN1_TIME_set(X509_getm_notBefore(cert), utc - validity_seconds), nullptr);
    ASSERT_NE(ASN1_TIME_set(X509_getm_notAfter(cert), utc + validity_seconds), nullptr);
    ASSERT_EQ(X509_set_pubkey(cert, key), 1);
    ASSERT_EQ(X509_NAME_add_entry_by_txt(X509_get_subject_name(cert), "CN", MBSTRING_ASC,
              reinterpret_cast<const unsigned char*>(cn), -1, -1, 0), 1);
    const bool root = issuer == nullptr;
    issuer = root ? cert : issuer;
    ASSERT_EQ(X509_set_issuer_name(cert, X509_get_subject_name(issuer)), 1);
    ASSERT_NO_FATAL_FAILURE(extension(cert, issuer, NID_basic_constraints,
        root ? "critical,CA:TRUE" : "critical,CA:FALSE"));
    ASSERT_NO_FATAL_FAILURE(extension(cert, issuer, NID_key_usage,
        root ? "critical,keyCertSign,cRLSign" : "critical,digitalSignature"));
    ASSERT_NO_FATAL_FAILURE(extension(cert, issuer, NID_subject_key_identifier, "hash"));
    ASSERT_NO_FATAL_FAILURE(extension(cert, issuer, NID_authority_key_identifier, "keyid:always"));
    if (!root) {
        ASSERT_NO_FATAL_FAILURE(extension(cert, issuer, NID_subject_alt_name, "DNS:edge.example"));
    }
    ASSERT_GT(X509_sign(cert, signing_key, EVP_sha256()), 0);
}

template <auto Encode, typename T>
std::string der(T* object) {
    const int size = Encode(object, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    auto* out = reinterpret_cast<unsigned char*>(result.data());
    return Encode(object, &out) == size ? result : std::string{};
}

std::string encode_key(EVP_PKEY* key) {
    const std::unique_ptr<PKCS8_PRIV_KEY_INFO, decltype(&PKCS8_PRIV_KEY_INFO_free)> info{
        EVP_PKEY2PKCS8(key), PKCS8_PRIV_KEY_INFO_free};
    return info ? der<i2d_PKCS8_PRIV_KEY_INFO>(info.get()) : std::string{};
}

class RootSyncFault final : public LinuxFileIo {
public:
    explicit RootSyncFault(const std::filesystem::path& root) {
        if (::stat(root.c_str(), &root_stat_) != 0) {
            throw std::runtime_error("fixture stat failed");
        }
    }

    int sync(int fd) override {
        struct stat st{};
        if (armed != 0 && ::fstat(fd, &st) == 0 && st.st_dev == root_stat_.st_dev &&
            st.st_ino == root_stat_.st_ino && --armed == 0) {
            if (exit_process) {
                ::_exit(44);
            }
            errno = EIO;
            return -1;
        }
        return LinuxFileIo::sync(fd);
    }

    unsigned armed{};
    bool exit_process{};

private:
    struct stat root_stat_{};
};

class PublishCollision final : public LinuxFileIo {
public:
    explicit PublishCollision(std::filesystem::path root) : root_(std::move(root)) {}

    int sync(int fd) override {
        struct stat candidate{};
        struct stat current{};
        const auto staging = root_ / "staging";
        if (::stat(staging.c_str(), &candidate) == 0 && ::fstat(fd, &current) == 0 &&
            candidate.st_dev == current.st_dev && candidate.st_ino == current.st_ino &&
            ::mkdir((root_ / "g-2").c_str(), 0700) != 0) {
            return -1;
        }
        return LinuxFileIo::sync(fd);
    }

private:
    std::filesystem::path root_;
};

class CredentialStoreTest : public testing::Test {
protected:
    void SetUp() override {
        const Key ca_key{EVP_EC_gen("P-256"), EVP_PKEY_free};
        const Key client_key{EVP_EC_gen("P-256"), EVP_PKEY_free};
        const Cert ca{X509_new(), X509_free};
        const Cert client{X509_new(), X509_free};
        ASSERT_TRUE(ca_key);
        ASSERT_TRUE(client_key);
        ASSERT_TRUE(ca);
        ASSERT_TRUE(client);
        ASSERT_NO_FATAL_FAILURE(make_cert(ca.get(), ca_key.get(), "Issuer", 1, nullptr, ca_key.get()));
        ASSERT_NO_FATAL_FAILURE(make_cert(client.get(), client_key.get(), "edge.example", 2,
                                          ca.get(), ca_key.get()));
        cert = der<i2d_X509>(client.get());
        key = encode_key(client_key.get());
        issuer = der<i2d_X509>(ca.get());
        other_key = encode_key(ca_key.get());
        ASSERT_FALSE(cert.empty());
        ASSERT_FALSE(key.empty());
        ASSERT_FALSE(issuer.empty());
        ASSERT_FALSE(other_key.empty());
        anchors = {issuer};
        material = {cert, key, {}};
        policy = {anchors, identity, verify_time};
    }

    CredentialStoreOpen open(std::shared_ptr<LinuxFileIo> io = {}) {
        auto opened = open_durable_files(root.path, std::move(io));
        return CredentialStore::open(std::move(opened.files));
    }

    CredentialStoreResult stage(CredentialStore& store, CredentialRevision revision = 1) {
        return store.stage(revision, "gateway", "plant-ca", material, policy);
    }

    void init() {
        auto opened = open();
        ASSERT_TRUE(opened.store);
        ASSERT_TRUE(opened.store->initialize(0).ok());
    }

    file_test::TempRoot root;
    std::string cert, key, issuer, other_key;
    std::array<std::string_view, 1> anchors{};
    CredentialMaterialView material{};
    CredentialValidationPolicy policy{};
};

TEST_F(CredentialStoreTest, StageReopenDiscardWithCasAndRetainGenerationIdentity) {
    auto opened = open();
    ASSERT_TRUE(opened.store);
    EXPECT_EQ(opened.store->inspect()->revision, 0U);
    EXPECT_EQ(stage(*opened.store, 0).status, Status::not_initialized);
    EXPECT_EQ(opened.store->initialize(1).status, Status::conflict);
    ASSERT_TRUE(opened.store->initialize(0).ok());

    const auto clean = get(root.path / "manifest.json");
    EXPECT_EQ(stage(*opened.store, 0).status, Status::conflict);
    EXPECT_EQ(get(root.path / "manifest.json"), clean);
    ASSERT_TRUE(stage(*opened.store).ok());
    EXPECT_EQ(stage(*opened.store, 2).status, Status::staged_exists);
    EXPECT_EQ(opened.store->discard(1).status, Status::conflict);
    EXPECT_EQ(open_durable_files(root.path).error, platform::FileError::locked);
    opened.store.reset();

    opened = open();
    ASSERT_TRUE(opened.store);
    const auto* snapshot = opened.store->inspect();
    ASSERT_TRUE(snapshot->staged);
    EXPECT_EQ(snapshot->revision, 2U);
    EXPECT_EQ(snapshot->staged->generation, 2U);
    EXPECT_EQ(snapshot->staged->credential_ref, "gateway");
    EXPECT_EQ(snapshot->staged->trust_ref, "plant-ca");
    EXPECT_EQ(snapshot->staged->validation.valid_until_utc, verify_time + days{1});
    EXPECT_TRUE(std::filesystem::is_regular_file(root.path / "g-2/key"));

    ASSERT_TRUE(opened.store->discard(2).ok());
    EXPECT_FALSE(opened.store->inspect()->staged);
    EXPECT_EQ(opened.store->inspect()->revision, 3U);
    EXPECT_FALSE(std::filesystem::exists(root.path / "g-2"));
    ASSERT_TRUE(stage(*opened.store, 3).ok());
    EXPECT_EQ(opened.store->inspect()->staged->generation, 4U);
}

TEST_F(CredentialStoreTest, ReadsThePinnedGenerationAndFencesStaleReferences) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open();
    ASSERT_TRUE(opened.store);
    ASSERT_TRUE(stage(*opened.store).ok());

    const auto material = opened.store->read_staged(2, "gateway", "plant-ca");
    ASSERT_TRUE(material.ok());
    ASSERT_TRUE(material.material);
    EXPECT_EQ(material.material->credential.generation, 2U);
    EXPECT_EQ(material.material->credential.credential_ref, "gateway");
    EXPECT_EQ(material.material->credential.trust_ref, "plant-ca");
    EXPECT_EQ(material.material->leaf_certificate, cert);
    EXPECT_EQ(material.material->private_key_view().size(), key.size());
    EXPECT_EQ(std::string(material.material->private_key_view().data(),
                         material.material->private_key_view().size()), key);
    EXPECT_TRUE(material.material->intermediate_certificates().empty());

    EXPECT_EQ(opened.store->read_staged(3, "gateway", "plant-ca").status, Status::conflict);
    EXPECT_EQ(opened.store->read_staged(2, "other-gateway", "plant-ca").status, Status::conflict);
    EXPECT_EQ(opened.store->read_staged(2, "gateway", "../wrong").status, Status::invalid_reference);
}

TEST_F(CredentialStoreTest, DigestMismatchFencesMaterialReadAndOwner) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open();
    ASSERT_TRUE(opened.store);
    ASSERT_TRUE(stage(*opened.store).ok());
    put(root.path / "g-2/key", key + "tampered");

    const auto read = opened.store->read_staged(2, "gateway", "plant-ca");
    EXPECT_EQ(read.status, Status::recovery_required);
    EXPECT_FALSE(read.material);
    EXPECT_EQ(opened.store->inspect(), nullptr);
}

TEST_F(CredentialStoreTest, RejectsInvalidMaterialWithoutChangingDisk) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open();
    ASSERT_TRUE(opened.store);
    const auto clean = get(root.path / "manifest.json");
    EXPECT_EQ(opened.store->stage(1, "../wrong", "m", material, policy).status, Status::invalid_reference);
    material.private_key = other_key;
    const auto mismatch = stage(*opened.store);
    EXPECT_EQ(mismatch.status, Status::rejected_material);
    EXPECT_EQ(mismatch.validation_error, Error::key_mismatch);
    material.private_key = key;
    policy.local_identity = "wrong.example";
    EXPECT_EQ(stage(*opened.store).validation_error, Error::identity_mismatch);
    policy.local_identity = identity;
    policy.trusted_utc.reset();
    EXPECT_EQ(stage(*opened.store).validation_error, Error::untrusted_time);
    policy.trusted_utc = verify_time;
    policy.issuer_trust_anchors = {};
    EXPECT_EQ(stage(*opened.store).validation_error, Error::missing_trust_anchors);
    policy.issuer_trust_anchors = anchors;
    const std::string oversized(CredentialLimits::private_key_bytes + 1, 'x');
    material.private_key = oversized;
    EXPECT_EQ(stage(*opened.store).validation_error, Error::input_limit);
    EXPECT_EQ(get(root.path / "manifest.json"), clean);
    EXPECT_FALSE(std::filesystem::exists(root.path / "staging"));
}

TEST_F(CredentialStoreTest, MissingManifestInInitializedRootRequiresRecovery) {
    ASSERT_NO_FATAL_FAILURE(init());
    ASSERT_TRUE(std::filesystem::remove(root.path / "manifest.json"));
    const auto opened = open();
    EXPECT_FALSE(opened.store);
    EXPECT_EQ(opened.status, Status::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / "store.marker"));
}

TEST_F(CredentialStoreTest, ManifestCodecRejectsUnknownFieldsDuplicatesInvalidNumbersAndTrailingData) {
    const auto correct = detail::parse_manifest(R"({"format":1,"revision":1,"staged":null})");
    ASSERT_TRUE(correct);
    EXPECT_EQ(correct->snapshot.revision, 1U);
    for (const auto text : {
        R"({"format":1,"revision":1,"revision":2,"staged":null})",
        R"({"format":2,"revision":1,"staged":null})",
        R"({"format":1,"revision":1,"staged":null,"extra":false})",
        R"({"format":1,"revision":-1,"staged":null})",
        R"({"format":1,"revision":18446744073709551615,"staged":null})",
        R"({"format":1,"revision":18446744073709551616,"staged":null})",
        R"({"format":1,"revision":1.0,"staged":null})",
        R"({"format":1,"revision":0,"staged":null})",
        R"({"format":1,"revision":1,"staged":{"unexpected":[]}})",
        R"({"format":1,"revision":1,"staged":null} [])"}) {
        EXPECT_FALSE(detail::parse_manifest(text));
    }
    std::string extra = detail::serialize_manifest(*correct);
    extra.push_back('\0');
    EXPECT_FALSE(detail::parse_manifest(extra));
}

TEST_F(CredentialStoreTest, CorruptManifestAndTamperedBlobAreNeverRemovedByRecovery) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open();
    ASSERT_TRUE(opened.store);
    ASSERT_TRUE(stage(*opened.store).ok());
    opened.store.reset();
    const auto manifest = root.path / "manifest.json";
    const auto saved = get(manifest);
    put(manifest, saved + "bad");
    EXPECT_EQ(open().status, Status::recovery_required);
    put(manifest, saved);

    auto changed = key;
    changed.back() = static_cast<char>(changed.back() ^ 1);
    put(root.path / "g-2/key", changed);
    EXPECT_EQ(open().status, Status::recovery_required);
    EXPECT_EQ(get(root.path / "g-2/key").size(), changed.size());
    EXPECT_EQ(get(manifest), saved);
}

TEST_F(CredentialStoreTest, ChangedManifestWhileOwnerIsOpenFencesMutation) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open();
    ASSERT_TRUE(opened.store);
    const auto manifest = root.path / "manifest.json";
    auto changed = get(manifest);
    ASSERT_FALSE(changed.empty());
    changed.front() = 'x';
    put(manifest, changed);
    EXPECT_EQ(stage(*opened.store).status, Status::recovery_required);
    EXPECT_EQ(opened.store->inspect(), nullptr);
    EXPECT_FALSE(std::filesystem::exists(root.path / "staging"));
    EXPECT_EQ(get(manifest), changed);
}

TEST_F(CredentialStoreTest, UnknownInventoryOrTooManyDirectoriesPreventsCleanup) {
    ASSERT_NO_FATAL_FAILURE(init());
    const auto orphan = root.path / "g-2";
    ASSERT_EQ(::mkdir(orphan.c_str(), 0700), 0);
    put(orphan / "unrecognized", "keep");
    EXPECT_EQ(open().status, Status::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(orphan / "unrecognized"));
    ASSERT_TRUE(std::filesystem::remove(orphan / "unrecognized"));
    for (int number : {3, 4, 5, 6}) {
        ASSERT_EQ(::mkdir((root.path / ("g-" + std::to_string(number))).c_str(), 0700), 0);
    }
    EXPECT_EQ(open().status, Status::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(orphan));
}

TEST_F(CredentialStoreTest, FailedPublishFencesOwnerAndReopenCleansOnlyUnreferencedFiles) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open(std::make_shared<PublishCollision>(root.path));
    ASSERT_TRUE(opened.store);
    EXPECT_EQ(stage(*opened.store).status, Status::io_error);
    EXPECT_EQ(opened.store->inspect(), nullptr);
    EXPECT_EQ(stage(*opened.store).status, Status::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / "staging/key"));
    opened.store.reset();

    opened = open();
    ASSERT_TRUE(opened.store);
    EXPECT_EQ(opened.store->inspect()->revision, 1U);
    EXPECT_FALSE(opened.store->inspect()->staged);
    EXPECT_FALSE(std::filesystem::exists(root.path / "staging"));
    EXPECT_FALSE(std::filesystem::exists(root.path / "g-2"));
    ASSERT_TRUE(stage(*opened.store).ok());
}

TEST_F(CredentialStoreTest, SyncFailureAfterManifestReplaceReturnsIndeterminateUntilReopen) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto io = std::make_shared<RootSyncFault>(root.path);
    auto opened = open(io);
    ASSERT_TRUE(opened.store);
    io->armed = 2;
    EXPECT_EQ(stage(*opened.store).status, Status::indeterminate);
    EXPECT_EQ(opened.store->inspect(), nullptr);
    EXPECT_EQ(opened.store->discard(1).status, Status::recovery_required);
    opened.store.reset();
    opened = open();
    ASSERT_TRUE(opened.store);
    ASSERT_TRUE(opened.store->inspect()->staged);
    EXPECT_EQ(opened.store->inspect()->staged->generation, 2U);
}

TEST_F(CredentialStoreTest, DiscardCleanupSyncFailureKeepsDurableNewRevision) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto io = std::make_shared<RootSyncFault>(root.path);
    auto opened = open(io);
    ASSERT_TRUE(opened.store);
    ASSERT_TRUE(stage(*opened.store).ok());
    io->armed = 2;
    EXPECT_EQ(opened.store->discard(2).status, Status::cleanup_pending);
    EXPECT_EQ(opened.store->inspect(), nullptr);
    opened.store.reset();

    opened = open();
    ASSERT_TRUE(opened.store);
    EXPECT_EQ(opened.store->inspect()->revision, 3U);
    EXPECT_FALSE(opened.store->inspect()->staged);
    EXPECT_FALSE(std::filesystem::exists(root.path / "g-2"));
}

TEST_F(CredentialStoreTest, ProcessExitBeforeAndAfterManifestReplaceReconcilesByManifest) {
    ASSERT_NO_FATAL_FAILURE(init());
    for (const unsigned step : {1U, 2U}) {
        SCOPED_TRACE(step);
        const auto pid = ::fork();
        ASSERT_GE(pid, 0);
        if (pid == 0) {
            auto io = std::make_shared<RootSyncFault>(root.path);
            auto opened = open(io);
            if (!opened.store) {
                ::_exit(45);
            }
            io->armed = step;
            io->exit_process = true;
            (void)stage(*opened.store);
            ::_exit(46);
        }
        int result = 0;
        ASSERT_EQ(::waitpid(pid, &result, 0), pid);
        ASSERT_TRUE(WIFEXITED(result));
        ASSERT_EQ(WEXITSTATUS(result), 44);
        EXPECT_TRUE(std::filesystem::exists(root.path / "g-2/key"));
        auto reopened = open();
        ASSERT_TRUE(reopened.store);
        EXPECT_EQ(reopened.store->inspect()->revision, step);
        EXPECT_EQ(reopened.store->inspect()->staged.has_value(), step == 2);
        EXPECT_EQ(std::filesystem::exists(root.path / "g-2/key"), step == 2);
    }
}

TEST_F(CredentialStoreTest, ProcessExitAfterDiscardReplacePurgesFormerGenerationOnReopen) {
    ASSERT_NO_FATAL_FAILURE(init());
    auto opened = open();
    ASSERT_TRUE(opened.store);
    ASSERT_TRUE(stage(*opened.store).ok());
    opened.store.reset();
    const auto pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        auto io = std::make_shared<RootSyncFault>(root.path);
        auto child = open(io);
        if (!child.store) {
            ::_exit(45);
        }
        io->armed = 1;
        io->exit_process = true;
        (void)child.store->discard(2);
        ::_exit(46);
    }
    int result = 0;
    ASSERT_EQ(::waitpid(pid, &result, 0), pid);
    ASSERT_TRUE(WIFEXITED(result));
    ASSERT_EQ(WEXITSTATUS(result), 44);
    EXPECT_TRUE(std::filesystem::exists(root.path / "g-2/key"));
    opened = open();
    ASSERT_TRUE(opened.store);
    EXPECT_EQ(opened.store->inspect()->revision, 3U);
    EXPECT_FALSE(opened.store->inspect()->staged);
    EXPECT_FALSE(std::filesystem::exists(root.path / "g-2"));
}

}  // namespace
}  // namespace sbk::edge::vpn
