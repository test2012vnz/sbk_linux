#include <sbk_edge/platform/linux/release_files.hpp>
#include "support/durable_test_support.hpp"
#ifdef SBK_EDGE_TEST_INSTALLED_REFERENCE_PUBLICATION
#include "rauc_config_installed_reference.hpp"
#include "rauc_config_retained_slots.hpp"
#endif
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <linux/capability.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
using Error = ReleaseFilesError;
using Json = nlohmann::json;
update::Digest hash(std::string_view bytes) {
    update::Digest digest{}; unsigned size{};
    if (::EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 || size != digest.size()) { throw std::runtime_error("fixture hash"); }
    return digest;
}
template<std::size_t Size> std::string hex(const std::array<std::uint8_t, Size>& value) {
    constexpr char digits[] = "0123456789abcdef"; std::string text;
    for (auto byte : value) { text += digits[byte >> 4U]; text += digits[byte & 15U]; } return text;
}
class FixtureClock final : public update::UpdateClock {
public:
    update::ClockPair value{1000, 1100};
    mutable std::function<void()> hook;
    std::optional<update::ClockPair> now() const noexcept override {
        try { if (hook) { hook(); } return value; } catch (...) { return {}; }
    }
};
class ReleaseFilesTest : public ::testing::Test {
protected:
    file_test::TempRoot staging, source, installed;
    std::unique_ptr<ArtifactStaging> store;
    std::shared_ptr<const StagedArtifact> artifact;
    std::shared_ptr<const SignatureVerifiedRelease> signed_release;
    ReleaseVerifierPolicy verifier;
    ReleaseFilesPolicy policy;
    FixtureClock clock;
    std::stop_source stop;
    Json record, manifest;
    std::filesystem::path first_file;
    virtual std::string manager_bytes() { return {}; }
    update::UpdateWindow window() { return {clock, {1000, 1100}, 10000, 5, stop.get_token()}; }
    void write_record() { file_test::put(installed.path / "record.json", record.dump(2) + '\n'); }
    ReleaseFilesResult capture() { return verify_release_files(policy, signed_release, window()); }
    Json v2_reference() const {
        auto value = record;
        value.erase("role");
        value["format_version"] = 2;
        value["install_generation"] = "0";
        value["install_operation_id"] = nullptr;
        value["job_id"] = nullptr;
        value["archive_job"] = hex(artifact->identity().job);
        value["bundle_bytes"] = std::to_string(artifact->identity().bytes);
        return value;
    }
    void SetUp() override {
        const auto fixture = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/update";
        manifest = Json::parse(file_test::get(fixture / "release-v1.json"));
        record = Json::parse(file_test::get(fixture / "installed-reference-v1.json")); record["components"] = Json::array();
        ASSERT_TRUE(std::filesystem::create_directory(installed.path / "bin")); ASSERT_EQ(::chmod((installed.path / "bin").c_str(), 0700), 0);
        for (auto& component : manifest["components"]) {
            const auto id = component["id"].get<std::string>();
            auto bytes = id == "manager" ? manager_bytes() : std::string{};
            const bool executable = !bytes.empty();
            if (!executable) { bytes = id + std::string(65553, 'x'); }
            const auto relative = executable ? std::string("bin/sbk-edge-manager-config-lab") : "bin/" + id;
            const auto path = installed.path / relative;
            file_test::put(path, bytes);
            if (executable) { ASSERT_EQ(::chmod(path.c_str(), 0700), 0); }
            component["sha256"] = hex(hash(bytes));
            record["components"].push_back({{"id", id}, {"path", relative}});
            if (first_file.empty()) { first_file = installed.path / "bin" / id; }
        }
        const auto bytes = manifest.dump(2) + '\n';
        auto opened = open_artifact_staging(staging.path, {1024 * 1024, 2 * 1024 * 1024, 0}); ASSERT_EQ(opened.error, StagingError::none); store = std::move(opened.store);
        file_test::put(source.path / "input", bytes); const int fd = ::open((source.path / "input").c_str(), O_RDONLY | O_CLOEXEC); ASSERT_GE(fd, 0);
        auto staged = store->import_file(fd, {{1}, hash(bytes), bytes.size()}, window()); (void)::close(fd);
        ASSERT_EQ(staged.error, StagingError::none); artifact = std::move(staged.artifact);
        const auto tool = [](std::filesystem::path path) { return VerifierFile{path, hash(file_test::get(path))}; };
        verifier.reader = tool(SBK_EDGE_VERIFIER_FIXTURE); verifier.unsquashfs = verifier.reader;
        verifier.sandbox = tool(SBK_EDGE_VERIFIER_SANDBOX); verifier.maximum_wall_ms = 15000;
        file_test::put(source.path / "key", "valid"); verifier.keyring = tool(source.path / "key");
        auto verified = LinuxReleaseVerifier(verifier).verify(artifact, window()); ASSERT_EQ(verified.error, ReleaseVerifyError::none);
        signed_release = std::move(verified.release);
        record["manifest_sha256"] = hex(signed_release->document().sha256()); record["bundle_sha256"] = hex(artifact->identity().sha256); write_record();
        policy.record = {installed.path, "record.json", static_cast<std::uint32_t>(::geteuid())};
        file_test::put(installed.path / "platform.json", file_test::get(fixture / "platform-deployment-v1.json"));
    }
};
TEST_F(ReleaseFilesTest, InspectionPinCanVerifyTheSameSignedArchive) {
    const auto identity = artifact->identity();
    const auto manifest_sha = signed_release->document().sha256();
    signed_release.reset();
    artifact.reset();
    store.reset();

    auto inspected = open_artifact_staging(staging.path, {1024 * 1024, 2 * 1024 * 1024, 0}, {}, StagingAccess::inspect);
    ASSERT_TRUE(inspected.store);
    const auto readback = inspected.store->acquire(identity, window());
    ASSERT_TRUE(readback.artifact);
    const auto verified = LinuxReleaseVerifier(verifier).verify(readback.artifact, window());
    ASSERT_EQ(verified.error, ReleaseVerifyError::none);
    ASSERT_TRUE(verified.release);
    EXPECT_EQ(verified.release->document().sha256(), manifest_sha);
}

