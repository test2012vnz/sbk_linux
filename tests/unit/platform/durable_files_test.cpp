#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>

namespace {
using namespace file_test;
using sbk::edge::platform::linux::open_durable_files;
using sbk::edge::platform::linux::LinuxFileIo;

TEST(DurableFiles, RoundTripExclusiveCreateAndReadCeiling) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->create_directory("stage").ok());
    ASSERT_TRUE(fs->write_new("stage/data.json", "abcdef").ok());
    EXPECT_EQ(fs->write_new("stage/data.json", "overwrite").error, FileError::exists);
    EXPECT_EQ(fs->read("stage/data.json", 6).bytes, "abcdef");
    EXPECT_EQ(fs->read("stage/data.json", 5).error, FileError::limit);
    EXPECT_TRUE(fs->read("stage/data.json", 5).bytes.empty());
    EXPECT_TRUE(fs->sync_directory("stage").ok()); EXPECT_TRUE(fs->sync_directory("").ok());
    EXPECT_GT(fs->space().available_bytes, 0U);
}
TEST(DurableFiles, ExclusiveOwnerAndReleaseDoNotUnlinkLock) {
    TempRoot root;
    { auto first = files(root.path); EXPECT_EQ(open_durable_files(root.path).error, FileError::locked); }
    EXPECT_TRUE(std::filesystem::is_regular_file(root.path / "owner.lock"));
    EXPECT_TRUE(open_durable_files(root.path).ok());
}
TEST(DurableFiles, RejectsTraversalAndReservedLockName) {
    TempRoot root; auto fs = files(root.path);
    for (const std::string path : {"", "../escape", "/absolute", "a//b", "a/../b", "a/", ".", "a/./b", "owner.lock", "UPPER"}) {
        EXPECT_EQ(fs->write_new(path, "x").error, FileError::invalid_path) << path;
    }
    EXPECT_EQ(fs->read(std::string("nul\0name", 8), 1).error, FileError::invalid_path);
    EXPECT_EQ(fs->read("missing", 0).error, FileError::limit);
}
TEST(DurableFiles, RefusesSymlinkHardlinkFifoAndUnsafeMode) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->write_new("data", "safe").ok());
    std::filesystem::create_symlink(root.path / "data", root.path / "link");
    EXPECT_EQ(fs->read("link", 16).error, FileError::unsafe);
    EXPECT_EQ(fs->remove_file("link").error, FileError::unsafe);
    std::filesystem::create_hard_link(root.path / "data", root.path / "hard");
    EXPECT_EQ(fs->read("hard", 16).error, FileError::unsafe);
    std::filesystem::remove(root.path / "hard");
    ASSERT_EQ(::mkfifo((root.path / "fifo").c_str(), 0600), 0);
    EXPECT_EQ(fs->read("fifo", 16).error, FileError::unsafe);
    ASSERT_EQ(::chmod((root.path / "data").c_str(), 0644), 0);
    EXPECT_EQ(fs->read("data", 16).error, FileError::unsafe);
}
TEST(DurableFiles, RefusesUnsafeRootAncestorsAndLockObjects) {
    TempRoot root;
    std::filesystem::create_symlink(root.path, root.path / "link");
    EXPECT_FALSE(open_durable_files(root.path / "link").ok());
    EXPECT_EQ(open_durable_files("relative").error, FileError::invalid_path);
    ASSERT_EQ(::chmod(root.path.c_str(), 0755), 0);
    EXPECT_EQ(open_durable_files(root.path).error, FileError::unsafe);
    ASSERT_EQ(::chmod(root.path.c_str(), 0700), 0);
    ASSERT_EQ(::mkfifo((root.path / "owner.lock").c_str(), 0600), 0);
    EXPECT_EQ(open_durable_files(root.path).error, FileError::unsafe);
}
TEST(DurableFiles, DetectsReplacedRootAndLockInode) {
    TempRoot parent; const auto root = parent.path / "private";
    std::filesystem::create_directory(root); ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
    auto fs = files(root);
    std::filesystem::rename(root, parent.path / "old");
    std::filesystem::create_directory(root); ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
    EXPECT_EQ(fs->write_new("data", "x").error, FileError::unsafe);
    fs.reset(); auto replaced = files(root);
    std::filesystem::rename(root / "owner.lock", root / "old.lock");
    put(root / "owner.lock", "");
    EXPECT_EQ(replaced->check_root().error, FileError::unsafe);
}
TEST(DurableFiles, PublishDoesNotReplaceExistingDirectoryAndReplaceIsAtomic) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->create_directory("source").ok()); ASSERT_TRUE(fs->create_directory("dest").ok());
    EXPECT_EQ(fs->publish_directory("source", "dest").error, FileError::exists);
    ASSERT_TRUE(fs->remove_directory("dest").ok()); ASSERT_TRUE(fs->publish_directory("source", "dest").ok());
    ASSERT_TRUE(fs->write_new("old", "old").ok()); ASSERT_TRUE(fs->write_new("temp", "new").ok());
    ASSERT_TRUE(fs->replace_file("temp", "old").ok()); EXPECT_EQ(fs->read("old", 8).bytes, "new");
    EXPECT_TRUE(fs->sync_directory("").ok());
}
class ShortIo final : public LinuxFileIo {
public:
    unsigned writes{}, reads{}, syncs{}; bool fail_close{}, zero_write{}, persistent_interrupt{}, early_eof{};
    std::ptrdiff_t write(int fd, const char* bytes, std::size_t count) override {
        if (persistent_interrupt || writes++ == 0) { errno = EINTR; return -1; }
        if (zero_write) { return 0; }
        return LinuxFileIo::write(fd, bytes, std::min(count, std::size_t{2}));
    }
    std::ptrdiff_t read(int fd, char* bytes, std::size_t count) override {
        if (reads++ == 0) { errno = EINTR; return -1; }
        if (early_eof) { return 0; }
        return LinuxFileIo::read(fd, bytes, std::min(count, std::size_t{2}));
    }
    int sync(int fd) override { if (syncs++ == 0) { errno = EINTR; return -1; } return LinuxFileIo::sync(fd); }
    int close(int fd) override { const auto r = LinuxFileIo::close(fd); if (fail_close) { errno = EIO; return -1; } return r; }
};
TEST(DurableFiles, HandlesShortIoAndInterruptedSync) {
    TempRoot root; auto io = std::make_shared<ShortIo>(); auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok()); EXPECT_TRUE(opened.files->write_new("data", "abcdefgh").ok());
    EXPECT_EQ(opened.files->read("data", 8).bytes, "abcdefgh"); EXPECT_GT(io->writes, 2U); EXPECT_GT(io->reads, 2U);
}
TEST(DurableFiles, ZeroWriteCloseErrorAndInterruptBudgetDoNotLeavePartialFile) {
    for (const int mode : {0, 1, 2}) {
        TempRoot root; auto io = std::make_shared<ShortIo>();
        io->zero_write = mode == 0; io->fail_close = mode == 1; io->persistent_interrupt = mode == 2;
        auto opened = open_durable_files(root.path, io); ASSERT_TRUE(opened.ok());
        EXPECT_EQ(opened.files->write_new("data", "abcdef").error, FileError::io);
        EXPECT_FALSE(std::filesystem::exists(root.path / "data"));
    }
}
TEST(DurableFiles, ListingHasCeilingAndNoPartialResult) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->write_new("one", "1").ok()); ASSERT_TRUE(fs->write_new("two", "2").ok());
    const auto result = fs->list("", 1); EXPECT_EQ(result.error, FileError::limit); EXPECT_TRUE(result.entries.empty());
    EXPECT_EQ(fs->list("", 257).error, FileError::limit);
}
TEST(DurableFiles, UnexpectedEofDoesNotReturnSuccessfulPartialBytes) {
    TempRoot root; put(root.path / "data", "abcdef");
    auto io = std::make_shared<ShortIo>(); io->early_eof = true; auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok()); const auto result = opened.files->read("data", 64);
    EXPECT_EQ(result.error, FileError::io); EXPECT_TRUE(result.bytes.empty());
}

