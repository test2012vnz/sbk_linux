#include "bounded_executor.hpp"
#include "strict_json.hpp"
#include <sbk_edge/manager/web/secure_input.hpp>
#include <gtest/gtest.h>
#include <atomic>
#include <future>
#include <fstream>
#include <nlohmann/json-schema.hpp>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::manager::web::test {
using namespace std::chrono_literals;
TEST(WebBoundary, PrivateInputRejectsLinksModesSpecialFilesSizeAndNull) {
    struct Root {
        std::filesystem::path path;
        ~Root() {
            if (path.parent_path() == "/tmp" && path.filename().string().starts_with("pl10-input-")) {
                std::filesystem::remove_all(path);
            }
        }
    } root;
    char pattern[] = "/tmp/pl10-input-XXXXXX";
    const auto created = ::mkdtemp(pattern);
    ASSERT_NE(created, nullptr);
    root.path = created;
    const auto file = root.path / "secret";
    { std::ofstream stream(file); stream << "content"; }
    ASSERT_EQ(::chmod(file.c_str(), 0600), 0);
    EXPECT_EQ(SecureInput(file, 8).contents(), "content");
    EXPECT_THROW(SecureInput(file, 4), std::runtime_error);
    ASSERT_EQ(::chmod(file.c_str(), 0644), 0);
    EXPECT_THROW(SecureInput(file, 8), std::runtime_error);
    EXPECT_EQ(SecureInput(file, 8, false).contents(), "content");
    ASSERT_EQ(::chmod(file.c_str(), 0600), 0);
    std::filesystem::create_symlink(file, root.path / "link");
    EXPECT_THROW(SecureInput(root.path / "link", 8), std::runtime_error);
    ASSERT_EQ(::mkfifo((root.path / "pipe").c_str(), 0600), 0);
    EXPECT_THROW(SecureInput(root.path / "pipe", 8), std::runtime_error);
    const auto embedded = file.string() + std::string(1, '\0') + "ignored";
    EXPECT_THROW(SecureInput(embedded, 8), std::runtime_error);
    EXPECT_THROW(SecureInput("relative", 8), std::runtime_error);
}
TEST(WebBoundary, StartupConfigurationSchemaRejectsUnsafeValues) {
    using Json = nlohmann::json;
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/manager-web-v1.schema.json");
    ASSERT_TRUE(input.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(input));
    Json settings{{"schema_version", 1}, {"listen_port", 8443}, {"origin", "https://localhost:8443"},
        {"tls_cert_file", "/srv/web/tls.pem"}, {"tls_key_file", "/srv/web/tls.key"},
        {"auth_file", "/srv/web/users.json"}, {"web_file", "/srv/web/web.html"},
        {"session_ttl_seconds", 900}, {"session_idle_seconds", 300},
        {"runtime", {{"endpoint_directory", "/srv/ipc"}, {"secret_key_file", "/srv/ipc/manager.secret"},
            {"public_key_file", "/srv/ipc/manager.public"}, {"server_key_file", "/srv/ipc/runtime.public"},
            {"resource_profile", "standard"}}}};
    EXPECT_NO_THROW((void)validator.validate(settings));
    settings["listen_port"] = 4294975739ULL;
    EXPECT_THROW((void)validator.validate(settings), std::exception);
    settings["listen_port"] = 8443;
    settings["origin"] = "http://localhost:8443";
    EXPECT_THROW((void)validator.validate(settings), std::exception);
    settings["origin"] = "https://192.0.2.1:8443";
    EXPECT_THROW((void)validator.validate(settings), std::exception);
    settings["lan"] = {{"interface", "eth1"}, {"address", "192.0.2.1"}};
    EXPECT_NO_THROW((void)validator.validate(settings));
    settings["ota_upload"] = {{"socket", "/run/ota.sock"}, {"uid", 1000}};
    EXPECT_THROW((void)validator.validate(settings), std::exception);
    settings.erase("ota_upload");
    settings["lan"]["interface"] = "interface-is-too-long";
    EXPECT_THROW((void)validator.validate(settings), std::exception);
}
TEST(WebBoundary, StrictJsonRejectsDuplicatesSyntaxAndDeepNesting) {
    EXPECT_EQ(detail::parse_web_json(R"({"a":[{"b":1},{"b":2}]})")["a"].size(), 2);
    EXPECT_THROW(detail::parse_web_json(R"({"role":"viewer","role":"admin"})"), detail::WebJsonError);
    EXPECT_THROW(detail::parse_web_json(R"({"a":{"b":1,"b":2}})"), detail::WebJsonError);
    EXPECT_THROW(detail::parse_web_json("{broken"), detail::WebJsonError);
    EXPECT_THROW(detail::parse_web_json(std::string(18, '[') + "0" + std::string(18, ']')), detail::WebJsonError);
}
TEST(WebBoundary, PartialThreadStartupJoinsBeforeRethrow) {
    unsigned calls = 0;
    std::atomic<unsigned> exited{};
    EXPECT_THROW(detail::Executor([&](detail::Executor::Work work) {
        if (++calls == 2) { throw std::runtime_error("injected_thread_start_failure"); }
        return std::thread([&, work = std::move(work)] { work(); ++exited; });
    }), std::runtime_error);
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(exited, 1);
}
TEST(WebBoundary, QueueIsBoundedAndStopDrainsAndClosesAdmission) {
    detail::Executor executor;
    std::promise<void> release;
    const auto ready = release.get_future().share();
    std::atomic<unsigned> completed{};
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_TRUE(executor.submit([&] { ready.wait(); ++completed; }));
    }
    EXPECT_FALSE(executor.submit([] {}));
    release.set_value();
    executor.stop();
    executor.stop();
    EXPECT_EQ(completed, 4);
    EXPECT_FALSE(executor.submit([] {}));
}
}  // namespace sbk::edge::manager::web::test
