#include <sbk_edge/manager/web/spa_assets.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace sbk::edge::manager::web;
namespace fs = std::filesystem;

void write_file(const fs::path& path, const std::string& body) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

std::size_t open_fd_count() {
    std::size_t n = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator("/proc/self/fd")) { ++n; }
    return n;
}

class SpaAssetsTest : public ::testing::Test {
protected:
    void SetUp() override {
        const char* base = std::getenv("TMPDIR");
        base_ = fs::path(base != nullptr ? base : "/tmp") / ("sbk-spa-" + std::to_string(::getpid()) + "-" +
            ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(base_);
        root_ = base_ / "dist";
        write_file(root_ / "index.html", "<!doctype html><title>HelioGate</title>");
        write_file(root_ / "assets/app-abc123.js", "console.log(1);");
        write_file(root_ / "assets/style-def456.css", "body{}");
        write_file(root_ / "assets/font.woff2", "wOF2");
        write_file(root_ / "assets/logo.svg", "<svg/>");
        write_file(root_ / "assets/pic.png", "PNG");
        write_file(root_ / "assets/shell.sh", "#!/bin/sh");
        write_file(root_ / ".env", "SECRET=1");
        write_file(root_ / "favicon.ico", "ico");
        write_file(base_ / "secret.txt", "outside");
        write_file(base_ / "secret.js", "outside");
    }
    void TearDown() override { fs::remove_all(base_); }
    fs::path base_, root_;
};

TEST_F(SpaAssetsTest, ServesIndexAndAllSpaRoutesWithStrictCsp) {
    SpaAssetServer server(root_);
    for (const char* path : {"/", "/ports", "/settings", "/commissioning", "/ota", "/support", "/login", "/status"}) {
        const auto r = server.serve("GET", path);
        EXPECT_EQ(r.status, 200) << path;
        EXPECT_EQ(r.content_type, "text/html; charset=utf-8");
        EXPECT_EQ(r.cache_control, "no-store");
        EXPECT_EQ(r.csp, spa_csp_header);
        EXPECT_NE(r.body.find("HelioGate"), std::string::npos);
    }
    const auto script_src = std::string(spa_csp_header).substr(std::string(spa_csp_header).find("script-src"));
    EXPECT_EQ(script_src.substr(0, script_src.find(';')), "script-src 'self'");
    EXPECT_EQ(std::string(spa_csp_header).find("http"), std::string::npos);
    EXPECT_FALSE(server.is_spa_route("/api"));
    EXPECT_FALSE(server.is_spa_route("/api/v1/x"));
    EXPECT_FALSE(server.is_spa_route("/assets/x"));
    EXPECT_FALSE(server.is_spa_route("/../ports"));
    EXPECT_FALSE(server.is_spa_route("/unknown"));
}

TEST_F(SpaAssetsTest, ServesHashedAssetsWithCorrectMimeAndCacheControl) {
    SpaAssetServer server(root_);
    const struct { const char* path; const char* type; } cases[] = {
        {"/assets/app-abc123.js", "text/javascript; charset=utf-8"}, {"/assets/style-def456.css", "text/css; charset=utf-8"},
        {"/assets/font.woff2", "font/woff2"}, {"/assets/logo.svg", "image/svg+xml"}, {"/assets/pic.png", "image/png"}};
    for (const auto& c : cases) {
        const auto r = server.serve("GET", c.path);
        EXPECT_EQ(r.status, 200) << c.path;
        EXPECT_EQ(r.content_type, c.type);
        EXPECT_EQ(r.cache_control, "public, max-age=31536000, immutable");
    }
    const auto q = server.serve("GET", "/assets/app-abc123.js?v=1");
    EXPECT_EQ(q.status, 200);
    EXPECT_EQ(q.body, "console.log(1);");
    const auto icon = server.serve("GET", "/favicon.ico");
    EXPECT_EQ(icon.status, 200);
    EXPECT_EQ(icon.cache_control, "no-cache");
}

TEST_F(SpaAssetsTest, BlocksApiFallbackAndWrongMethods) {
    SpaAssetServer server(root_);
    EXPECT_EQ(server.serve("GET", "/api/v1/unknown").status, 404);
    EXPECT_EQ(server.serve("GET", "/api").status, 404);
    EXPECT_EQ(server.serve("GET", "/assets/missing.js").status, 404);
    EXPECT_EQ(server.serve("GET", "/assets").status, 404);
    EXPECT_EQ(server.serve("GET", "/nothing-here").status, 404);
    EXPECT_NE(server.serve("GET", "/api/v1/unknown").body.find("not_found"), std::string::npos);
    EXPECT_EQ(server.serve("POST", "/").status, 405);
    EXPECT_EQ(server.serve("DELETE", "/assets/app-abc123.js").status, 405);
    EXPECT_NE(server.serve("POST", "/").body.find("method_not_allowed"), std::string::npos);
}

TEST_F(SpaAssetsTest, BlocksPathTraversalSymlinkEscapeDotfilesAndUnknownExtensions) {
    fs::create_symlink(base_ / "secret.js", root_ / "assets/link.js");
    fs::create_symlink(base_, root_ / "assets/dir");
    fs::create_symlink(base_ / "secret.txt", root_ / "index-link.html");
    fs::create_symlink(root_, base_ / "dist-link");
    SpaAssetServer server(root_);
    for (const char* path : {"/../secret.txt", "/assets/../../etc/passwd", "/assets/%2e%2e/secret", "/assets/a\\b.js",
             "", "assets/app-abc123.js", "/assets/app\x01.js"}) {
        EXPECT_EQ(server.serve("GET", path).status, 400) << path;
    }
    EXPECT_EQ(server.serve("GET", std::string_view("/assets/a\0b.js", 14)).status, 400);
    EXPECT_EQ(server.serve("GET", "/" + std::string(300, 'a')).status, 400);
    for (const char* path : {"/assets/link.js", "/assets/dir/secret.js", "/index-link.html", "/.env", "/assets/.env",
             "/assets/shell.sh", "/assets/noext", "/a/b/c/d/e.js"}) {
        EXPECT_EQ(server.serve("GET", path).status, 404) << path;
    }
    EXPECT_THROW(SpaAssetServer(base_ / "dist-link"), std::runtime_error);
}

TEST_F(SpaAssetsTest, RejectsOversizedAssetAndInvalidRoot) {
    write_file(root_ / "assets/big.js", std::string(1025, 'x'));
    SpaAssetServer server(root_, 1024);
    const auto big = server.serve("GET", "/assets/big.js");
    EXPECT_EQ(big.status, 413);
    EXPECT_NE(big.body.find("asset_too_large"), std::string::npos);
    EXPECT_EQ(server.serve("GET", "/assets/app-abc123.js").status, 200);
    EXPECT_THROW(SpaAssetServer(base_ / "missing"), std::runtime_error);
    fs::create_directories(base_ / "empty");
    EXPECT_THROW(SpaAssetServer(base_ / "empty"), std::runtime_error);
    fs::create_directories(base_ / "dirindex/index.html");
    EXPECT_THROW(SpaAssetServer(base_ / "dirindex"), std::runtime_error);
    EXPECT_THROW(SpaAssetServer(root_ / "index.html"), std::runtime_error);
    write_file(base_ / "tiny/index.html", std::string(2000, 'x'));
    SpaAssetServer tiny(base_ / "tiny", 1024);
    EXPECT_EQ(tiny.serve("GET", "/").status, 413);
}

TEST_F(SpaAssetsTest, ConcurrentAssetReadsTSan) {
    const auto before = open_fd_count();
    {
        SpaAssetServer server(root_);
        std::atomic<int> failures{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&server, &failures] {
                for (int i = 0; i < 200; ++i) {
                    if (server.serve("GET", "/").status != 200) { ++failures; }
                    if (server.serve("GET", "/assets/app-abc123.js").status != 200) { ++failures; }
                    if (server.serve("GET", "/assets/font.woff2").status != 200) { ++failures; }
                    if (server.serve("GET", "/assets/../../etc/passwd").status != 400) { ++failures; }
                }
            });
        }
        for (auto& thread : threads) { thread.join(); }
        EXPECT_EQ(failures.load(), 0);
    }
    EXPECT_EQ(open_fd_count(), before);
}

}  // namespace
