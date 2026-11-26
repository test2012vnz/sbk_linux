#include "manager/reset_fixture.hpp"
#include <csignal>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace reset_test;
storage::ConfigVersion version(const Json& j) {
    return {j.at("store_id"), j.at("binding_id"), j.at("config_epoch"), std::stoull(j.at("revision").get<std::string>()), j.at("generation_id")};
}
void output(Harness& h, OwnerOutcome outcome) {
    auto view = h.view();
    const auto deadline = Clock::now() + 2s;
    while (!view.lease && Clock::now() < deadline) { std::this_thread::sleep_for(1ms); view = h.view(); }
    if (!view.lease) { throw std::runtime_error("missing lab reset status"); }
    const auto& v = view.lease.view();
    Json result{{"outcome", static_cast<unsigned>(outcome)}, {"authoritative", v.authoritative()},
        {"phase", static_cast<unsigned>(v.status().reset.phase)}, {"instance", id_text(v.status().instance)}};
    if (v.version()) { result["epoch"] = v.version()->config_epoch; result["revision"] = std::to_string(v.version()->revision); result["store_id"] = v.version()->store_id; }
    if (v.site()) { result["uncommissioned"] = !v.site()->site_id; result["name"] = v.site()->display_name; }
    if (v.authoritative()) { result["store_format"] = v.metadata_format(); result["confirmed"] = v.confirmed_version() != nullptr; }
    std::cout << result.dump() << std::endl;
}
}
int main(int argc, char** argv) {
    if (argc != 3) { return 2; }
    try {
        const std::string mode(argv[1]); const std::filesystem::path root(argv[2]);
        struct stat st{};
        if (::lstat(root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 07777U) != 0700) { return 3; }
        const auto config = root / "config";
        if (::lstat(config.c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) { return 3; }
        Harness h(config_directory(root)); h.real_identities = true;
        const auto sentinel = root / "site-state.json";
        auto environment = std::make_shared<LabResetEnvironment>(h, sentinel, true);
        environment->allow.store(mode != "read" && mode != "hold"); h.reset_environment = environment;
        h.start();
        if (mode == "hold") { std::cout << "HELD" << std::endl; for (;;) { ::pause(); } }
        if (mode == "init") {
            const auto result = h.provision(); if (result.outcome != OwnerOutcome::saved) { return 4; }
            file_test::put(root / "factory-identity.json", "lab factory identity"); file_test::put(sentinel, "lab site history");
            output(h, result.outcome); return 0;
        }
        if (mode == "read") { output(h, OwnerOutcome::loaded); return 0; }
        if (mode == "recover") { await_ready(h); output(h, OwnerOutcome::reset_completed); return 0; }
        if (mode == "save") {
            const auto result = h.wait(h.save_async("new commissioning", h.version(), 500));
            if (result.outcome != OwnerOutcome::saved) { return 4; }
            file_test::put(sentinel, "new site history"); output(h, result.outcome); return 0;
        }
        if (mode != "reset" && mode != "reset2" && mode != "retry" && !mode.starts_with("reset-stop-")) { return 2; }
        if (mode.starts_with("reset-stop-")) {
            const auto boundary = mode.substr(11);
            h.faults->observe = [&, boundary](std::string_view method, std::string_view path, bool after) {
                if (!after) { return; }
                bool hit = (boundary == "fence" && method == "replace" && path == "store.json") ||
                    (boundary == "binding" && method == "replace" && path == "bindings/local.json") ||
                    (boundary == "cleanup" && method == "unlink" && path.starts_with("generations/"));
                if (method == "replace" && path == "reset-state.json") {
                    const auto record = Json::parse(file_test::get(h.root / "reset-state.json"));
                    const auto& pending = record.at("state").at("pending");
                    hit = hit || (boundary == "intent" && !pending.is_null() && pending.at("phase") == "prepared") ||
                        (boundary == "complete" && pending.is_null());
                }
                if (hit) { std::cout << "BOUNDARY " << boundary << std::endl; ::raise(SIGSTOP); }
            };
        }
        auto expected = h.version(); unsigned operation = mode == "reset2" ? 401 : 400;
        if (mode == "retry") {
            const auto summary = Json::parse(file_test::get(h.root / "reset-state.json")).at("state").at("completed");
            expected = version(summary.at("expected")); operation = 400;
        }
        const auto result = h.wait(h.owner->factory_reset(request(expected, operation)));
        if (result.outcome != OwnerOutcome::reset_completed) { output(h, result.outcome); return 4; }
        output(h, result.outcome); return 0;
    } catch (const std::exception& e) {
        // This executable is a test probe; no payload or private state is echoed.
        (void)e; std::cout << "{\"probe_error\":true}" << std::endl; return 5;
    }
}
