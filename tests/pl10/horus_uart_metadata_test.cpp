#include "uart_metadata.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>

namespace {
using namespace sbk::edge::platform;
using namespace sbk::edge::platform::linux;
using sbk::edge::domain::ResourceErrorCode;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

class MetadataTest : public testing::Test {
protected:
    void SetUp() override {
        std::string name = (fs::temp_directory_path() / "sbk-horus-uart-XXXXXX").string();
        const auto* directory = ::mkdtemp(name.data());
        ASSERT_NE(directory, nullptr);
        root = directory;
        fs::create_directories(root / "class/tty");
        fs::create_directories(root / "devices/platform/serial/tty/null");
        fs::create_directories(root / "devices/platform/serial/other");
        fs::create_directory_symlink("../../devices/platform/serial/tty/null", root / "class/tty/null");
        fs::create_directory_symlink("../..", tty() / "device");
        std::ofstream(tty() / "dev") << "1:3\n";
    }
    void TearDown() override {
        std::error_code ignored;
        if (!root.empty()) { fs::remove_all(root, ignored); }
    }
    fs::path tty() const { return root / "devices/platform/serial/tty/null"; }
    UartMetadataResult read() const { return read_uart_metadata("/dev/null", {clock, clock.now() + 1s}, root); }
    SteadyClock clock;
    fs::path root;
};

TEST_F(MetadataTest, PinsNodeClassAndPhysicalParent) {
    const auto first = read();
    const auto second = read();
    ASSERT_TRUE(first.metadata);
    ASSERT_TRUE(second.metadata);
    EXPECT_TRUE(same_uart_metadata(*first.metadata, *second.metadata));
    fs::remove(tty() / "device");
    fs::create_directory_symlink("../../other", tty() / "device");
    const auto replacement = read();
    ASSERT_TRUE(replacement.metadata);
    EXPECT_FALSE(same_uart_metadata(*first.metadata, *replacement.metadata));
}

TEST_F(MetadataTest, RejectsWrongSourceTypeAndPermissions) {
    std::ofstream(tty() / "dev") << "4:64\n";
    EXPECT_FALSE(read().metadata);
    std::ofstream(tty() / "dev") << "1:3\n";
    ASSERT_EQ(::chmod((tty() / "dev").c_str(), 0000), 0);
    EXPECT_FALSE(read().metadata);
    ASSERT_EQ(::chmod((tty() / "dev").c_str(), 0600), 0);
    fs::remove(tty() / "device");
    fs::create_directories(root / "devices/virtual/tty");
    fs::create_directory_symlink(root / "devices/virtual/tty", tty() / "device");
    EXPECT_FALSE(read().metadata);
    const ResourceOperation op{clock, clock.now() + 1s};
    EXPECT_FALSE(read_uart_metadata("/dev/stdin", op, root).metadata);
    EXPECT_FALSE(read_uart_metadata("/dev/pts/0", op, root).metadata);
    const auto absent = read_uart_metadata("/dev/absent_horus_fixture", op, root);
    EXPECT_FALSE(absent.metadata);
    EXPECT_EQ(absent.error, ResourceErrorCode::resource_not_found);
}

TEST_F(MetadataTest, HonorsOriginalDeadlineAndStop) {
    std::stop_source stop;
    stop.request_stop();
    const auto expired = read_uart_metadata("/dev/null", {clock, clock.now()}, root);
    EXPECT_EQ(expired.error, ResourceErrorCode::resource_deadline_exceeded);
    const auto stopped = read_uart_metadata("/dev/null", {clock, clock.now() + 1s, stop.get_token()}, root);
    EXPECT_EQ(stopped.error, ResourceErrorCode::resource_operation_cancelled);
}
}  // namespace
