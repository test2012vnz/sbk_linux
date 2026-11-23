#include <sbk_edge/platform/file_input.hpp>

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>
#include <vector>

namespace {
using namespace sbk::edge::platform;

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "sbk-file-input-XXXXXX").string();
        std::vector<char> bytes(pattern.begin(), pattern.end());
        bytes.push_back('\0');
        const auto created = ::mkdtemp(bytes.data());
        if (!created) { throw std::runtime_error("Cannot create temporary input directory."); }
        path = created;
    }
    ~TemporaryDirectory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    std::filesystem::path path;
};
void write_file(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output) { throw std::runtime_error("Cannot write input fixture."); }
}
std::size_t descriptor_count() {
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) { (void)entry; ++count; }
    return count;
}

TEST(FileInput, ReadsEmptyExactLimitAndRejectsOversizeWithoutPartialBytes) {
    TemporaryDirectory directory;
    const auto path = directory.path / "input";
    write_file(path, "");
    auto result = read_regular_file(path, 8);
    ASSERT_TRUE(result.successful());
    EXPECT_TRUE(result.bytes.empty());
    write_file(path, "12345678");
    result = read_regular_file(path, 8);
    ASSERT_TRUE(result.successful());
    EXPECT_EQ(result.bytes, "12345678");
    write_file(path, "123456789");
    result = read_regular_file(path, 8);
    EXPECT_EQ(result.error, FileInputError::too_large);
    EXPECT_TRUE(result.bytes.empty());
}

TEST(FileInput, RejectsDirectoryFifoAndSpecialFileWithoutReadableOpen) {
    TemporaryDirectory directory;
    const auto fifo = directory.path / "input.fifo";
    ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);
    std::filesystem::create_symlink(fifo, directory.path / "fifo-link");
    for (const auto& path : {directory.path, fifo, directory.path / "fifo-link", std::filesystem::path("/dev/null")}) {
        const auto result = read_regular_file(path, 64);
        EXPECT_EQ(result.error, FileInputError::not_regular);
        EXPECT_TRUE(result.bytes.empty());
    }
}

TEST(FileInput, RejectsMissingDanglingEmbeddedNullAndInvalidLimits) {
    TemporaryDirectory directory;
    const auto path = directory.path / "input";
    write_file(path, "payload");
    std::filesystem::create_symlink(directory.path / "missing", directory.path / "dangling");
    EXPECT_EQ(read_regular_file(directory.path / "missing", 64).error, FileInputError::inaccessible);
    EXPECT_EQ(read_regular_file(directory.path / "dangling", 64).error, FileInputError::inaccessible);
    EXPECT_EQ(read_regular_file({}, 64).error, FileInputError::inaccessible);
    const auto embedded = path.string() + std::string(1, '\0') + "ignored";
    EXPECT_EQ(read_regular_file(embedded, 64).error, FileInputError::inaccessible);
    EXPECT_EQ(read_regular_file(path, 0).error, FileInputError::invalid_limit);
    EXPECT_EQ(read_regular_file(path, std::numeric_limits<std::size_t>::max()).error, FileInputError::invalid_limit);
}

TEST(FileInput, FollowsRegularSymlinkAndDoesNotLeakDescriptors) {
    TemporaryDirectory directory;
    const auto path = directory.path / "input";
    const auto link = directory.path / "link";
    write_file(path, "payload");
    std::filesystem::create_symlink(path, link);
    const auto before = descriptor_count();
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const auto result = read_regular_file(link, 64);
        ASSERT_TRUE(result.successful());
        EXPECT_EQ(result.bytes, "payload");
        EXPECT_EQ(read_regular_file(directory.path, 64).error, FileInputError::not_regular);
        EXPECT_EQ(read_regular_file(path, 1).error, FileInputError::too_large);
    }
    EXPECT_EQ(descriptor_count(), before);
}

TEST(FileInput, DoesNotTreatMetadataSizeAsEndOfInput) {
    struct stat metadata{};
    ASSERT_EQ(::stat("/proc/self/status", &metadata), 0);
    ASSERT_EQ(metadata.st_size, 0);
    const auto result = read_regular_file("/proc/self/status", 64 * 1024);
    ASSERT_TRUE(result.successful());
    EXPECT_FALSE(result.bytes.empty());
    const auto bounded = read_regular_file("/proc/self/status", 4);
    EXPECT_EQ(bounded.error, FileInputError::too_large);
    EXPECT_TRUE(bounded.bytes.empty());
}
}  // namespace