TEST_F(ReleaseFilesTest, SyntheticVerifierBoundaryMatchesActualFilesButDoesNotProveRunningSlot) {
    const auto result = capture(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.files);
    EXPECT_EQ(result.files->reference().reference().role, update::InstallationRole::current);
    EXPECT_EQ(result.files->reference().reference().files.size(), manifest["components"].size());
    EXPECT_EQ(result.files->release(), signed_release); EXPECT_EQ(result.files->check(window()), Error::none);
    EXPECT_EQ(result.files->sampled(), clock.value); EXPECT_EQ(result.files->valid_until_ms(), 1500);
    EXPECT_EQ(result.files->check_config_branch_reader(window()), Error::reader_unsupported);
}
class ManagerReaderFilesTest : public ReleaseFilesTest {
protected:
    // Trần của chính release_files (platform/linux/src/release_files.cpp): 1 GiB mỗi component, 4 GiB tổng. Test không nới trần này.
    static constexpr std::uintmax_t production_component_limit = 1024ULL * 1024U * 1024U;
    static constexpr std::uintmax_t production_total_limit = 4ULL * 1024U * 1024U * 1024U;
    void SetUp() override {
        std::error_code ec;
        const auto size = std::filesystem::file_size(SBK_EDGE_CONFIG_BRANCH_MANAGER, ec);
        if (ec || size == 0) { FAIL() << "Manager ELF fixture size"; }
        if (size > production_component_limit) {
            GTEST_SKIP() << "Instrumented Manager ELF (" << size << " bytes) exceeds production max release file size";
        }
        ReleaseFilesTest::SetUp();
    }
    std::string manager_bytes() override {
        std::ifstream input(SBK_EDGE_CONFIG_BRANCH_MANAGER, std::ios::binary | std::ios::ate);
        const auto bytes = input.tellg();
        if (bytes <= 0 || static_cast<std::uintmax_t>(bytes) > production_component_limit) { throw std::runtime_error("Manager ELF fixture size"); }
        std::string data(static_cast<std::size_t>(bytes), '\0');
        input.seekg(0);
        if (!input.read(data.data(), static_cast<std::streamsize>(data.size()))) { throw std::runtime_error("Manager ELF fixture read"); }
        // ELF Debug/ASan có thể vượt 256 MiB; policy chỉ cần đủ cho đúng file này và vẫn nằm trong trần production.
        policy.maximum_component_bytes = std::max<std::uint64_t>(policy.maximum_component_bytes, data.size());
        policy.maximum_total_bytes = std::min<std::uint64_t>(production_total_limit, std::max<std::uint64_t>(policy.maximum_total_bytes, 2 * policy.maximum_component_bytes));
        return data;
    }
};
TEST_F(ManagerReaderFilesTest, PinnedManagerElfFromForegroundTargetProvidesBranchReaderFormats) {
    const auto result = capture();
    ASSERT_EQ(result.error, Error::none);
    ASSERT_TRUE(result.files);
    EXPECT_EQ(result.files->check_config_branch_reader(window()), Error::none);
    const auto staged = result.files->config_branch_slot_reader(window());
    EXPECT_EQ(staged.error, Error::installation_pair);
    EXPECT_FALSE(staged.device);
    file_test::TempRoot state;
    file_test::put(state.path / "v2.json", v2_reference().dump());
    auto v2 = policy;
    v2.record = {state.path, "v2.json", policy.record.authority_uid};
    v2.installed_slot = InstalledSlotFilesPolicy{installed.path, record["slot"].get<std::string>(),
        signed_release->document().sha256(), {}};
    const auto v2_files = verify_release_files(v2, signed_release, window());
    ASSERT_TRUE(v2_files.files);
    EXPECT_EQ(v2_files.files->check_config_branch_reader(window()), Error::none);
    EXPECT_EQ(v2_files.files->config_branch_slot_reader(window()).error, Error::installation_pair);
    const auto manager = installed.path / "bin/sbk-edge-manager-config-lab";
    std::filesystem::rename(manager, installed.path / "old-manager");
    file_test::put(manager, "replacement");
    EXPECT_EQ(result.files->check_config_branch_reader(window()), Error::changed);
}
#ifdef SBK_EDGE_TEST_INSTALLED_REFERENCE_PUBLICATION
namespace publication = sbk::edge::rauc_config_installed_reference;
namespace install = sbk::edge::rauc_install_record;
using update::development::installed_slot_paths;
using update::development::load_installed_bootstrap;
using update::development::resolve_installed_slot_archive;

class InstalledReferencePublicationTest : public ManagerReaderFilesTest {
protected:
    file_test::TempRoot state, retained, other_component, other_retained;
    update::development::InstalledBootstrapResult trusted;
    sbk::edge::storage::ConfigInstalledSlot target;
    std::optional<update::development::InstalledSlotPaths> location;
    std::vector<update::ReleaseFileMapping> files;
    std::filesystem::path draft;

    void SetUp() override {
        if (::geteuid() != 0) { GTEST_SKIP() << "requires isolated UID 0 for Root publication fixtures"; }
        ManagerReaderFilesTest::SetUp();
        if (IsSkipped()) { return; }
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_TRUE(file_test::files(state.path));
        const auto input = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/update/installed-trust-v2.json";
        auto trust_doc = Json::parse(file_test::get(input));
        const auto encode_tool = [](const VerifierFile& file) { return Json{{"path",file.path.string()},{"sha256",hex(file.sha256)}}; };
        trust_doc["verifier"]["reader"] = encode_tool(verifier.reader);
        trust_doc["verifier"]["sandbox"] = encode_tool(verifier.sandbox);
        trust_doc["verifier"]["unsquashfs"] = encode_tool(verifier.unsquashfs);
        trust_doc["verifier"]["keyring"] = encode_tool(verifier.keyring);
        trust_doc["candidate_stage"] = staging.path.string();
        trust_doc["slots"][0]["record_root"] = trust_doc["slots"][1]["record_root"] = state.path.string();
        trust_doc["slots"][0]["retained_stage_root"] = other_retained.path.string();
        trust_doc["slots"][0]["component_root"] = other_component.path.string();
        trust_doc["slots"][1]["retained_stage_root"] = retained.path.string();
        trust_doc["slots"][1]["component_root"] = installed.path.string();
        const auto trust_path = state.path / "trust.json";
        file_test::put(trust_path, trust_doc.dump());
        trusted = load_installed_bootstrap(trust_path, window());
        ASSERT_TRUE(trusted.bootstrap);
        const auto job = hex(artifact->identity().job);
        target = {"rootfs-b",hex(signed_release->document().sha256()),1,job,job};
        location = installed_slot_paths(trusted.bootstrap->settings(), target);
        const auto model = capture();
        ASSERT_TRUE(location && model.files);
        files = model.files->reference().reference().files;
        draft = state.path / (location->record.path + ".pending");
    }
};

