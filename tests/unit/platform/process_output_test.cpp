#include <sbk_edge/platform/linux/process_support.hpp>

#include <gtest/gtest.h>

#include <cstdio>
#include <fcntl.h>
#include <signal.h>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {
using namespace sbk::edge::platform::linux;

// Each discovered test runs in its own process, with no stdout writer thread.
class CapturedStdout {
public:
    CapturedStdout() : file_(std::tmpfile()), saved_(::dup(STDOUT_FILENO)) {
        if (!file_ || saved_ < 0 || ::dup2(::fileno(file_), STDOUT_FILENO) < 0) {
            restore();
            throw std::runtime_error("Cannot capture stdout.");
        }
    }
    ~CapturedStdout() { restore(); if (file_) { std::fclose(file_); } }
    void restore() noexcept {
        if (saved_ >= 0) { (void)::dup2(saved_, STDOUT_FILENO); ::close(saved_); saved_ = -1; }
    }
    std::string bytes() {
        std::rewind(file_);
        std::string result;
        char buffer[8192];
        while (const auto count = std::fread(buffer, 1, sizeof(buffer), file_)) { result.append(buffer, count); }
        return result;
    }
private:
    std::FILE* file_;
    int saved_;
};

TEST(ProcessOutput, RawPayloadSupportsFullBoundAndRestoresProcessState) {
    struct sigaction before{}, after{};
    ASSERT_EQ(::sigaction(SIGPIPE, nullptr, &before), 0);
    CapturedStdout captured;
    const auto flags = ::fcntl(STDOUT_FILENO, F_GETFL);
    std::string payload(max_stdout_payload_bytes, 'x');
    payload.back() = '\n';
    bool ready{}, written{}, oversized{}, finished{}, finished_twice{};
    {
        BoundedStdout writer;
        ready = writer.ready();
        oversized = writer.write_payload(std::string(max_stdout_payload_bytes + 1, 'y'));
        written = writer.write_payload(payload);
        finished = writer.finish();
        finished_twice = writer.finish();
    }
    const auto restored_flags = ::fcntl(STDOUT_FILENO, F_GETFL);
    const auto signal_result = ::sigaction(SIGPIPE, nullptr, &after);
    captured.restore();
    EXPECT_TRUE(ready);
    EXPECT_FALSE(oversized);
    EXPECT_TRUE(written);
    EXPECT_TRUE(finished);
    EXPECT_TRUE(finished_twice);
    EXPECT_EQ(restored_flags, flags);
    EXPECT_EQ(signal_result, 0);
    EXPECT_EQ(after.sa_handler, before.sa_handler);
    EXPECT_EQ(captured.bytes(), payload);
}

TEST(ProcessOutput, LabLineLimitIsIndependentOfRawPayloadLimit) {
    CapturedStdout captured;
    bool too_long{}, maximum_line{}, raw{};
    {
        BoundedStdout writer;
        too_long = writer.write_line(std::string(64 * 1024, 'x'));
        maximum_line = writer.write_line(std::string(64 * 1024 - 1, 'l'));
        raw = writer.write_payload(std::string(96 * 1024, 'r'));
    }
    captured.restore();
    EXPECT_FALSE(too_long);
    EXPECT_TRUE(maximum_line);
    EXPECT_TRUE(raw);
    EXPECT_EQ(captured.bytes(), std::string(64 * 1024 - 1, 'l') + '\n' + std::string(96 * 1024, 'r'));
}
}  // namespace
