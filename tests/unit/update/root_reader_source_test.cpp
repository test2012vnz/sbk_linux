#include "rauc_reader_inventory.hpp"
#include "rauc_config_registry_retention.hpp"
#include "rauc_config_slot_mount.hpp"
#include <gtest/gtest.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>

namespace {
namespace source=sbk::edge::root_reader_source;
namespace inventory=sbk::edge::root_reader_inventory;
namespace readers=sbk::edge::root_journal_readers;
namespace record=sbk::edge::boot_effect_record;
namespace channel=sbk::edge::update::development;
using namespace sbk::edge::update;
using Json=nlohmann::json;
using Fd=sbk::edge::boot_effect_lab::Fd;

TEST(RaucV2TargetView, ReleasesTargetBeforeInstallAndOpensFreshView) {
    const auto* supplied = std::getenv("SBK_EDGE_TEST_SLOT_LOOP");
    if (!supplied) { GTEST_SKIP() << "requires a dedicated ext4 loop fixture"; }
    const std::filesystem::path device(supplied);
    const auto leaf = device.filename().string();
    ASSERT_EQ(device.parent_path(), "/dev");
    ASSERT_TRUE(leaf.starts_with("loop") && leaf.size() > 4 && leaf.find_first_not_of("0123456789", 4) == leaf.npos);
    std::ifstream mapping(std::filesystem::path("/sys/block") / leaf / "loop/backing_file");
    std::string backing;
    ASSERT_TRUE(std::getline(mapping, backing));
    const std::filesystem::path fixture = std::filesystem::path(backing).parent_path();
    ASSERT_EQ(fixture.parent_path(), "/var/tmp");
    ASSERT_TRUE(fixture.filename().string().starts_with("sbk-slot-mount-fixture."));
    ASSERT_EQ(std::filesystem::path(backing).filename(), "slot.ext4");
    const auto stamp = source::stat(Fd(::open(supplied, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)).get());
    ASSERT_TRUE(S_ISBLK(stamp.st_mode));
    const auto mountpoint = fixture / "view";
    namespace mounted = sbk::edge::rauc_config_slot_mount;
    namespace native = sbk::edge::platform::linux;
    const auto policy_path = fixture / "actor.json";
    {
        std::ofstream policy(policy_path);
        ASSERT_TRUE(policy);
        policy << Json{{"installed_trust", (fixture / "installed-trust.json").string()}}.dump();
    }
    ASSERT_EQ(::chmod(policy_path.c_str(), 0600), 0);
    sbk::edge::boot_effect_lab::Clock clock;
    const auto issued = clock.now();
    ASSERT_TRUE(issued);
    const UpdateWindow operation{clock, *issued, issued->monotonic_ms + 5000, 5, {}};
    const native::ProtectedFileLocation location{fixture, policy_path.filename().string(), 0};
    const auto inherited = native::read_pinned_configuration(location, operation);
    ASSERT_TRUE(inherited.configuration);
    const auto scope = mounted::enter_for_policy(policy_path.string());
    ASSERT_TRUE(scope && scope->current());
    EXPECT_EQ(inherited.configuration->check(operation), native::ReleaseFilesError::changed);
    const auto policy = native::read_pinned_configuration(location, operation);
    ASSERT_TRUE(policy.configuration);

    {
        mounted::View before(*scope, mountpoint, supplied, stamp.st_rdev);
        ASSERT_NO_THROW(before.attach());
        Fd reader(::open(mountpoint.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        ASSERT_GE(reader.get(), 0);
        EXPECT_EQ(source::stat(reader.get()).st_dev, stamp.st_rdev);
        EXPECT_THROW(before.release(), std::runtime_error);
        reader.reset();
        ASSERT_NO_THROW(before.release());
        EXPECT_NO_THROW(before.require_unclaimed());
        EXPECT_EQ(policy.configuration->check(operation), native::ReleaseFilesError::none);
        EXPECT_NE(source::stat(Fd(::open(mountpoint.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)).get()).st_dev,
                  stamp.st_rdev);
    }
    {
        mounted::View wrong_device(*scope, mountpoint, supplied, ::makedev(0, 0));
        EXPECT_THROW(wrong_device.attach(), std::runtime_error);
        mounted::View after(*scope, mountpoint, supplied, stamp.st_rdev);
        ASSERT_NO_THROW(after.attach());
        const auto root = Fd(::open(mountpoint.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        const auto marker = source::open_file(root.get(), "mount-proof.txt");
        EXPECT_EQ(source::hash_file(marker.get(), 3), record::sha("v2\n"));
        EXPECT_EQ(policy.configuration->check(operation), native::ReleaseFilesError::none);
    }
    const Fd unclaimed(::open(supplied, O_RDONLY | O_EXCL | O_NOFOLLOW | O_CLOEXEC));
    EXPECT_GE(unclaimed.get(), 0);
}

void put(std::string& bytes,std::size_t at,std::uint64_t value,unsigned width) {
    for (unsigned i=0;i<width;++i) { bytes.at(at+i)=static_cast<char>(static_cast<unsigned char>(value>>(8U*i))); }
}
std::string elf() {
    const std::string_view note=readers::support_text; std::string bytes(140+((note.size()+3)&~std::size_t{3}),'\0');
    bytes.replace(0,7,std::string("\x7f" "ELF\x02\x01\x01",7)); put(bytes,16,3,2); put(bytes,18,183,2); put(bytes,20,1,4);
    put(bytes,32,64,8); put(bytes,52,64,2); put(bytes,54,56,2); put(bytes,56,1,2); put(bytes,64,4,4); put(bytes,72,120,8); put(bytes,96,bytes.size()-120,8);
    put(bytes,120,8,4); put(bytes,124,note.size(),4); put(bytes,128,readers::note_type,4); bytes.replace(132,8,std::string("SBKEDGE\0",8)); bytes.replace(140,note.size(),note); return bytes;
}
class Fixture : public ::testing::Test {
protected:
    void SetUp() override {
        char pattern[]="/tmp/sbk-root-reader-source-XXXXXX"; const auto* name=::mkdtemp(pattern); ASSERT_NE(name,nullptr); root=name;
        ASSERT_EQ(root.parent_path(),"/tmp"); std::filesystem::create_directory(root/"etc"); std::filesystem::create_directory(root/"bin");
        body=elf(); write("bin/rauc-health-owner-lab",body,0755);
        metadata={{"format","sbk.edge.qemu.root-reader-artifact"},{"version",1},{"helper",{{"path",source::helper_path},{"bytes",body.size()},{"sha256",record::sha(body)}}},
            {"note_sha256",record::sha(readers::support_text)},{"support",Json::parse(readers::support_text)}};
        save(); directory=Fd(::open(root.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC)); ASSERT_GE(directory.get(),0);
    }
    void TearDown() override { if (root.parent_path()=="/tmp") { std::error_code error; std::filesystem::remove_all(root,error); } }
    void write(const std::string& name,const std::string& bytes,mode_t mode=0600) {
        { std::ofstream file(root/name,std::ios::binary|std::ios::trunc); ASSERT_TRUE(file); file<<bytes; ASSERT_TRUE(file); }
        ASSERT_EQ(::chmod((root/name).c_str(),mode),0);
    }
    void save() { write(source::metadata_path,metadata.dump(),0644); }
    void append_note(std::string_view text,std::uint32_t type) {
        const auto at=body.size();body.resize(at+20+((text.size()+3)&~std::size_t{3}));put(body,96,body.size()-120,8);
        put(body,at,8,4);put(body,at+4,text.size(),4);put(body,at+8,type,4);
        body.replace(at+12,8,std::string("SBKEDGE\0",8));body.replace(at+20,text.size(),text);
        write(source::helper_path,body,0755);metadata["helper"]["bytes"]=body.size();metadata["helper"]["sha256"]=record::sha(body);save();
    }
    source::FileView capture() { return {directory.get(),::geteuid(),::getegid()}; }
    std::filesystem::path root; Fd directory; std::string body; Json metadata;
};

TEST_F(Fixture, PrepareAndB8AcceptManagerStartupV1AndV2WithTheSameScopeChecks) {
    if (::geteuid() != 0) { GTEST_SKIP() << "requires a root-owned startup file"; }
    namespace retention = sbk::edge::rauc_config_registry_retention;
    namespace native = sbk::edge::platform::linux;
    const auto path = root / "etc/manager.json";
    const Json archive{{"context_root", "/run/horus/ota/archive/install-context"},
                       {"selection_root", "/run/horus/ota/archive/selection"}};
    Json startup{{"schema_version", 1}, {"config_branches", {
        {"uid", 1101}, {"gid", 1101}, {"legacy_branch_id", std::string(32, '1')},
        {"registry_root", "/data/horus-ota/manager/registry"}, {"branches_root", "/data/horus-ota/manager/branches"},
        {"install_context_root", archive.at("context_root")}, {"selection_root", archive.at("selection_root")},
        {"abandonment_root", "/run/horus/ota/archive/abandonment"},
        {"installed_trust", "/etc/sbk-edge/horus-ota/installed-trust.json"},
        {"boot_policy", {{"backend", "horus-emmc-misc-v1"}}}}}};
    sbk::edge::boot_effect_lab::Clock clock;
    const auto issued = clock.now();
    ASSERT_TRUE(issued);
    const UpdateWindow window{clock, *issued, issued->monotonic_ms + 5000, 5, {}};
    const auto read = [&] { return retention::startup_registry(path.string(), archive, window); };
    for (const auto version : {1, 2}) {
        SCOPED_TRACE(version);
        startup["schema_version"] = version;
        write("etc/manager.json", startup.dump());
        const auto parsed = read();
        EXPECT_EQ(parsed.owner, 1101U);
        EXPECT_EQ(parsed.group, 1101U);
        EXPECT_EQ(parsed.registry, "/data/horus-ota/manager/registry");
        EXPECT_EQ(parsed.branches, "/data/horus-ota/manager/branches");
        ASSERT_TRUE(parsed.abandonment_root);
        EXPECT_EQ(*parsed.abandonment_root, "/run/horus/ota/archive/abandonment");
        EXPECT_EQ(parsed.input->check(window), native::ReleaseFilesError::none);
    }
    auto invalid = startup;
    invalid["schema_version"] = 3;
    write("etc/manager.json", invalid.dump());
    EXPECT_THROW((void)read(), std::runtime_error);
    invalid["schema_version"] = 2.0;
    write("etc/manager.json", invalid.dump());
    EXPECT_THROW((void)read(), std::runtime_error);
    invalid = startup;
    invalid["config_branches"]["selection_root"] = "/run/wrong-selection";
    write("etc/manager.json", invalid.dump());
    EXPECT_THROW((void)read(), std::runtime_error);
    invalid = startup;
    invalid["config_branches"]["uid"] = 0;
    write("etc/manager.json", invalid.dump());
    EXPECT_THROW((void)read(), std::runtime_error);
    invalid = startup;
    invalid["root_writer"] = Json::object();
    write("etc/manager.json", invalid.dump());
    EXPECT_THROW((void)read(), std::runtime_error);
    write("etc/manager.json", startup.dump(), 0660);
    EXPECT_THROW((void)read(), std::runtime_error);
}

TEST_F(Fixture, SameMountRequiresValidDescriptorsOnTheSameMount) {
    const Fd child(::openat(directory.get(),"etc",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
    const Fd proc(::open("/proc",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
    ASSERT_GE(child.get(),0);
    ASSERT_GE(proc.get(),0);
    EXPECT_TRUE(source::same_mount(directory.get(),child.get()));
    EXPECT_FALSE(source::same_mount(directory.get(),proc.get()));
    EXPECT_FALSE(source::same_mount(directory.get(),-1));
}
TEST_F(Fixture, ActualFileBytesAndNoteMatchMetadataAndPinnedPaths) {
    const auto view=capture(); EXPECT_NO_THROW(view.check()); EXPECT_EQ(view.metadata(),metadata);
    EXPECT_FALSE(view.dispatch_capacity_supported());
    EXPECT_EQ(view.support().values[3].read,(readers::Range{1,2})); EXPECT_EQ(source::hash_file(view.helper_fd(),body.size()),metadata["helper"]["sha256"].get<std::string>());
}
TEST_F(Fixture, BranchReaderRequiresExactManagerNoteAndPinsBothPhysicalFileIdentities) {
    namespace native = sbk::edge::platform::linux;
    const auto capture_manager = [&] {
        return source::ConfigBranchManagerFile(directory.get(), ::geteuid(), ::getegid());
    };
    write(source::branch_manager_path, body, 0755);
    EXPECT_ANY_THROW((void)capture_manager());
    append_note(native::config_branch_reader_formats, native::config_branch_reader_note_type);
    write(source::branch_manager_path, body, 0755);
    const auto manager = capture_manager();
    EXPECT_NO_THROW(manager.check());
    auto wrong_machine = body;
    put(wrong_machine, 18, 62, 2);
    write(source::branch_manager_path, wrong_machine, 0755);
    EXPECT_ANY_THROW((void)capture_manager());
    EXPECT_ANY_THROW(manager.check());
    append_note(native::config_branch_reader_formats, native::config_branch_reader_note_type);
    write(source::branch_manager_path, body, 0755);
    EXPECT_ANY_THROW((void)capture_manager());
}
TEST_F(Fixture, InstalledSlotV2RequiresItsOwnExactNoteAlongsideTheLegacyReader) {
    namespace native = sbk::edge::platform::linux;
    const auto reader = [&](bool v2) {
        return native::has_config_branch_reader_note(body.size(),[&](std::uint64_t at,std::span<unsigned char> bytes) {
            if(at>body.size()||bytes.size()>body.size()-at){return false;}
            std::copy_n(body.data()+static_cast<std::size_t>(at),bytes.size(),bytes.begin());
            return true;
        },v2);
    };
    append_note(native::config_branch_reader_formats,native::config_branch_reader_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_FALSE(reader(true));
    append_note(native::installed_slot_reader_formats,native::installed_slot_reader_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_TRUE(reader(true));
    append_note(native::installed_slot_reader_formats,native::installed_slot_reader_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_FALSE(reader(true));
}
TEST_F(Fixture, RegistryV3RequiresItsIndependentNoteAndKeepsTheV2ReaderContract) {
    namespace native = sbk::edge::platform::linux;
    const auto reader=[&](bool require_v3) {
        return native::has_config_branch_reader_note(body.size(),[&](std::uint64_t at,std::span<unsigned char> bytes) {
            if(at>body.size()||bytes.size()>body.size()-at){return false;}
            std::copy_n(body.data()+static_cast<std::size_t>(at),bytes.size(),bytes.begin());
            return true;
        },true,require_v3);
    };
    append_note(native::config_branch_reader_formats,native::config_branch_reader_note_type);
    append_note(native::installed_slot_reader_formats,native::installed_slot_reader_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_FALSE(reader(true));
    append_note(native::config_branch_registry_v3_format,native::config_branch_registry_v3_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_TRUE(reader(true));
    append_note(native::config_branch_registry_v3_format,native::config_branch_registry_v3_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_FALSE(reader(true));
}
TEST_F(Fixture, BranchAbandonmentReaderRequiresItsOwnExactSingleNote) {
    namespace native = sbk::edge::platform::linux;
    const auto reader=[&](bool require_b8){
        return native::has_config_branch_reader_note(body.size(),[&](std::uint64_t at,std::span<unsigned char> bytes){
            if(at>body.size()||bytes.size()>body.size()-at){return false;}
            std::copy_n(body.data()+static_cast<std::size_t>(at),bytes.size(),bytes.begin());
            return true;
        },true,true,require_b8);
    };
    append_note(native::config_branch_reader_formats,native::config_branch_reader_note_type);
    append_note(native::installed_slot_reader_formats,native::installed_slot_reader_note_type);
    append_note(native::config_branch_registry_v3_format,native::config_branch_registry_v3_note_type);
    EXPECT_TRUE(reader(false));
    EXPECT_FALSE(reader(true));
    write(source::branch_manager_path,body,0755);
    EXPECT_ANY_THROW((void)source::ConfigBranchManagerFile(directory.get(),::geteuid(),::getegid(),183,true,true));
    const auto legacy=body;
    append_note("sbk.config.branch-abandonment:2",native::branch_abandonment_reader_note_type);
    EXPECT_FALSE(reader(true));
    body=legacy;
    append_note(native::branch_abandonment_reader_format,native::branch_abandonment_reader_note_type);
    EXPECT_TRUE(reader(true));
    write(source::branch_manager_path,body,0755);
    EXPECT_NO_THROW((void)source::ConfigBranchManagerFile(directory.get(),::geteuid(),::getegid(),183,true,true));
    append_note(native::branch_abandonment_reader_format,native::branch_abandonment_reader_note_type);
    EXPECT_FALSE(reader(true));
    EXPECT_TRUE(reader(false));
}
TEST_F(Fixture, RootBranchAbandonmentNoteMustMatchTheMeasuredHelper) {
    namespace native = sbk::edge::platform::linux;
    EXPECT_FALSE(capture().branch_abandonment_supported());
    const auto old_metadata=metadata;
    append_note(native::branch_abandonment_reader_format,native::branch_abandonment_reader_note_type);
    const auto new_metadata=metadata;
    metadata=old_metadata;
    save();
    EXPECT_ANY_THROW(capture());
    metadata=new_metadata;
    save();
    EXPECT_TRUE(capture().branch_abandonment_supported());
    append_note(native::branch_abandonment_reader_format,native::branch_abandonment_reader_note_type);
    EXPECT_FALSE(capture().branch_abandonment_supported());
}
TEST_F(Fixture, CompactBranchAbandonmentRequiresRetainedEvidenceReader) {
    namespace native = sbk::edge::platform::linux;
    const auto readable = [&](bool compact) {
        return native::has_config_branch_reader_note(body.size(), [&](std::uint64_t at, std::span<unsigned char> bytes) {
            if (at > body.size() || bytes.size() > body.size() - at) { return false; }
            std::copy_n(body.data() + static_cast<std::size_t>(at), bytes.size(), bytes.begin());
            return true;
        }, true, true, true, compact);
    };
    append_note(native::config_branch_reader_formats, native::config_branch_reader_note_type);
    append_note(native::installed_slot_reader_formats, native::installed_slot_reader_note_type);
    append_note(native::config_branch_registry_v3_format, native::config_branch_registry_v3_note_type);
    append_note(native::branch_abandonment_reader_format, native::branch_abandonment_reader_note_type);
    EXPECT_TRUE(readable(false));
    EXPECT_FALSE(readable(true));
    append_note(native::compact_horus_reader_format, native::compact_horus_reader_note_type);
    EXPECT_TRUE(readable(true));
    append_note(native::compact_horus_reader_format, native::compact_horus_reader_note_type);
    EXPECT_FALSE(readable(true));
}
TEST_F(Fixture, InstallDeclarationIsBoundByWholeElfHashWithTheLegacyMetadataShape) {
    EXPECT_FALSE(capture().install_support());
    const std::string_view extension=readers::install_support_text;
    const auto at=body.size();
    body.resize(at+20+((extension.size()+3)&~std::size_t{3}));
    put(body,96,body.size()-120,8);
    put(body,at,8,4);
    put(body,at+4,extension.size(),4);
    put(body,at+8,readers::install_note_type,4);
    body.replace(at+12,8,std::string("SBKEDGE\0",8));
    body.replace(at+20,extension.size(),extension);
    write(source::helper_path,body,0755);
    metadata["helper"]["bytes"]=body.size();
    save();
    EXPECT_ANY_THROW(capture());
    metadata["helper"]["sha256"]=record::sha(body);
    save();
    const auto measured=capture();
    ASSERT_TRUE(measured.install_support());
    EXPECT_EQ(measured.install_support()->values[3].write,(readers::Range{1,1}));
    EXPECT_EQ(measured.install_note_sha256(),record::sha(extension));
    EXPECT_EQ(measured.metadata(),metadata);
}
TEST(RootReaderElf, BuiltFixtureCarriesLegacyAndInstallNotes) {
    const Fd executable(::open("/proc/self/exe",O_RDONLY|O_CLOEXEC));
    ASSERT_GE(executable.get(),0);
    const auto size=static_cast<std::uint64_t>(source::stat(executable.get()).st_size);
    const auto read=[&](std::uint64_t at,std::span<unsigned char> bytes) {
        return source::read_at(executable.get(),at,bytes);
    };
    EXPECT_EQ(readers::elf_note_read(size,read),readers::support_text);
    const auto measured=readers::elf_notes_read(size,read);
    ASSERT_TRUE(measured);
    EXPECT_EQ(measured->base,readers::support_text);
    EXPECT_EQ(measured->install,readers::install_support_text);
    EXPECT_EQ(measured->dispatch_capacity,readers::dispatch_capacity_text);
}
TEST_F(Fixture, DispatchCapabilityIsBoundByTheActualHelperAndIsSeparateFromRecordRanges) {
    append_note(readers::install_support_text,readers::install_note_type);
    const auto bridge=capture();ASSERT_TRUE(bridge.install_support());EXPECT_FALSE(bridge.dispatch_capacity_supported());
    append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
    EXPECT_ANY_THROW(bridge.check());const auto capacity=capture();EXPECT_TRUE(capacity.dispatch_capacity_supported());
    ASSERT_TRUE(capacity.install_support());
    for(std::size_t i=0;i<readers::install_formats.size();++i){
        EXPECT_EQ(capacity.install_support()->values[i].read,bridge.install_support()->values[i].read);
        EXPECT_EQ(capacity.install_support()->values[i].write,bridge.install_support()->values[i].write);
    }
    EXPECT_EQ(capacity.metadata().at("support"),metadata.at("support"));
    EXPECT_EQ(capacity.metadata().size(),5U); // No new caller-supplied metadata authority.
}
TEST_F(Fixture, FixedHealthRequiresMeasuredDispatchAndAnExactIndependentDeclaration) {
    EXPECT_FALSE(capture().fixed_health_supported());
    append_note(readers::fixed_health_text,readers::fixed_health_note_type);
    EXPECT_FALSE(capture().fixed_health_supported());
    append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
    const auto upgraded=capture();
    EXPECT_TRUE(upgraded.fixed_health_supported());
    EXPECT_EQ(upgraded.metadata(),metadata);
    append_note(readers::fixed_health_text,readers::fixed_health_note_type);
    EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, LineageCheckpointRequiresMeasuredProfile3AndOneExactCapabilityNote) {
    append_note(readers::lineage_checkpoint_v1_text, readers::lineage_checkpoint_note_type);
    EXPECT_FALSE(capture().lineage_checkpoint_supported());
    append_note(readers::dispatch_capacity_text, readers::dispatch_capacity_note_type);
    EXPECT_FALSE(capture().lineage_checkpoint_supported());
    append_note(readers::fixed_health_text, readers::fixed_health_note_type);
    const auto upgraded = capture();
    EXPECT_TRUE(upgraded.lineage_checkpoint_supported());
    EXPECT_FALSE(upgraded.lineage_checkpoint_supported(2));
    EXPECT_EQ(upgraded.metadata(), metadata);
    append_note(readers::lineage_checkpoint_text, readers::lineage_checkpoint_note_type);
    EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, LineageCheckpointV2ReaderRetainsV1Support) {
    append_note(readers::dispatch_capacity_text, readers::dispatch_capacity_note_type);
    append_note(readers::fixed_health_text, readers::fixed_health_note_type);
    append_note(readers::lineage_checkpoint_text, readers::lineage_checkpoint_note_type);
    const auto measured = capture();
    EXPECT_TRUE(measured.lineage_checkpoint_supported(1));
    EXPECT_TRUE(measured.lineage_checkpoint_supported(2));
    EXPECT_FALSE(measured.lineage_checkpoint_supported(3));
}
TEST_F(Fixture, LineageCheckpointV3ReaderRequiresRollingHealthAndRetainsOlderSupport) {
    append_note(readers::dispatch_capacity_text, readers::dispatch_capacity_note_type);
    append_note(readers::fixed_health_text, readers::fixed_health_note_type);
    append_note(readers::install_support_text, readers::install_note_type);
    append_note(readers::lineage_checkpoint_v3_text, readers::lineage_checkpoint_note_type);
    EXPECT_FALSE(capture().lineage_checkpoint_supported(3));
    append_note(readers::health_window_text, readers::health_window_note_type);
    const auto measured = capture();
    EXPECT_TRUE(measured.health_window_supported());
    EXPECT_TRUE(measured.lineage_checkpoint_supported(1));
    EXPECT_TRUE(measured.lineage_checkpoint_supported(2));
    EXPECT_TRUE(measured.lineage_checkpoint_supported(3));
    EXPECT_FALSE(measured.lineage_checkpoint_supported(4));
    EXPECT_EQ(measured.metadata(), metadata);
    append_note(readers::lineage_checkpoint_text, readers::lineage_checkpoint_note_type);
    EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, HealthWindowRequiresItsExactIndependentNoteAndExistingReaderPrerequisites) {
    append_note(readers::health_window_text,readers::health_window_note_type);
    EXPECT_FALSE(capture().health_window_supported());
    append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
    append_note(readers::fixed_health_text,readers::fixed_health_note_type);
    EXPECT_FALSE(capture().health_window_supported());
    append_note(readers::install_support_text,readers::install_note_type);
    const auto measured=capture();EXPECT_TRUE(measured.health_window_supported());
    EXPECT_EQ(measured.metadata(),metadata);
    append_note(readers::health_window_text,readers::health_window_note_type);
    EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, UnknownHealthWindowVersionNeverUpgradesTheLegacyReader) {
    append_note(readers::install_support_text,readers::install_note_type);
    append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
    append_note(readers::fixed_health_text,readers::fixed_health_note_type);
    append_note("sbk.edge.native-health-window:2;sbk.edge.qemu.health-checkpoint:1",readers::health_window_note_type);
    const auto measured=capture();EXPECT_FALSE(measured.health_window_supported());EXPECT_TRUE(measured.fixed_health_supported());
    EXPECT_EQ(readers::elf_note({reinterpret_cast<const unsigned char*>(body.data()),body.size()}),readers::support_text);
}
TEST_F(Fixture, UnknownCapacityBodyNeverGrantsSupportAndLegacyBaseExtractionStillWorks) {
    const auto original=body;
    for(const auto& text:{std::string("sbk.edge.qemu.dispatch-capacity:2"),std::string(""),
        std::string(readers::dispatch_capacity_text)+" ",std::string(readers::dispatch_capacity_text)+'\0'}){
        body=original;append_note(text,readers::dispatch_capacity_note_type);
        if(text.empty()){EXPECT_ANY_THROW(capture());continue;}
        EXPECT_FALSE(capture().dispatch_capacity_supported());
        const auto base=readers::elf_note({reinterpret_cast<const unsigned char*>(body.data()),body.size()});
        EXPECT_EQ(base,readers::support_text);
    }
}
TEST_F(Fixture, DuplicateCapacityNotesAreAmbiguousEvenWhenIdentical) {
    append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
    append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);EXPECT_ANY_THROW(capture());
    EXPECT_EQ(readers::elf_note({reinterpret_cast<const unsigned char*>(body.data()),body.size()}),readers::support_text);
}
TEST_F(Fixture, CapacityNoteNeedsTheWholeHelperHashAndBoundedDescriptor) {
    const auto original=metadata;append_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
    const auto bound=metadata;metadata=original;save();EXPECT_ANY_THROW(capture());metadata=bound;save();EXPECT_TRUE(capture().dispatch_capacity_supported());
    body=elf();append_note(std::string(readers::max_declaration_bytes+1,'x'),readers::dispatch_capacity_note_type);EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, MissingMetadataAndLeafOrAncestorSymlinksAreRejected) {
    std::filesystem::rename(root/source::metadata_path,root/"saved"); EXPECT_ANY_THROW(capture());
    std::filesystem::create_symlink(root/"saved",root/source::metadata_path); EXPECT_ANY_THROW(capture());
    std::filesystem::remove(root/source::metadata_path); std::filesystem::rename(root/"saved",root/source::metadata_path);
    std::filesystem::rename(root/"bin",root/"actual-bin"); std::filesystem::create_directory_symlink(root/"actual-bin",root/"bin"); EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, WrongHashesSizesPayloadAbiAndExtraFieldsAreRejected) {
    const auto original=metadata;
    for (unsigned example=0;example<7;++example) {
        metadata=original;
        if (example==0) { metadata["helper"]["sha256"]=std::string(64,'a'); }
        if (example==1) { metadata["helper"]["bytes"]=body.size()+1; }
        if (example==2) { metadata["note_sha256"]=std::string(64,'b'); }
        if (example==3) { metadata["support"]["formats"][3]["read"]["max"]=3; }
        if (example==4) { metadata["version"]=true; }
        if (example==5) { metadata["extra"]=true; }
        if (example==6) { metadata["helper"]["path"]="../wrong"; }
        save(); EXPECT_ANY_THROW(capture())<<example;
    }
    metadata=original; save(); EXPECT_ANY_THROW((source::FileView(directory.get(),::geteuid(),::getegid(),62)));
}
TEST_F(Fixture, DuplicateMetadataKeysAndUnknownVersionFailBeforeFileAdmission) {
    write(source::metadata_path,"{\"version\":1,"+metadata.dump().substr(1),0644); EXPECT_ANY_THROW(capture());
    metadata["version"]=2; save(); EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, HardLinksPermissionsSetIdAndNonExecutablesAreRejected) {
    std::filesystem::create_hard_link(root/"bin/rauc-health-owner-lab",root/"extra"); EXPECT_ANY_THROW(capture()); std::filesystem::remove(root/"extra");
    for (mode_t mode:{0777U,0644U,04755U,02755U}) { ASSERT_EQ(::chmod((root/"bin/rauc-health-owner-lab").c_str(),mode),0); EXPECT_ANY_THROW(capture()); }
    ASSERT_EQ(::chmod((root/"bin/rauc-health-owner-lab").c_str(),0755),0);
    ASSERT_EQ(::chmod((root/source::metadata_path).c_str(),0666),0); EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, HelperContentAndPathReplacementInvalidatePinnedView) {
    auto view=capture(); write("bin/rauc-health-owner-lab",body+'x',0755); EXPECT_ANY_THROW(view.check());
    write("bin/rauc-health-owner-lab",body,0755); auto fresh=capture();
    std::filesystem::rename(root/"bin/rauc-health-owner-lab",root/"old"); write("bin/rauc-health-owner-lab",body,0755); EXPECT_ANY_THROW(fresh.check());
}
TEST_F(Fixture, MetadataMutationAndFutureSupportCannotBeHiddenBehindSameHelper) {
    auto view=capture(); metadata["support"]["formats"][3]["write"]["max"]=3; save(); EXPECT_ANY_THROW(view.check());
    EXPECT_ANY_THROW(capture());
}
TEST_F(Fixture, StreamFrontendIsBoundedAndRejectsShortReadsWithoutLargeAllocation) {
    std::size_t total{},largest{};
    const auto raw=readers::elf_note_read(std::numeric_limits<std::uint64_t>::max(),[&](std::uint64_t at,std::span<unsigned char> bytes) {
        largest=std::max(largest,bytes.size()); total+=bytes.size();
        if (at>body.size() || bytes.size()>body.size()-static_cast<std::size_t>(at)) { return false; }
        std::copy_n(reinterpret_cast<const unsigned char*>(body.data())+static_cast<std::size_t>(at),bytes.size(),bytes.data()); return true;
    });
    ASSERT_TRUE(raw); EXPECT_EQ(*raw,readers::support_text); EXPECT_LE(largest,readers::max_note_bytes); EXPECT_LT(total,body.size()+64);
    EXPECT_FALSE(readers::elf_note_read(body.size(),[](std::uint64_t,std::span<unsigned char>) { return false; }));
}
TEST(RootReaderMount, HostCannotReachAnyBlockDeviceWithoutExplicitLabImage) {
    EXPECT_ANY_THROW(source::readonly_slot(0));
    EXPECT_ANY_THROW(source::readonly_slot(2));
}
struct Records { inventory::Files files; std::string prefix; Json intent; };
Records records() {
    const TrialBinding binding{{1},{2},{3},{4},{5},{6},1,"B"};
    const channel::ConfirmationRequest request{{7},{2},1,channel::ConfirmationMethod::confirm,{1000,1001},1500,5,binding,{8}};
    const BackendObservation observed{binding,{}, {500,501},{2},{},500,3,BackendPhase::trial,true,false};
    const auto admission=channel::encode_confirmation_response({{9},1,channel::ConfirmationMethod::inspect,observed,{}});
    const Json context{{"request",channel::encode_confirmation_request(request)},{"admission",admission},{"native_admission_sha256",std::string(64,'a')},
        {"requester",{{"pid",100},{"birth",200},{"uid",21005},{"gid",21005}}},{"health_reporter",std::string(32,'b')},{"health_graph",std::string(64,'c')},
        {"health_sequence",5},{"health_sampled_ms",900},{"health_valid_until_ms",1800}};
    const auto op=sbk::edge::boot_effect_lab::hs(Identity{8});
    Json intent{{"format","sbk.edge.nor-guard-lab-intent"},{"version",4},{"action","rauc-healthy-B"},{"operation",op},{"boot","02000000-0000-0000-0000-000000000000"},
        {"before",std::string(64,'e')},{"after",std::string(64,'d')},{"issued_monotonic_ms",1000},{"issued_boottime_ms",1001},{"deadline_ms",1500},{"production_admission",false},{"context",context}};
    const std::string prefix="healthy-"+op+'-';
    const Json stored{{"format","sbk.edge.native-health-admission"},{"version",1},{"native_sha256",std::string(64,'a')},{"admission",admission}};
    return {{{"owner.lock",""},{"health-admission-"+sbk::edge::boot_effect_lab::hs(Identity{2})+".json",stored.dump()},{prefix+"intent.json",intent.dump()}},prefix,intent};
}
TEST(RootReaderInventory, ExactCompleteFormatSetDistinguishesAbsentFromObserved) {
    const auto empty=inventory::classify({{"owner.lock",""}}); ASSERT_EQ(empty.facts.size(),6U); for (const auto& f:empty.facts) { EXPECT_FALSE(f.present); }
    const auto data=records(); const auto facts=inventory::classify(data.files); EXPECT_EQ(facts.facts[0].present,(readers::Range{1,1})); EXPECT_EQ(facts.facts[1].present,(readers::Range{4,4}));
    EXPECT_NE(facts.sha256,empty.sha256); EXPECT_EQ(inventory::classify(data.files).sha256,facts.sha256);
}
TEST(RootReaderInventory, MissingLockUnknownFilenameWrongBindingAndMalformedRecordsAreNotAbsence) {
    EXPECT_ANY_THROW(inventory::classify({}));
    auto data=records(); data.files["unknown.json"]="{}"; EXPECT_ANY_THROW(inventory::classify(data.files));
    data=records(); data.files[data.prefix+"intent.json"]="{}"; EXPECT_ANY_THROW(inventory::classify(data.files));
    data=records(); data.intent["version"]=5; data.files[data.prefix+"intent.json"]=data.intent.dump(); EXPECT_ANY_THROW(inventory::classify(data.files));
    data=records(); data.files["owner.lock"]="x"; EXPECT_ANY_THROW(inventory::classify(data.files));
}
TEST(RootReaderInventory, PartialOutcomeNeedsOriginalIntentAndExplicitUnchangedNativeScopeWitness) {
    auto data=records(); data.files[data.prefix+"outcome.next"]="{partial";
    EXPECT_ANY_THROW(inventory::classify(data.files)); bool checked{};
    const auto facts=inventory::classify(data.files,[&](const Json& intent) { EXPECT_EQ(intent,data.intent); checked=true; });
    EXPECT_TRUE(checked); EXPECT_EQ(facts.facts[4].present,(readers::Range{1,1}));
    EXPECT_ANY_THROW(inventory::classify(data.files,[](const Json&) { throw std::runtime_error("scope"); }));
    data.files[data.prefix+"outcome.next"]="{\"version\":2}"; EXPECT_ANY_THROW(inventory::classify(data.files,[](const Json&) {}));
}
TEST(RootReaderInventory, UnknownPartialGcIsNotDiscardedOrReclassifiedAsAbsent) {
    auto data=records(); data.files["health-gc.next.json"]=""; EXPECT_ANY_THROW(inventory::classify(data.files)); EXPECT_EQ(data.files.at("health-gc.next.json"),"");
    data.files["health-gc.next.json"]="{partial"; EXPECT_ANY_THROW(inventory::classify(data.files));
}
TEST(RootReaderInventory, VersionedGcValidatesClosedFieldsNamesAndOutcomeVersion) {
    const std::string boot="02000000-0000-0000-0000-000000000000", op(32,'a');
    Json value{{"format","sbk.edge.native-health-gc"},{"version",2},{"files",Json::array({Json{{"name","healthy-"+op+"-outcome.json"},{"sha256",std::string(64,'a')},{"boot",boot},{"operation",op}}})}};
    EXPECT_EQ(inventory::gc_version(value),2U); value["version"]=1; EXPECT_ANY_THROW(inventory::gc_version(value));
    value["version"]=3; EXPECT_ANY_THROW(inventory::gc_version(value));
    value["version"]=2; value["files"][0]["name"]="../outside"; EXPECT_ANY_THROW(inventory::gc_version(value));
}
TEST_F(Fixture, ActualDirectoryCaptureRequiresSameProtectedExclusiveLeaseAndFileShape) {
    std::filesystem::remove_all(root/"etc"); std::filesystem::remove_all(root/"bin"); write("owner.lock","");
    Fd lease(::open((root/"owner.lock").c_str(),O_RDONLY|O_CLOEXEC)); ASSERT_GE(lease.get(),0);
    const auto result=inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid()); EXPECT_EQ(result.entries,1U);
    write("bad.json","{}"); ASSERT_EQ(::chmod((root/"bad.json").c_str(),0644),0); EXPECT_ANY_THROW(inventory::capture(directory.get(),lease.get(),{},::geteuid(),::getegid()));
    std::filesystem::remove(root/"bad.json"); Fd independent(::open((root/"owner.lock").c_str(),O_RDONLY|O_CLOEXEC));
    EXPECT_ANY_THROW(inventory::capture(directory.get(),independent.get(),{},::geteuid(),::getegid()));
}
} // namespace