TEST_F(InstalledReferencePublicationTest, RetentionInventoryBindsPhysicalSlotsAndKeepsUnresolvedEntriesCharged) {
    namespace history = sbk::edge::rauc_config_retained_slots;
    ASSERT_TRUE(file_test::files(retained.path));
    ASSERT_TRUE(file_test::files(other_retained.path));
    const auto& trust = trusted.bootstrap->settings();
    ASSERT_NO_THROW(publication::prepare(*trusted.bootstrap, target, *signed_release, files, window()));
    const auto record_bytes = file_test::get(draft);
    const auto installed = state.path / location->record.path;
    std::filesystem::rename(draft, installed);
    const auto record_document = update::parse_installed_reference(record_bytes);
    ASSERT_TRUE(record_document.document);
    auto current = open_artifact_staging(location->stage_root, trust.staging, {}, StagingAccess::inspect);
    ASSERT_TRUE(current.store);
    const auto pinned = current.store->acquire(artifact->identity(), window());
    ASSERT_TRUE(pinned.artifact);
    const std::array selected{history::SelectedArchive{target, record_document.document->sha256(), pinned.artifact}};

    const sbk::edge::storage::ConfigInstalledSlot factory{"rootfs-a", target.release_sha256, 0, {}, {}};
    const auto factory_paths = installed_slot_paths(trust, factory);
    ASSERT_TRUE(factory_paths);
    ASSERT_TRUE(file_test::files(other_retained.path)->open_root(factory_paths->stage_root.filename().string(),
        sbk::edge::platform::FileRootMode::create).ok());
    auto factory_record = Json::parse(record_bytes);
    factory_record["slot"] = factory.slot;
    factory_record["install_generation"] = "0";
    factory_record["install_operation_id"] = factory_record["job_id"] = nullptr;
    const auto factory_file = state.path / factory_paths->record.path;
    file_test::put(factory_file, factory_record.dump());
    {
        auto stage = open_artifact_staging(factory_paths->stage_root, trust.staging);
        ASSERT_TRUE(stage.store);
        ASSERT_TRUE(stage.store->import_file(artifact->borrow_native_fd(), artifact->identity(), window()).artifact);
    }

    auto next = target;
    next.slot = factory.slot;
    ++next.generation;
    const auto next_paths = installed_slot_paths(trust, next);
    ASSERT_TRUE(next_paths);
    auto expected_draft = Json::parse(record_bytes);
    expected_draft["slot"] = next.slot;
    expected_draft["install_generation"] = "2";
    file_test::put(state.path / (next_paths->record.path + ".pending"), expected_draft.dump());

    auto orphan = target;
    orphan.generation = 9;
    const auto orphan_paths = installed_slot_paths(trust, orphan);
    ASSERT_TRUE(orphan_paths);
    ASSERT_TRUE(file_test::files(retained.path)->create_directory(orphan_paths->stage_root.filename().string()).ok());

    update::RootConfigPublicationRequest request;
    request.target.slot = target.slot;
    request.target.release_sha256 = target.release_sha256;
    request.target.install_generation = target.generation;
    request.target.install_operation_id = target.operation_id;
    request.target.job_id = target.job_id;
    update::RootConfigJobInventory metadata;
    metadata.jobs.push_back({"metadata-b", false, request, update::RootConfigJobPhase::committed, 0});
    update::RootJobRecordInventory records;
    records.jobs.push_back({"records-b", update::RootJobRecordScope{"records-b", *target.job_id, *target.operation_id,
        "A", "B", target.release_sha256, {}, target.generation, 0}, 0});
    NorBootPolicy boot;
    boot.slots = {{factory.slot, "A", "test-a"}, {target.slot, "B", "test-b"}};

    {
        history::Inventory scanned(trust, selected, metadata, records, boot, window());
        const auto& a = scanned.report().at("slots").at(0);
        const auto& b = scanned.report().at("slots").at(1);
        EXPECT_EQ(a.at("reference_root"), b.at("reference_root"));
        EXPECT_EQ(a.at("archives").at(0).at("archive_status"), "verified");
        EXPECT_EQ(a.at("archives").at(0).at("retention_reason"), "checkpoint_required");
        EXPECT_EQ(a.at("archives").at(1).at("retention_reason"), "pending");
        EXPECT_EQ(a.at("archives").at(1).at("archive_status"), "missing");
        EXPECT_EQ(b.at("archive_entries"), 2);
        const auto& in_use = b.at("archives").at(0);
        EXPECT_EQ(in_use.at("selected_verified"), true);
        EXPECT_EQ(in_use.at("metadata_reservations"), Json::array({"metadata-b"}));
        EXPECT_EQ(in_use.at("record_reservations"), Json::array({"records-b"}));
        EXPECT_EQ(b.at("archives").at(1).at("record_status"), "missing");
        EXPECT_EQ(b.at("archives").at(1).at("retention_reason"), "unresolved");
        EXPECT_NO_THROW(scanned.check(window()));
    }
    {
        auto held = open_artifact_staging(factory_paths->stage_root, trust.staging);
        ASSERT_TRUE(held.store);
        history::Inventory busy(trust, selected, metadata, records, boot, window());
        EXPECT_EQ(busy.report().at("slots").at(0).at("archives").at(0).at("archive_status"), "busy");
        EXPECT_NO_THROW(busy.check(window()));
        std::filesystem::rename(installed, state.path / "old-reference.json");
        file_test::put(installed, record_bytes);
        EXPECT_THROW(busy.check(window()), std::runtime_error);
    }
}

TEST_F(InstalledReferencePublicationTest, PendingReferenceAndRetainedArchiveSurviveRetryButRequireActualSlotForPublication) {
    ASSERT_TRUE(file_test::files(retained.path));
    const auto interrupted = state.path / (location->record.path + ".pending.tmp");
    file_test::put(interrupted,"incomplete");
    ASSERT_NO_THROW(publication::prepare(*trusted.bootstrap, target, *signed_release, files, window()));
    EXPECT_FALSE(std::filesystem::exists(interrupted));
    const auto saved = file_test::get(draft);
    EXPECT_FALSE(saved.empty());
    EXPECT_FALSE(resolve_installed_slot_archive(*trusted.bootstrap,target,update::InstallationRole::fallback,window()));
    ASSERT_NO_THROW(publication::prepare(*trusted.bootstrap, target, *signed_release, files, window()));
    EXPECT_EQ(file_test::get(draft),saved);
    {
        auto archive = open_artifact_staging(location->stage_root, trusted.bootstrap->settings().staging);
        ASSERT_TRUE(archive.store);
        const auto kept = archive.store->acquire(artifact->identity(), window());
        ASSERT_TRUE(kept.artifact);
        EXPECT_EQ(kept.artifact->identity(),artifact->identity());
    }

    const auto sha = [](char c) { return std::string(64,c); };
    const install::Intent intent{1,*target.job_id,target.release_sha256,"12345678-1234-1234-1234-123456789abc",install::Slot::a,install::Slot::b,
        install::small_slot_bytes,hex(artifact->identity().sha256),sha('1'),sha('2'),sha('3'),sha('4'),sha('5'),{sha('6'),sha('7'),2,0}};
    const install::Observation observation{intent.boot,intent.source,intent.image_bytes,intent.source_sha256,
        intent.candidate_sha256,intent.nor_before};
    auto receipt=install::make_receipt(install::encode_intent(intent),observation,true,false);
    ASSERT_TRUE(receipt);
    EXPECT_THROW(publication::publish(*trusted.bootstrap,target,intent,*receipt,{},window()),std::runtime_error);
    auto recovered=*receipt;
    recovered.recovered=true;
    EXPECT_THROW(publication::publish(*trusted.bootstrap,target,intent,recovered,{},window()),std::runtime_error);
    EXPECT_EQ(file_test::get(draft),saved);
    EXPECT_FALSE(std::filesystem::exists(state.path/location->record.path));

    ASSERT_TRUE(file_test::files(retained.path)->create_directory("retained-prior-generation").ok());
    auto overflow = target;
    ++overflow.generation;
    const auto extra = installed_slot_paths(trusted.bootstrap->settings(),overflow);
    ASSERT_TRUE(extra);
    try {
        publication::prepare(*trusted.bootstrap,overflow,*signed_release,files,window());
        ADD_FAILURE() << "retained quota admitted another generation";
    } catch (const std::runtime_error& error) {
        EXPECT_STREQ(error.what(),"COW retained archive capacity");
    }
    EXPECT_FALSE(std::filesystem::exists(extra->stage_root));
    EXPECT_FALSE(std::filesystem::exists(state.path/(extra->record.path+".pending")));
    EXPECT_EQ(file_test::get(draft),saved);
}

