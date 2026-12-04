#include <sbk_edge/manager/config_branch_files.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <array>

namespace {
using namespace sbk::edge;
using namespace manager;
using platform::FileError;
TEST(BranchDirectories, ActualFactoryOwnsContainerAndEnforcesCountAndChildLocks) {
    file_test::TempRoot root;auto factory=make_config_branch_directory_factory(file_test::files(root.path),2);
    EXPECT_EQ(platform::linux::open_existing_durable_files(root.path).error,FileError::locked);
    auto first=factory->open(file_test::identifier(1),BranchFilesMode::create);ASSERT_EQ(first.error,FileError::none);ASSERT_TRUE(first.files);
    ASSERT_TRUE(first.files->write_new("value","actual child").ok());
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::existing).error,FileError::locked);
    auto second=factory->open(file_test::identifier(2),BranchFilesMode::create);ASSERT_EQ(second.error,FileError::none);
    EXPECT_EQ(factory->open(file_test::identifier(3),BranchFilesMode::create).error,FileError::limit);
    EXPECT_FALSE(std::filesystem::exists(root.path/file_test::identifier(3)));
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::create).error,FileError::exists);
    first.files.reset();auto existing=factory->open(file_test::identifier(1),BranchFilesMode::existing);
    ASSERT_EQ(existing.error,FileError::none);EXPECT_EQ(existing.files->read("value",32).bytes,"actual child");
    factory.reset();EXPECT_TRUE(existing.files->check_root().ok());EXPECT_TRUE(platform::linux::open_existing_durable_files(root.path).ok());
}
TEST(BranchDirectories, InvalidIdAndUnexpectedNamespaceNeverCreateOrFollowPaths) {
    file_test::TempRoot root,outside;auto factory=make_config_branch_directory_factory(file_test::files(root.path));
    const std::array<std::string,6> invalid{"../outside", "/absolute", "owner.lock", std::string(32,'0'),std::string(32,'A'),std::string(31,'a')};
    for(const auto& id:invalid) {
        EXPECT_EQ(factory->open(id,BranchFilesMode::create).error,FileError::invalid_path)<<id;
    }
    file_test::put(root.path/"unexpected","x");EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::create).error,FileError::unsafe);
    std::filesystem::remove(root.path/"unexpected");
    std::filesystem::create_directory_symlink(outside.path,root.path/file_test::identifier(2));
    EXPECT_EQ(factory->open(file_test::identifier(2),BranchFilesMode::existing).error,FileError::unsafe);EXPECT_TRUE(std::filesystem::is_empty(outside.path));
    EXPECT_FALSE(std::filesystem::exists(root.path/file_test::identifier(1)));
}
TEST(BranchDirectories, MissingLockAndOrphanConsumeSpaceWithoutImplicitRepairOrGc) {
    file_test::TempRoot root;auto factory=make_config_branch_directory_factory(file_test::files(root.path),2);
    auto first=factory->open(file_test::identifier(1),BranchFilesMode::create);ASSERT_EQ(first.error,FileError::none);first.files.reset();
    const auto lock=root.path/file_test::identifier(1)/"owner.lock";ASSERT_TRUE(std::filesystem::remove(lock));
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::existing).error,FileError::missing);EXPECT_FALSE(std::filesystem::exists(lock));
    const auto orphan=root.path/file_test::identifier(2);std::filesystem::create_directory(orphan);ASSERT_EQ(::chmod(orphan.c_str(),0700),0);
    EXPECT_EQ(factory->open(file_test::identifier(2),BranchFilesMode::existing).error,FileError::missing);EXPECT_TRUE(std::filesystem::is_empty(orphan));
    EXPECT_EQ(factory->open(file_test::identifier(3),BranchFilesMode::create).error,FileError::limit);
    EXPECT_EQ(factory->open(file_test::identifier(2),BranchFilesMode::create).error,FileError::exists);
}
TEST(BranchDirectories, ReplacedContainerCannotRedirectCreateIntoAnotherRoot) {
    file_test::TempRoot parent;const auto path=parent.path/"container";std::filesystem::create_directory(path);ASSERT_EQ(::chmod(path.c_str(),0700),0);
    auto factory=make_config_branch_directory_factory(file_test::files(path));std::filesystem::rename(path,parent.path/"old");
    std::filesystem::create_directory(path);ASSERT_EQ(::chmod(path.c_str(),0700),0);
    EXPECT_EQ(factory->open(file_test::identifier(1),BranchFilesMode::create).error,FileError::unsafe);
    EXPECT_TRUE(std::filesystem::is_empty(path));EXPECT_FALSE(std::filesystem::exists(parent.path/"old"/file_test::identifier(1)));
}
TEST(BranchDirectories, BadCapacityIsRejectedAndFailureAfterChildCreateIsNotSuccess) {
    file_test::TempRoot root,over;
    EXPECT_THROW((void)make_config_branch_directory_factory(file_test::files(root.path),0),std::invalid_argument);
    EXPECT_THROW((void)make_config_branch_directory_factory(file_test::files(over.path),config_branch_directory_hard_limit+1),std::invalid_argument);
    auto faults=std::make_shared<file_test::FaultControl>();auto factory=make_config_branch_directory_factory(
        std::make_unique<file_test::FaultFiles>(file_test::files(root.path),faults));
    faults->fault=[](auto method,auto,bool after)->std::optional<FileError>{if(method=="open_new_root"&&after){return FileError::io;}return {};};
    const auto failed=factory->open(file_test::identifier(1),BranchFilesMode::create);EXPECT_EQ(failed.error,FileError::io);EXPECT_FALSE(failed.files);
    EXPECT_TRUE(std::filesystem::is_regular_file(root.path/file_test::identifier(1)/"owner.lock"));faults->fault={};
    auto existing=factory->open(file_test::identifier(1),BranchFilesMode::existing);ASSERT_EQ(existing.error,FileError::none);ASSERT_TRUE(existing.files);
    const auto entries=existing.files->list("",2);ASSERT_TRUE(entries.ok());ASSERT_EQ(entries.entries.size(),1U);EXPECT_EQ(entries.entries[0].name,"owner.lock");
}
} // namespace
