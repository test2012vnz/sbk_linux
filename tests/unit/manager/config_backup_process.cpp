#include <sbk_edge/manager/config_backup_restore.hpp>
#include <sbk_edge/manager/config_backup_server.hpp>
#include "config_apply_state.hpp"
#include "owner_fixture.hpp"

#include <iostream>
#include <limits>
#include <unistd.h>

namespace {
using namespace owner_test;
constexpr unsigned restore_operation = 31;

const char* name(BackupStatus status) {
    switch (status) {
    case BackupStatus::ready: return "ready";
    case BackupStatus::denied: return "denied";
    case BackupStatus::wrong_board: return "wrong_board";
    case BackupStatus::wrong_store: return "wrong_store";
    case BackupStatus::unsupported: return "unsupported";
    case BackupStatus::integrity_error: return "integrity_error";
    case BackupStatus::network_changed: return "network_changed";
    case BackupStatus::storage_missing: return "storage_missing";
    case BackupStatus::invalid: return "invalid";
    case BackupStatus::capacity: return "capacity";
    case BackupStatus::conflict: return "conflict";
    default: return "unavailable";
    }
}
const char* name(OwnerOutcome outcome) {
    switch (outcome) {
    case OwnerOutcome::saved: return "saved";
    case OwnerOutcome::no_change: return "no_change";
    case OwnerOutcome::not_committed: return "not_committed";
    case OwnerOutcome::operation_unknown: return "operation_unknown";
    case OwnerOutcome::conflict: return "conflict";
    case OwnerOutcome::denied: return "denied";
    case OwnerOutcome::capacity: return "capacity";
    case OwnerOutcome::unavailable: return "unavailable";
    default: return "error";
    }
}

OwnerOutcome save(Harness& lab, bool initial, std::string_view display_name, std::string_view history_volume,
    bool restrict_to_site_storage = false) {
    auto desired = lab.site;
    desired["display_name"] = display_name;
    const auto site_bytes = desired.dump();
    const auto network_bytes = lab.network.dump();
    const auto storage = Json{{"schema_version", 1}, {"stores", {{"history", {{"volume", history_volume}}}}}}.dump();
    const std::array docs{config::SiteConfigInput{"site.json", site_bytes}, config::SiteConfigInput{"network.json", network_bytes},
        config::SiteConfigInput{"storage.json", storage}};
    auto request = lab.request(initial ? OwnerAction::provision : OwnerAction::save, initial ? 3 :
        static_cast<unsigned>(lab.version().revision) + 10, initial ? factory() : admin());
    const auto expected = initial ? storage::ConfigVersion{} : lab.version();
    request.expected = initial ? nullptr : &expected;
    request.documents = docs;
    request.restore_site_storage = restrict_to_site_storage;
    return lab.call(request).outcome;
}

void confirm(Harness& lab) {
    for (const auto participant : {Participant::site, Participant::network}) {
        const auto offset = static_cast<unsigned>(participant);
        const ParticipantSession session{participant, id(50 + offset)};
        auto request = lab.request(OwnerAction::register_session, 80 + offset);
        request.session = &session;
        if (participant == Participant::network && lab.allow_network_v2_lab) {
            request.session_lifetime = std::make_shared<detail::ParticipantLifetime>(Clock::now() + 30s, true);
        }
        if (lab.call(request).outcome != OwnerOutcome::accepted) { throw std::runtime_error("fixture session rejected"); }
    }
    const auto began = lab.apply_start();
    auto site = lab.owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto network = lab.owner->take_apply(peer(Participant::network), {Participant::network, id(51)});
    if (began.outcome != OwnerOutcome::accepted || !site || !network || lab.receipt(site.envelope()).outcome != OwnerOutcome::accepted ||
        lab.receipt(network.envelope()).outcome != OwnerOutcome::accepted) { throw std::runtime_error("fixture apply failed"); }
    lab.authority->confirm_allowed.store(true);
    auto request = lab.request(OwnerAction::confirm, 150);
    const auto expected = lab.version();
    request.expected = &expected;
    request.apply_id = began.apply_id;
    if (lab.call(request).outcome != OwnerOutcome::saved) { throw std::runtime_error("fixture confirm failed"); }
}

Json state(Harness& lab) {
    const auto current = lab.view();
    const auto& view = current.lease.view();
    if (!view.authoritative()) { throw std::runtime_error("fixture view not authoritative"); }
    Json result{{"site", view.site()->display_name}, {"history_sd", view.storage()->history == config::StorageVolume::sd_data},
        {"revision", view.version()->revision}, {"generation", view.version()->generation_id},
        {"confirmed", view.confirmed_version() ? view.confirmed_version()->revision : 0},
        {"applied", view.status().apply_phase == ApplyPhase::applied}};
    for (const auto& doc : view.documents()) { if (doc.name == "network.json") { result["network"] = doc.bytes; } }
    return result;
}

void fault(Harness& lab, std::string_view phase) {
    if (phase == "enospc") {
        lab.faults->fault = [](auto method, auto path, bool after) -> std::optional<platform::FileError> {
            if (!after && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) {
                return platform::FileError::no_space;
            }
            return {};
        };
        return;
    }
    lab.faults->observe = [phase, journals = 0](auto method, auto path, bool after) mutable {
        if (!after) { return; }
        if (method == "replace" && path == "operations.json") { ++journals; }
        const bool hit = (phase == "document" && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) ||
            (phase == "generation" && method == "publish") ||
            (phase == "binding" && method == "replace" && path == "bindings/local.json") ||
            (phase == "binding-sync" && method == "sync" && path == "bindings") ||
            (phase == "terminal" && method == "replace" && path == "operations.json" && journals == 2);
        if (hit) { std::cout << "PHASE " << phase << std::endl; for (;;) { ::pause(); } }
    };
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) { return 2; }
    try {
        const std::string_view mode = argv[1];
        const std::string_view option = argc > 4 ? argv[4] : "";
        Harness lab(argv[2]);
        if (option.starts_with("v2")) {
            lab.allow_network_v2_lab = true;
            lab.authority->network_v2_compatible.store(option != "v2-denied");
            lab.network = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) /
                "tests/fixtures/config/site/network-v2-2eth.json"));
        }
        lab.real_identities = true;
        std::shared_ptr<ConfigBackupWebAuthority> web;
        if (mode == "serve-web") {
            web = std::make_shared<ConfigBackupWebAuthority>(lab.authority);
            lab.make_owner({}, "local", web);
        }
        lab.start();
        const auto package = std::filesystem::path(argv[3]);
        if (mode == "serve-web") {
            const auto uid = std::stoul(std::string(option));
            if (uid >= std::numeric_limits<uid_t>::max()) { return 4; }
            if (argc > 5) { fault(lab, argv[5]); }
            ConfigBackupServer server({package.string(), static_cast<uid_t>(uid)}, *lab.owner, web, lab.hardware, id(51));
            std::cout << "READY" << std::endl;
            for (;;) { ::pause(); }
        }
        ConfigBackupRestore adapter(*lab.owner, lab.authority, lab.hardware, option == "other-board" ? id(52) : id(51));
        Json result = Json::object();
        if (mode == "setup" || mode == "init-web") {
            if (save(lab, true, "backup-site", "sd_data") != OwnerOutcome::saved) { return 4; }
            confirm(lab);
            if (mode == "setup") {
                const auto backup = adapter.export_confirmed(admin());
                if (backup.status != BackupStatus::ready) { return 4; }
                file_test::put(package, backup.bytes);
                if (save(lab, false, "current-site", "emmc_userdata") != OwnerOutcome::saved) { return 4; }
                result["unconfirmed_export"] = name(adapter.export_confirmed(admin()).status);
            }
        } else if (mode == "change-web") {
            if (save(lab, false, "current-site", "emmc_userdata") != OwnerOutcome::saved) { return 4; }
        } else if (mode == "network-guard") {
            for (auto& port : lab.network.at("ethernet")) {
                if (port.at("role") == "lan") { port.at("ipv4").at("address") = "192.168.10.2"; }
            }
            result["outcome"] = name(save(lab, false, "changed", "sd_data", true));
        } else if (mode == "query") {
            const auto operation = lab.call(lab.request(OwnerAction::query_operation, restore_operation));
            result["outcome"] = name(operation.outcome);
            result["attributed"] = operation.change_context && operation.change_context->actor_id == file_test::identifier(10);
        } else if (mode == "restore" || mode == "preview") {
            const auto before = lab.faults->mutations;
            const auto auth = option == "denied" ? AuthContext{id(299)} : admin();
            const auto operation = option == "new-operation" ? restore_operation + 1 : restore_operation;
            const auto preview = adapter.preview(auth, file_test::get(package), id(operation), id(operation + 10000));
            result = {{"status", name(preview.status)}, {"site_changed", preview.site_changed}, {"storage_changed", preview.storage_changed},
                {"network_changed", preview.network_changed}, {"preview_writes", lab.faults->mutations - before}};
            if (mode == "restore" && preview.ticket) {
                if (option == "stale" && save(lab, false, "newer-site", "emmc_userdata") != OwnerOutcome::saved) { return 4; }
                fault(lab, option);
                const auto save_result = [&](AuthContext actor) {
                    auto queued = adapter.restore(actor, *preview.ticket);
                    return queued.handle ? lab.wait(std::move(queued)).outcome : queued.outcome;
                };
                result["outcome"] = name(save_result(option == "other-session" ? operator_two() : admin()));
                if (option == "retry") { result["retry"] = name(save_result(admin())); }
            }
        } else if (mode != "read") { return 2; }
        result["state"] = state(lab);
        std::cout << result.dump() << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 3;
    }
}