TEST(DurableFiles, ReadIntoUsesCallerBufferAndHonorsLimitsAndTypes) {
    TempRoot root;
    auto io = std::make_shared<ShortIo>();
    auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok());
    put(root.path / "data", "abcdef");
    put(root.path / "empty", "");
    std::array<char, 8> buffer{};
    buffer.fill('!');
    EXPECT_EQ(opened.files->read_into("data", std::span{buffer}.first(5)).error, FileError::limit);
    EXPECT_EQ(io->reads, 0U);
    const auto result = opened.files->read_into("data", buffer);
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.bytes, 6U);
    EXPECT_EQ(std::string_view(buffer.data(), buffer.size()), "abcdef!!");
    EXPECT_GT(io->reads, 3U);
    EXPECT_EQ(opened.files->read_into("empty", buffer).bytes, 0U);
    EXPECT_EQ(opened.files->read_into("data", {}).error, FileError::limit);
    EXPECT_EQ(opened.files->read_into("../data", buffer).error, FileError::invalid_path);
    std::filesystem::create_symlink(root.path / "data", root.path / "link");
    EXPECT_EQ(opened.files->read_into("link", buffer).error, FileError::unsafe);
    ASSERT_EQ(::mkfifo((root.path / "fifo").c_str(), 0600), 0);
    EXPECT_EQ(opened.files->read_into("fifo", buffer).error, FileError::unsafe);
}

TEST(DurableFiles, ReadIntoReturnsNoLengthAfterShortReadOrCloseFailure) {
    TempRoot root;
    put(root.path / "data", "abcdef");
    auto io = std::make_shared<ShortIo>();
    auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok());
    std::array<char, 6> buffer{};
    io->early_eof = true;
    const auto short_read = opened.files->read_into("data", buffer);
    EXPECT_EQ(short_read.error, FileError::io);
    EXPECT_EQ(short_read.bytes, 0U);
    io->early_eof = false;
    io->fail_close = true;
    const auto failed_close = opened.files->read_into("data", buffer);
    EXPECT_EQ(failed_close.error, FileError::io);
    EXPECT_EQ(failed_close.bytes, 0U);
}
}  // namespace
