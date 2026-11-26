#include <sbk_edge/storage/file_config_store.hpp>
#include "support/durable_test_support.hpp"
#include <nlohmann/json.hpp>

#include <iostream>
#include <unistd.h>

namespace {
using namespace sbk::edge::storage;
using namespace file_test;
using Json = nlohmann::json;
std::string outcome(StoreOutcome value) {
    switch (value) {
    case StoreOutcome::loaded: return "loaded";
    case StoreOutcome::saved: return "saved";
    case StoreOutcome::no_change: return "no_change";
    case StoreOutcome::not_initialized: return "not_initialized";
    case StoreOutcome::not_committed: return "not_committed";
    case StoreOutcome::commit_indeterminate: return "indeterminate";
    case StoreOutcome::conflict: return "conflict";
    case StoreOutcome::invalid_input: return "invalid";
    case StoreOutcome::unsupported: return "unsupported";
    case StoreOutcome::capacity: return "capacity";
    case StoreOutcome::io_failed: return "io_failed";
    case StoreOutcome::recovery_required: return "recovery_required";
    case StoreOutcome::maintenance: return "maintenance";
    case StoreOutcome::cancelled: return "cancelled";
    case StoreOutcome::revision_exhausted: return "revision_exhausted";
    }
    return "invalid";
}
FileConfigCandidate candidate(std::string_view name) {
    return {std::string(64, 'a'), {{"site.json", "lab.site", "1", Json{{"name", name}}.dump()},
                                  {"network.json", "lab.network", "1", R"({"enabled":false})"}}};
}
void output(const StoreResult& r, const FileConfigStore& store) {
    Json value{{"outcome", outcome(r.outcome)}};
    if (auto retained = store.retention_view()) { value["store_format"] = retained->metadata_format; }
    if (r.version) { value["revision"] = std::to_string(r.version->revision); }
    if (r.snapshot) {
        value["generation_format"] = r.snapshot->metadata_format;
        value["attributed"] = r.snapshot->change_context.has_value();
        for (const auto& f : r.snapshot->files) { if (f.name == "site.json") { value["name"] = Json::parse(f.bytes).at("name"); } }
    }
    std::cout << value.dump() << std::endl;
}
}
int main(int argc, char** argv) {
    if (argc < 3) { return 2; }
    try {
        auto opened = sbk::edge::platform::linux::open_durable_files(argv[2]);
        if (!opened.ok()) { std::cout << Json{{"outcome", opened.error == FileError::locked ? "locked" : "open_failed"}}.dump() << std::endl; return 3; }
        const std::string mode(argv[1]);
        if (mode == "hold") { std::cout << "LOCKED" << std::endl; for (;;) { ::pause(); } }
        auto control = std::make_shared<FaultControl>();
        unsigned journals = 0;
        bool armed = mode == "init" || mode == "init2";
        bool store_replaced = false;
        const std::string phase = argc > 4 ? argv[4] : "";
        control->observe = [&](auto method, auto path, bool after) {
            if (!after || !armed) { return; }
            if (method == "replace" && path == "store.json") { store_replaced = true; }
            if (method == "replace" && path == "operations.json") { ++journals; }
            const bool hit = (phase == "document" && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) ||
                             (phase == "generation" && method == "publish") ||
                             (phase == "binding" && method == "replace" && path == "bindings/local.json") ||
                             (phase == "binding-sync" && method == "sync" && path == "bindings") ||
                             (phase == "terminal" && method == "replace" && path == "operations.json" && journals == 2) ||
                             (phase == "store" && method == "replace" && path == "store.json") ||
                             (phase == "store-sync" && method == "sync" && path.empty() && store_replaced);
            if (hit) { std::cout << "PHASE " << phase << std::endl; for (;;) { ::pause(); } }
        };
        FileConfigStore store(std::make_unique<FaultFiles>(std::move(opened.files), control));
        const ChangeContext change{identifier(10), ChangeSource::local_cli, identifier(11)};
        if (mode == "init") { output(store.initialize("local", identifier(1), identifier(2), candidate("alpha"), identifier(3)), store); return 0; }
        if (mode == "init2") { output(store.initialize_audited("local", identifier(1), identifier(2), candidate("alpha"), identifier(3), change), store); return 0; }
        auto loaded = store.open("local");
        if (mode == "read" || loaded.outcome != StoreOutcome::loaded) { output(loaded, store); return 0; }
        if (mode == "gc") { output(store.collect_garbage(), store); return 0; }
        if (mode == "upgrade2") { armed = true; output(store.upgrade_metadata_v2(loaded.snapshot->version, change), store); return 0; }
        if ((mode == "commit" || mode == "commit2") && argc > 3) {
            armed = true;
            output(mode == "commit" ? store.commit(candidate(argv[3]), loaded.snapshot->version, identifier(4)) :
                store.commit_audited(candidate(argv[3]), loaded.snapshot->version, identifier(4), change), store);
            return 0;
        }
        return 2;
    } catch (...) { std::cout << "{\"outcome\":\"exception\"}" << std::endl; return 4; }
}