TEST_F(InstalledReferencePublicationTest, FullRetainedFilesystemCanRetrySameJobWithoutPublishingEarly) {
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct capabilities[_LINUX_CAPABILITY_U32S_3]{};
    ASSERT_EQ(::syscall(SYS_capget, &header, capabilities), 0);
    if (!(capabilities[0].effective & (1U << CAP_SYS_ADMIN))) {
        GTEST_SKIP() << "requires CAP_SYS_ADMIN inside an isolated mount namespace";
    }
    ASSERT_EXIT({
        ASSERT_EQ(::unshare(CLONE_NEWNS), 0);
        ASSERT_EQ(::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr), 0);
        ASSERT_EQ(::mount("tmpfs", retained.path.c_str(), "tmpfs", MS_NODEV | MS_NOSUID, "size=128k,mode=0700"), 0);
        // Mount namespace change invalidates the original protected policy pin.
        const auto fresh = load_installed_bootstrap(state.path / "trust.json", window());
        ASSERT_TRUE(fresh.bootstrap);
        ASSERT_TRUE(file_test::files(retained.path));
        const auto pressure = retained.path / "pressure";
        const int fd = ::open(pressure.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        ASSERT_GE(fd, 0);
        struct statvfs space{};
        ASSERT_EQ(::fstatvfs(fd, &space), 0);
        const auto free_bytes = static_cast<off_t>(space.f_bavail * space.f_frsize);
        ASSERT_GT(free_bytes, 0);
        ASSERT_EQ(::posix_fallocate(fd, 0, free_bytes), 0);
        ASSERT_EQ(::pwrite(fd, "x", 1, free_bytes), -1);
        ASSERT_EQ(errno, ENOSPC);
        ASSERT_EQ(::close(fd), 0);

        ASSERT_THROW(publication::prepare(*fresh.bootstrap,target,*signed_release,files,window()),std::runtime_error);
        ASSERT_FALSE(std::filesystem::exists(draft));
        ASSERT_FALSE(std::filesystem::exists(state.path/location->record.path));
        ASSERT_FALSE(std::filesystem::exists(location->stage_root / "ready"));
        struct stat before{};
        ASSERT_EQ(::stat(location->stage_root.c_str(), &before), 0);
        ASSERT_TRUE(std::filesystem::remove(pressure));

        ASSERT_NO_THROW(publication::prepare(*fresh.bootstrap,target,*signed_release,files,window()));
        struct stat after{};
        ASSERT_EQ(::stat(location->stage_root.c_str(), &after), 0);
        ASSERT_EQ(before.st_dev, after.st_dev);
        ASSERT_EQ(before.st_ino, after.st_ino);
        ASSERT_TRUE(std::filesystem::exists(draft));
        ASSERT_FALSE(std::filesystem::exists(state.path/location->record.path));
        auto archive = open_artifact_staging(location->stage_root, fresh.bootstrap->settings().staging);
        ASSERT_TRUE(archive.store);
        ASSERT_TRUE(archive.store->acquire(artifact->identity(), window()).artifact);
        ::_exit(0);
    }, ::testing::ExitedWithCode(0), "");
}

TEST(InstalledReferenceFileCommit, RestartAfterRenameOrSyncFaultKeepsOriginalPublishedInode) {
    namespace publication = sbk::edge::rauc_config_installed_reference;
    constexpr std::string_view published = "installed.json";
    constexpr std::string_view pending = "installed.json.pending";
    FixtureClock clock;
    const update::UpdateWindow window{clock, {1000,1100}, 10000, 5, {}};
    const auto bytes = file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT)/"tests/fixtures/update/installed-reference-v2.json");
    struct Cut { std::string_view method; bool after; };
    for (const auto cut : {Cut{"replace",true},Cut{"sync",false}}) {
        SCOPED_TRACE(cut.method);
        file_test::TempRoot root;
        auto faults = std::make_shared<file_test::FaultControl>();
        bool hit = false;
        struct stat prior{};
        {
            file_test::FaultFiles owner(file_test::files(root.path),faults);
            ASSERT_TRUE(owner.write_new(pending,bytes).ok());
            ASSERT_EQ(::stat((root.path/pending).c_str(),&prior),0);
            faults->fault = [&](auto method,auto,bool after) -> std::optional<platform::FileError> {
                if (!hit && method==cut.method && after==cut.after) { hit=true; return platform::FileError::io; }
                return {};
            };
            EXPECT_THROW(publication::detail::commit_reference_file(owner,published,pending,bytes,window),std::runtime_error);
        }
        ASSERT_TRUE(hit);
        EXPECT_FALSE(std::filesystem::exists(root.path/pending));
        EXPECT_EQ(file_test::get(root.path/published),bytes);

        faults->fault = {};
        faults->mutations = 0;
        unsigned synced = 0;
        faults->observe = [&](auto method,auto,bool after) { if (method=="sync" && after) { ++synced; } };
        auto opened = open_existing_durable_files(root.path);
        ASSERT_TRUE(opened.ok() && opened.files);
        file_test::FaultFiles restarted(std::move(opened.files),faults);
        EXPECT_NO_THROW(publication::detail::commit_reference_file(restarted,published,pending,bytes,window));
        EXPECT_EQ(faults->mutations,0U);
        EXPECT_EQ(synced,1U);
        struct stat actual{};
        ASSERT_EQ(::stat((root.path/published).c_str(),&actual),0);
        EXPECT_EQ(actual.st_dev,prior.st_dev);
        EXPECT_EQ(actual.st_ino,prior.st_ino);
        EXPECT_EQ(file_test::get(root.path/published),bytes);
    }
}

TEST(InstalledReferenceFileCommit, ChangedDraftAndConflictingFinalAreNeverPublishedOver) {
    namespace publication = sbk::edge::rauc_config_installed_reference;
    constexpr std::string_view published = "installed.json";
    constexpr std::string_view pending = "installed.json.pending";
    FixtureClock clock;
    const update::UpdateWindow window{clock, {1000,1100}, 10000, 5, {}};
    file_test::TempRoot root;
    auto faults = std::make_shared<file_test::FaultControl>();
    file_test::FaultFiles owner(file_test::files(root.path),faults);
    ASSERT_TRUE(owner.write_new(pending,"changed draft").ok());
    faults->mutations = 0;
    EXPECT_THROW(publication::detail::commit_reference_file(owner,published,pending,"verified",window),std::runtime_error);
    EXPECT_EQ(faults->mutations,0U);
    EXPECT_FALSE(std::filesystem::exists(root.path/published));
    EXPECT_EQ(file_test::get(root.path/pending),"changed draft");

    ASSERT_TRUE(owner.write_new(published,"other record").ok());
    faults->mutations = 0;
    EXPECT_THROW(publication::detail::commit_reference_file(owner,published,pending,"verified",window),std::runtime_error);
    EXPECT_EQ(faults->mutations,0U);
    EXPECT_EQ(file_test::get(root.path/published),"other record");
    EXPECT_EQ(file_test::get(root.path/pending),"changed draft");
}

TEST(InstalledReferenceFileCommit, WindowClosedByFinalDraftReadLeavesNoPublishedRecord) {
    namespace publication = sbk::edge::rauc_config_installed_reference;
    constexpr std::string_view published = "installed.json";
    constexpr std::string_view pending = "installed.json.pending";
    FixtureClock clock;
    const update::UpdateWindow window{clock, {1000,1100}, 1500, 5, {}};
    file_test::TempRoot root;
    auto faults = std::make_shared<file_test::FaultControl>();
    file_test::FaultFiles owner(file_test::files(root.path),faults);
    ASSERT_TRUE(owner.write_new(pending,"verified").ok());
    faults->mutations = 0;
    faults->observe = [&](auto method,auto path,bool after) {
        if (method=="read" && path==pending && after) { clock.value = {1500,1600}; }
    };
    EXPECT_THROW(publication::detail::commit_reference_file(owner,published,pending,"verified",window),std::runtime_error);
    EXPECT_EQ(faults->mutations,0U);
    EXPECT_FALSE(std::filesystem::exists(root.path/published));
    EXPECT_EQ(file_test::get(root.path/pending),"verified");
}
#endif
TEST_F(ReleaseFilesTest, ProtectedPolicyKeepsDeclaredRequirementsSeparateFromCapabilities) {
    const auto result = load_platform_deployment({installed.path, "platform.json", static_cast<std::uint32_t>(::geteuid())}, window());
    ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.platform);
    EXPECT_EQ(result.platform->document().settings().minimum_memtotal_kib, 196608U);
    EXPECT_EQ(result.platform->check(window()), Error::none);
    file_test::put(installed.path / "platform.json", "{}"); EXPECT_NE(result.platform->check(window()), Error::none);
}
TEST_F(ReleaseFilesTest, PlainParsedReferenceCannotReplaceALiveSignatureView) {
    EXPECT_EQ(verify_release_files(policy, {}, window()).error, Error::signature_unavailable);
}
TEST_F(ReleaseFilesTest, CurrentFallbackRoleCannotBeRelabelledByCallerOrRecord) {
    policy.expected_role = update::InstallationRole::fallback; EXPECT_EQ(capture().error, Error::manifest_mismatch);
    record["role"] = "fallback"; write_record(); EXPECT_EQ(capture().error, Error::none);
}
TEST_F(ReleaseFilesTest, ProtectedRecordMustMatchBothSignedManifestAndActualBundle) {
    record["manifest_sha256"] = std::string(64, 'a'); write_record(); EXPECT_EQ(capture().error, Error::manifest_mismatch);
    record["manifest_sha256"] = hex(signed_release->document().sha256()); record["bundle_sha256"] = std::string(64, 'b'); write_record();
    EXPECT_EQ(capture().error, Error::bundle_mismatch);
}
TEST_F(ReleaseFilesTest, SignedReleaseIdCannotBeSubstitutedEvenWithTheRightDigest) {
    record["release_id"] = "other-release"; write_record(); EXPECT_EQ(capture().error, Error::manifest_mismatch);
}
TEST_F(ReleaseFilesTest, MissingOrExtraComponentCannotYieldPartialFileProof) {
    const auto complete = record; record["components"].erase(0); write_record(); EXPECT_EQ(capture().error, Error::component_set);
    record = complete; record["components"].push_back({{"id", "foreign"}, {"path", "bin/foreign"}}); write_record(); EXPECT_EQ(capture().error, Error::component_set);
}
TEST_F(ReleaseFilesTest, ActualContentMismatchCannotUseManifestHashAsAFileProof) {
    file_test::put(first_file, "wrong content"); EXPECT_EQ(capture().error, Error::component_hash);
}
TEST_F(ReleaseFilesTest, MissingFileCannotBeReplacedWithCachedMetadata) {
    ASSERT_TRUE(std::filesystem::remove(first_file)); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, ComponentAndRecordSymlinksAreNeverFollowed) {
    const auto saved = source.path / "component"; std::filesystem::rename(first_file, saved); std::filesystem::create_symlink(saved, first_file);
    EXPECT_EQ(capture().error, Error::unsafe); std::filesystem::remove(first_file); std::filesystem::rename(saved, first_file);
    const auto record_file = installed.path / "record.json"; std::filesystem::rename(record_file, source.path / "record");
    std::filesystem::create_symlink(source.path / "record", record_file); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, IntermediateDirectorySymlinkCannotAliasAnInstalledTree) {
    std::filesystem::rename(installed.path / "bin", source.path / "bin"); std::filesystem::create_directory_symlink(source.path / "bin", installed.path / "bin");
    EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, HardlinksAndUnsafePermissionsAreRejected) {
    std::filesystem::create_hard_link(first_file, source.path / "link"); EXPECT_EQ(capture().error, Error::unsafe);
    std::filesystem::remove(source.path / "link"); ASSERT_EQ(::chmod(first_file.c_str(), 0660), 0); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, WrongAuthorityAndWritableRootAreNotProtectedBootstrap) {
    policy.record.authority_uid = static_cast<std::uint32_t>(::geteuid()) + 1; EXPECT_EQ(capture().error, Error::unsafe);
    policy.record.authority_uid = static_cast<std::uint32_t>(::geteuid()); ASSERT_EQ(::chmod(installed.path.c_str(), 0770), 0); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, FifoRecordIsRejectedWithoutReadingOrWaiting) {
    ASSERT_TRUE(std::filesystem::remove(installed.path / "record.json")); ASSERT_EQ(::mkfifo((installed.path / "record.json").c_str(), 0600), 0);
    EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, PathsCannotEscapeTrustedRootOrUseEmbeddedNul) {
    policy.record.path = "../record.json"; EXPECT_EQ(capture().error, Error::invalid_policy);
    policy.record.path = std::string("record.json\0alias", 17); EXPECT_EQ(capture().error, Error::invalid_policy);
    policy.record.path = "record.json"; policy.record.root /= ".."; EXPECT_EQ(capture().error, Error::invalid_policy);
}
TEST_F(ReleaseFilesTest, RecordAndComponentChangesInvalidateAndFenceExistingView) {
    const auto result = capture(); ASSERT_TRUE(result.files);
    const auto bytes = file_test::get(first_file); file_test::put(first_file, bytes + " ");
    EXPECT_EQ(result.files->check(window()), Error::changed); file_test::put(first_file, bytes);
    EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(ReleaseFilesTest, ReplacedRecordCannotReuseThePinnedOldDescriptor) {
    const auto result = capture(); ASSERT_TRUE(result.files); std::filesystem::rename(installed.path / "record.json", installed.path / "old.json"); write_record();
    EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(ReleaseFilesTest, ReplacedParentDirectoryCannotKeepOldFilePinsAuthoritative) {
    const auto result = capture(); ASSERT_TRUE(result.files);
    std::filesystem::rename(installed.path / "bin", installed.path / "old-bin");
    ASSERT_TRUE(std::filesystem::create_directory(installed.path / "bin")); ASSERT_EQ(::chmod((installed.path / "bin").c_str(), 0700), 0);
    EXPECT_NE(result.files->check(window()), Error::none);
}
TEST_F(ReleaseFilesTest, ReplacedGrandparentIsRejectedEvenWhenLeafMetadataIsUnchanged) {
    const auto parent = installed.path / "release";
    ASSERT_TRUE(std::filesystem::create_directory(parent)); ASSERT_EQ(::chmod(parent.c_str(), 0700), 0);
    std::filesystem::rename(installed.path / "bin", parent / "bin");
    for (auto& component : record["components"]) { component["path"] = "release/" + component["path"].get<std::string>(); }
    write_record(); const auto leaf = parent / "bin" / first_file.filename();
    const auto result = capture(); ASSERT_TRUE(result.files);
    struct stat before{}, after{}; ASSERT_EQ(::stat(leaf.c_str(), &before), 0);
    std::filesystem::rename(parent, installed.path / "old-release");
    ASSERT_TRUE(std::filesystem::create_directory(parent)); ASSERT_EQ(::chmod(parent.c_str(), 0700), 0);
    std::filesystem::rename(installed.path / "old-release/bin", parent / "bin");
    ASSERT_EQ(::stat(leaf.c_str(), &after), 0);
    ASSERT_EQ(before.st_ino, after.st_ino); ASSERT_EQ(before.st_dev, after.st_dev);
    ASSERT_EQ(before.st_mtim.tv_sec, after.st_mtim.tv_sec); ASSERT_EQ(before.st_mtim.tv_nsec, after.st_mtim.tv_nsec);
    ASSERT_EQ(before.st_ctim.tv_sec, after.st_ctim.tv_sec); ASSERT_EQ(before.st_ctim.tv_nsec, after.st_ctim.tv_nsec);
    EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(ReleaseFilesTest, OriginalCancellationAndExpiryCannotBeRenewedByNewWindows) {
    const auto result = capture(); ASSERT_TRUE(result.files); clock.value = {1500, 1600};
    update::UpdateWindow renewed{clock, clock.value, 20000, 5, {}}; EXPECT_EQ(result.files->check(renewed), Error::window_closed);
    clock.value = {1000, 1100}; EXPECT_EQ(result.files->check(window()), Error::window_closed);
}
TEST_F(ReleaseFilesTest, StopOrSuspendDuringCaptureNeverCreatesAView) {
    stop.request_stop(); EXPECT_EQ(capture().error, Error::window_closed);
    stop = {}; clock.value.boottime_ms += 10; EXPECT_EQ(capture().error, Error::window_closed);
}
TEST_F(ReleaseFilesTest, ExistingViewKeepsOriginalStopAndSignatureInputsLive) {
    auto result = capture(); ASSERT_TRUE(result.files); stop.request_stop();
    update::UpdateWindow renewed{clock, clock.value, 20000, 5, {}}; EXPECT_EQ(result.files->check(renewed), Error::window_closed);
}
TEST_F(ReleaseFilesTest, ChangedVerifierInputInvalidatesFileProofToo) {
    const auto result = capture(); ASSERT_TRUE(result.files); file_test::put(source.path / "key", "replaced");
    EXPECT_EQ(result.files->check(window()), Error::signature_unavailable);
}
TEST_F(ReleaseFilesTest, ComponentAndAggregateByteBudgetsAreEnforcedBeforeHashing) {
    policy.maximum_component_bytes = 16; policy.maximum_total_bytes = 32; EXPECT_EQ(capture().error, Error::limit);
    policy.maximum_component_bytes = 128 * 1024; policy.maximum_total_bytes = 128 * 1024; EXPECT_EQ(capture().error, Error::limit);
    policy.maximum_component_bytes = 0; EXPECT_EQ(capture().error, Error::invalid_policy);
}
TEST_F(ReleaseFilesTest, ViewRetainsSignedStagingPinAfterCallersReleaseTheirReferences) {
    const auto id = artifact->identity(); auto result = capture(); ASSERT_TRUE(result.files);
    signed_release.reset(); artifact.reset(); EXPECT_EQ(store->discard(id, window()), StagingError::busy);
    result.files.reset(); EXPECT_EQ(store->discard(id, window()), StagingError::none);
}
TEST_F(ReleaseFilesTest, MidCaptureCancellationDoesNotPublishFilesOrRenewOriginalSignatureView) {
    unsigned calls = 0;
    clock.hook = [&] { if (++calls == 10) { stop.request_stop(); } };
    EXPECT_NE(capture().error, Error::none); EXPECT_GE(calls, 10U);
    clock.hook = {}; stop = {};
    EXPECT_EQ(capture().error, Error::signature_unavailable);
}
TEST_F(ReleaseFilesTest, ClockRegressionInvalidatesAnExistingView) {
    const auto result = capture(); ASSERT_TRUE(result.files);
    clock.value = {999, 1099}; EXPECT_EQ(result.files->check(window()), Error::window_closed);
}
TEST_F(ReleaseFilesTest, ViewCannotSwitchToAnUnrelatedClockSource) {
    const auto result = capture(); ASSERT_TRUE(result.files); FixtureClock other;
    const update::UpdateWindow different{other, other.value, 10000, 5, {}};
    EXPECT_EQ(result.files->check(different), Error::window_closed);
}
TEST_F(ReleaseFilesTest, FileIdentityMatchingDoesNotAuthenticateACallerSuppliedProcessStamp) {
    const auto result = capture(); ASSERT_TRUE(result.files); struct stat stamp{}; ASSERT_EQ(::stat(first_file.c_str(), &stamp), 0);
    ExecutableFileIdentity identity{stamp.st_dev, stamp.st_ino, static_cast<std::uint64_t>(stamp.st_size), stamp.st_uid, stamp.st_gid,
        stamp.st_mode, static_cast<std::uint32_t>(stamp.st_nlink), stamp.st_mtim.tv_sec, stamp.st_ctim.tv_sec,
        static_cast<std::uint32_t>(stamp.st_mtim.tv_nsec), static_cast<std::uint32_t>(stamp.st_ctim.tv_nsec)};
    const auto component = first_file.filename().string(); EXPECT_EQ(result.files->match_executable(component, identity, window()), Error::none);
    ++identity.inode; EXPECT_EQ(result.files->match_executable(component, identity, window()), Error::process_identity_mismatch);
    EXPECT_EQ(result.files->match_executable("absent", identity, window()), Error::component_set);
    EXPECT_EQ(result.files->check(window()), Error::none);
}
class InstalledPairTest : public ReleaseFilesTest {
protected:
    file_test::TempRoot fallback_root;
    ReleaseFilesPolicy fallback_policy;
    void copy_fallback() {
        std::filesystem::create_directory(fallback_root.path / "bin");
        if (::chmod((fallback_root.path / "bin").c_str(), 0700)) { throw std::runtime_error("fixture mode"); }
        for (const auto& item : record["components"]) {
            const auto path = item["path"].get<std::string>(); file_test::put(fallback_root.path / path, file_test::get(installed.path / path));
        }
        auto value = record; value["role"] = "fallback"; value["slot"] = "rootfs-b";
        file_test::put(fallback_root.path / "record.json", value.dump());
    }
    void SetUp() override {
        ReleaseFilesTest::SetUp(); ASSERT_FALSE(HasFatalFailure()); copy_fallback();
        fallback_policy = policy; fallback_policy.record.root = fallback_root.path;
        fallback_policy.expected_role = update::InstallationRole::fallback;
    }
    InstalledPairResult pair() { return verify_installed_pair(policy, signed_release, fallback_policy, signed_release, window()); }
    bool fallback_open() {
        for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
            std::error_code error;
            if (std::filesystem::read_symlink(entry.path(), error) == fallback_root.path && !error) { return true; }
        }
        return false;
    }
    void enable_storage_declarations() {
        const auto previous = artifact->identity(); signed_release.reset(); artifact.reset();
        if (store->discard(previous, window()) != StagingError::none) { throw std::runtime_error("fixture discard"); }
        manifest = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/update/release-storage-v1.json"));
        record["components"] = Json::array();
        for (auto& component : manifest["components"]) {
            const auto id = component["id"].get<std::string>(), bytes = id + std::string(65553, 'x');
            component["sha256"] = hex(hash(bytes)); file_test::put(installed.path / "bin" / id, bytes);
            record["components"].push_back({{"id", id}, {"path", "bin/" + id}});
        }
        const auto bytes = manifest.dump(); file_test::put(source.path / "storage-input", bytes);
        const int fd = ::open((source.path / "storage-input").c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) { throw std::runtime_error("fixture input"); }
        auto staged = store->import_file(fd, {{2}, hash(bytes), bytes.size()}, window()); (void)::close(fd);
        if (!staged.artifact) { throw std::runtime_error("fixture staging " + std::to_string(static_cast<int>(staged.error))); }
        auto verified = LinuxReleaseVerifier(verifier).verify(staged.artifact, window());
        if (!verified.release) { throw std::runtime_error("fixture verifier"); }
        artifact = std::move(staged.artifact); signed_release = std::move(verified.release);
        record["release_id"] = manifest["release_id"]; record["manifest_sha256"] = hex(signed_release->document().sha256());
        record["bundle_sha256"] = hex(artifact->identity().sha256); write_record(); copy_fallback();
    }
};
TEST_F(InstalledPairTest, BothTreesRetainExactSignedContentAndDistinctRoles) {
    const auto result = pair(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.pair);
    EXPECT_EQ(result.pair->current().reference().reference().role, update::InstallationRole::current);
    EXPECT_EQ(result.pair->fallback().reference().reference().role, update::InstallationRole::fallback);
    EXPECT_EQ(result.pair->valid_until_ms(), 1500); EXPECT_EQ(result.pair->check(window()), Error::none);
    const auto id = artifact->identity(); signed_release.reset(); artifact.reset();
    EXPECT_EQ(store->discard(id, window()), StagingError::busy);
}
TEST_F(InstalledPairTest, FreshnessBeginsAfterBothTreesComplete) {
    bool changed = false;
    clock.hook = [&] { if (!changed && fallback_open()) { changed = true; clock.value = {1600, 1700}; } };
    const auto result = pair(); ASSERT_TRUE(changed); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.pair);
    EXPECT_EQ(result.pair->current().sampled(), clock.value); EXPECT_EQ(result.pair->fallback().sampled(), clock.value);
    EXPECT_EQ(result.pair->valid_until_ms(), 2100);
    clock.hook = {}; clock.value = {2100, 2200}; EXPECT_EQ(result.pair->check(window()), Error::window_closed);
}
TEST_F(InstalledPairTest, ChangingCurrentDuringFallbackHashNeverPublishesAPartialPair) {
    bool changed = false;
    clock.hook = [&] { if (!changed && fallback_open()) { changed = true; file_test::put(installed.path / "record.json", "{}"); } };
    const auto result = pair(); ASSERT_TRUE(changed); EXPECT_EQ(result.error, Error::changed); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, CancelDuringSecondTreeKeepsOriginalWindowClosed) {
    bool stopped = false;
    clock.hook = [&] { if (!stopped && fallback_open()) { stopped = true; stop.request_stop(); } };
    const auto result = pair(); ASSERT_TRUE(stopped); EXPECT_EQ(result.error, Error::window_closed); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, OriginalDeadlineStillBoundsTheEntirePairCapture) {
    bool changed = false;
    clock.hook = [&] { if (!changed && fallback_open()) { changed = true; clock.value = {10000, 10100}; } };
    const auto result = pair(); ASSERT_TRUE(changed); EXPECT_EQ(result.error, Error::window_closed); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, MissingOrChangedFallbackCannotYieldCurrentOnlySuccess) {
    ASSERT_TRUE(std::filesystem::remove(fallback_root.path / "bin" / first_file.filename()));
    const auto result = pair(); EXPECT_NE(result.error, Error::none); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, SlotLabelsAndRolesMustBeDistinct) {
    fallback_policy.expected_role = update::InstallationRole::current; EXPECT_EQ(pair().error, Error::installation_pair);
    fallback_policy.expected_role = update::InstallationRole::fallback;
    auto value = record; value["role"] = "fallback"; file_test::put(fallback_root.path / "record.json", value.dump());
    EXPECT_EQ(pair().error, Error::installation_pair);
}
TEST_F(InstalledPairTest, TwoRecordNamesCannotTurnOneRootIntoTwoInstalledSlots) {
    auto value = record; value["role"] = "fallback"; value["slot"] = "rootfs-b";
    file_test::put(installed.path / "fallback.json", value.dump());
    fallback_policy.record.root = installed.path; fallback_policy.record.path = "fallback.json";
    const auto result = pair(); EXPECT_EQ(result.error, Error::installation_pair); EXPECT_FALSE(result.pair);
}
class InstalledSlotPairTest : public InstalledPairTest {
protected:
    file_test::TempRoot state;
    Json slot_reference;
    void SetUp() override {
        InstalledPairTest::SetUp();
        ASSERT_FALSE(HasFatalFailure());
        slot_reference = v2_reference();
        file_test::put(state.path / "slot-a.json", slot_reference.dump());
        auto other = slot_reference;
        other["slot"] = "rootfs-b";
        file_test::put(state.path / "slot-b.json", other.dump());
        policy.installed_slot = InstalledSlotFilesPolicy{installed.path, "rootfs-a", signed_release->document().sha256(), {}};
        fallback_policy.installed_slot = InstalledSlotFilesPolicy{fallback_root.path, "rootfs-b", signed_release->document().sha256(), {}};
        policy.record.root = fallback_policy.record.root = state.path;
        policy.record.path = "slot-a.json";
        fallback_policy.record.path = "slot-b.json";
    }
};
TEST_F(InstalledSlotPairTest, SharedStateAndIndependentTreesCanReverseRolesWithoutRewritingRecords) {
    const auto original = pair();
    ASSERT_TRUE(original.pair);
    EXPECT_FALSE(original.pair->current().reference().reference().role);
    EXPECT_EQ(original.pair->current().role(), update::InstallationRole::current);
    auto reversed_current = fallback_policy;
    auto reversed_fallback = policy;
    reversed_current.expected_role = update::InstallationRole::current;
    reversed_fallback.expected_role = update::InstallationRole::fallback;
    const auto reversed = verify_installed_pair(reversed_current, signed_release, reversed_fallback, signed_release, window());
    ASSERT_TRUE(reversed.pair);
    EXPECT_EQ(reversed.pair->current().reference().sha256(), original.pair->fallback().reference().sha256());
    EXPECT_EQ(reversed.pair->fallback().reference().sha256(), original.pair->current().reference().sha256());
    EXPECT_EQ(reversed.pair->current().role(), update::InstallationRole::current);
    EXPECT_EQ(reversed.pair->fallback().role(), update::InstallationRole::fallback);
    EXPECT_EQ(reversed.pair->check(window()), Error::none);
}
TEST_F(InstalledSlotPairTest, RecaptureAfterPairExpiryKeepsTheOriginalWindowAndExactSlots) {
    const auto original_window = window();
    const auto original = pair();
    ASSERT_TRUE(original.pair);
    clock.value = {1600, 1700};
    ASSERT_TRUE(original_window.live());
    EXPECT_EQ(original.pair->check(original_window), Error::window_closed);
    const auto fresh = verify_installed_pair(policy, signed_release, fallback_policy, signed_release, original_window);
    ASSERT_EQ(fresh.error, Error::none);
    ASSERT_TRUE(fresh.pair);
    EXPECT_EQ(fresh.pair->current().reference().sha256(), original.pair->current().reference().sha256());
    EXPECT_EQ(fresh.pair->fallback().reference().sha256(), original.pair->fallback().reference().sha256());
    EXPECT_EQ(fresh.pair->check(original_window), Error::none);
    stop.request_stop();
    EXPECT_EQ(fresh.pair->check(original_window), Error::window_closed);
}
TEST_F(InstalledSlotPairTest, RecapturingTheSameReferenceBytesDoesNotAuthorizeAReplacementInode) {
    const auto operation=window();
    const auto original=pair();
    ASSERT_TRUE(original.pair);
    const auto fallback_pin=read_pinned_configuration(fallback_policy.record,operation);
    ASSERT_TRUE(fallback_pin.configuration);
    clock.value={1600,1700};
    ASSERT_TRUE(operation.live());
    EXPECT_EQ(original.pair->check(operation),Error::window_closed);

    const auto path=state.path/fallback_policy.record.path;
    const auto replacement=state.path/"replacement.json";
    file_test::put(replacement,file_test::get(path));
    std::filesystem::rename(replacement,path);
    const auto fresh=verify_installed_pair(policy,signed_release,fallback_policy,signed_release,operation);
    ASSERT_TRUE(fresh.pair);
    EXPECT_EQ(fresh.pair->fallback().reference().sha256(),original.pair->fallback().reference().sha256());
    EXPECT_EQ(fallback_pin.configuration->check(operation),Error::changed);
    EXPECT_EQ(original.pair->check(operation),Error::window_closed);
}
TEST_F(InstalledSlotPairTest, WrongPhysicalIdentityAndVersionCannotProduceProof) {
    auto wrong = policy;
    wrong.installed_slot->slot = "rootfs-b";
    EXPECT_EQ(verify_release_files(wrong, signed_release, window()).error, Error::installation_pair);
    wrong = policy;
    wrong.installed_slot->manifest[0] ^= 1;
    EXPECT_EQ(verify_release_files(wrong, signed_release, window()).error, Error::installation_pair);
    wrong = policy;
    wrong.installed_slot->lineage = {1, update::Identity{1}, update::Identity{2}};
    EXPECT_EQ(verify_release_files(wrong, signed_release, window()).error, Error::installation_pair);
    wrong = policy;
    wrong.installed_slot.reset();
    EXPECT_EQ(verify_release_files(wrong, signed_release, window()).error, Error::invalid_policy);
    wrong = policy;
    wrong.record = {installed.path, "record.json", policy.record.authority_uid};
    wrong.installed_slot->component_root = fallback_root.path;
    EXPECT_EQ(verify_release_files(wrong, signed_release, window()).error, Error::invalid_policy);

    auto changed = slot_reference;
    changed["archive_job"] = file_test::identifier(42);
    file_test::put(state.path / policy.record.path, changed.dump());
    EXPECT_EQ(capture().error, Error::bundle_mismatch);
    changed = slot_reference;
    changed["bundle_bytes"] = "1";
    file_test::put(state.path / policy.record.path, changed.dump());
    EXPECT_EQ(capture().error, Error::bundle_mismatch);
}
TEST_F(InstalledSlotPairTest, ExactReferenceBytesMustSurviveArchiveResolution) {
    const auto resolved = capture();
    ASSERT_TRUE(resolved.files);
    policy.installed_slot->record_sha256 = resolved.files->reference().sha256();
    EXPECT_EQ(capture().error, Error::none);
    file_test::put(state.path / policy.record.path, slot_reference.dump(2));
    EXPECT_EQ(capture().error, Error::changed);
}
TEST_F(InstalledSlotPairTest, SameTreeAndRedirectedRootsAreRejectedEvenWithDistinctDocuments) {
    fallback_policy.installed_slot->component_root = installed.path;
    EXPECT_EQ(pair().error, Error::installation_pair);
    std::filesystem::create_directory_symlink(installed.path, state.path / "redirect");
    policy.installed_slot->component_root = state.path / "redirect";
    EXPECT_EQ(capture().error, Error::unsafe);
    policy.installed_slot->component_root = installed.path;
    std::filesystem::create_symlink(state.path / policy.record.path, state.path / "record-link");
    policy.record.path = "record-link";
    EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(InstalledSlotPairTest, BindMountOfIdenticalBytesCannotStandInForSlotFiles) {
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct capabilities[_LINUX_CAPABILITY_U32S_3]{};
    ASSERT_EQ(::syscall(SYS_capget, &header, capabilities), 0);
    if (!(capabilities[0].effective & (1U << CAP_SYS_ADMIN))) {
        GTEST_SKIP() << "requires CAP_SYS_ADMIN inside an isolated mount namespace";
    }
    ASSERT_EXIT({
        ASSERT_EQ(::unshare(CLONE_NEWNS), 0);
        ASSERT_EQ(::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr), 0);
        const auto before = capture();
        ASSERT_TRUE(before.files);
        const auto nested = installed.path / "bin";
        ASSERT_EQ(::mount(nested.c_str(), nested.c_str(), nullptr, MS_BIND, nullptr), 0);
        ASSERT_EQ(capture().error, Error::unsafe);
        ASSERT_NE(before.files->check(window()), Error::none);
        ASSERT_EQ(::umount(nested.c_str()), 0);
        ASSERT_NE(before.files->check(window()), Error::none);
        ASSERT_TRUE(capture().files);

        ASSERT_EQ(::mount(installed.path.c_str(), fallback_root.path.c_str(), nullptr, MS_BIND, nullptr), 0);
        ASSERT_EQ(pair().error, Error::installation_pair);
        ::_exit(0);
    }, ::testing::ExitedWithCode(0), "");
}
TEST_F(InstalledSlotPairTest, ReplacingEitherPinnedRootPermanentlyFencesTheProof) {
    const auto first = capture();
    const auto second = capture();
    ASSERT_TRUE(first.files && second.files);
    const auto state_old = source.path / "old-state";
    std::filesystem::rename(state.path, state_old);
    std::filesystem::create_directory(state.path);
    file_test::put(state.path / policy.record.path, slot_reference.dump());
    EXPECT_EQ(first.files->check(window()), Error::changed);
    std::filesystem::remove_all(state.path);
    std::filesystem::rename(state_old, state.path);
    const auto components_old = source.path / "old-components";
    std::filesystem::rename(installed.path, components_old);
    std::filesystem::create_directory(installed.path);
    EXPECT_EQ(second.files->check(window()), Error::changed);
    EXPECT_EQ(first.files->check(window()), Error::changed);
}
TEST_F(InstalledPairTest, AnyMemberFailurePermanentlyFencesThePair) {
    const auto result = pair(); ASSERT_TRUE(result.pair);
    const auto path = fallback_root.path / "bin" / first_file.filename(); const auto bytes = file_test::get(path);
    file_test::put(path, "changed"); EXPECT_EQ(result.pair->check(window()), Error::changed);
    file_test::put(path, bytes); EXPECT_EQ(result.pair->check(window()), Error::changed);
}
TEST_F(InstalledPairTest, AssessmentUsesProtectedRequiredOwnersAndKeepsUnknownForMissingSources) {
    enable_storage_declarations(); const auto result = pair(); ASSERT_TRUE(result.pair);
    const auto platform = load_platform_deployment({installed.path, "platform.json", policy.record.authority_uid}, window()); ASSERT_TRUE(platform.platform);
    const std::array<update::OwnerStorageRequirement, 1> partial{{{"manager.site", "manager", "sbk.edge.site", 1, {{"sbk.config.store", 3}}}}};
    const std::array<update::StartupConfigRequirement, 1> startup{{{"manager", "sbk.manager.run-config", 2}}};
    const auto assessed = assess_installed_storage(*platform.platform, *result.pair, *signed_release, partial, startup, window());
    ASSERT_EQ(assessed.error, Error::none); ASSERT_TRUE(assessed.readers);
    EXPECT_EQ(assessed.readers->decision, update::StorageReaderDecision::unknown);
}
TEST_F(InstalledPairTest, ChangedProtectedPolicyCannotReuseAnAssessment) {
    const auto result = pair(); ASSERT_TRUE(result.pair);
    const auto platform = load_platform_deployment({installed.path, "platform.json", policy.record.authority_uid}, window()); ASSERT_TRUE(platform.platform);
    file_test::put(installed.path / "platform.json", "{}");
    const auto assessed = assess_installed_storage(*platform.platform, *result.pair, *signed_release, {}, {}, window());
    EXPECT_EQ(assessed.error, Error::changed); EXPECT_FALSE(assessed.readers);
}
}  // namespace
}  // namespace sbk::edge::platform::linux
