#include <sbk_edge/manager/polling_owner.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include "support/durable_test_support.hpp"
#include "development_reset.hpp"
#include "owner_fixture.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <nlohmann/json.hpp>
#include <thread>
#include <semaphore>
#ifdef SBK_EDGE_TEST_RUNTIME_POLLING
#include <sbk_edge/runtime/polling_apply.hpp>
#include <sbk_edge/ipc/query.hpp>
#endif

namespace {
using namespace sbk::edge;
namespace mc = ipc::manager_config;
using Json = nlohmann::json;
using namespace std::chrono_literals;
ipc::Uuid id(unsigned char value) { ipc::Uuid result{}; result.back() = value; return result; }
struct Inputs {
    file_test::TempRoot root;
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::shared_ptr<const config::PollingProfileCatalog> catalog;
    Json logical;
    Inputs() {
        const auto source = std::filesystem::path(SBK_EDGE_SOURCE_ROOT);
        hardware = config::HardwareConfigLoader{}.load_profile_file(source / "configs/lab/lab-2rs485-2eth.hardware.json").profile;
        file_test::put(root.path / "catalog.json", Json{{"schema_version", 1}, {"profiles", Json::array({
            {{"id", "schneider.pm5300"}, {"revision", 1}, {"path", (source / "configs/device-profiles/schneider-pm5300-v1.json").string()}}})}}.dump());
        catalog = std::make_shared<const config::PollingProfileCatalog>(root.path / "catalog.json");
        logical = {{"schema_version", 1}, {"poll_interval_ms", 200}, {"max_age_ms", 1000}, {"max_skew_ms", 500},
            {"tcp_endpoints", Json::array()}, {"devices", Json::array({{{"id", 101}, {"role", "pcc"},
            {"profile", {{"id", "schneider.pm5300"}, {"revision", 1}}}, {"transport", "rtu"}, {"endpoint", "rs485_1"},
            {"unit", 1}, {"power_point", "ac.active_power.total"}, {"inverted", false}}})}};
    }
    std::string validate(std::string_view text) { return config::validate_polling_document(text, *hardware, *catalog); }
    std::unique_ptr<manager::PollingConfigOwner> owner(const std::filesystem::path& store, bool factory = true) {
        storage::StoreLimits limits;
        limits.document_bytes = config::polling_document_max_bytes; limits.generation_bytes = 32 * 1024;
        limits.quota_bytes = 2 * 1024 * 1024; limits.free_space_floor_bytes = 64 * 1024;
        limits.retained_generations = 4; limits.operation_records = 32;
        return std::make_unique<manager::PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(file_test::files(store), limits),
            hardware, catalog, factory ? std::optional(logical.dump()) : std::nullopt);
    }
};
TEST(PollingConfig, RejectsMalformedDuplicateUnknownAndPhysicalBinding) {
    Inputs in;
    EXPECT_NO_THROW(in.validate(in.logical.dump()));
    for (const auto& text : {std::string("{"), std::string("{\"schema_version\":1,\"schema_version\":1}"), std::string(16385, ' ')}) {
        EXPECT_THROW(in.validate(text), std::invalid_argument);
    }
    auto candidate = in.logical;
    candidate["devices"][0]["endpoint"] = "missing";
    EXPECT_THROW(in.validate(candidate.dump()), std::invalid_argument);
    candidate = in.logical; candidate["devices"][0]["profile"]["revision"] = 99;
    EXPECT_THROW(in.validate(candidate.dump()), std::invalid_argument);
    candidate = in.logical; candidate["rs485"] = Json::array();
    EXPECT_THROW(in.validate(candidate.dump()), std::invalid_argument);
    candidate = in.logical; candidate["devices"].push_back(candidate["devices"][0]);
    EXPECT_THROW(in.validate(candidate.dump()), std::invalid_argument);
    candidate = in.logical; candidate["poll_interval_ms"] = true;
    EXPECT_THROW(in.validate(candidate.dump()), std::invalid_argument);
}
TEST(PollingConfig, FleetUsesSeparateLogicalStorageAndWireBudgets) {
    Inputs in;
    const auto profile = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/device-profiles/sungrow-sg33cx-v1.json";
    file_test::put(in.root.path / "fleet-catalog.json", Json{{"schema_version", 1}, {"profiles", Json::array({
        {{"id", "sungrow.string-inverter"}, {"revision", 1}, {"path", profile.string()}}})}}.dump());
    in.catalog = std::make_shared<const config::PollingProfileCatalog>(in.root.path / "fleet-catalog.json");
    auto fleet = in.logical;
    auto& devices = fleet["devices"];
    devices[0]["profile"]["id"] = "sungrow.string-inverter";
    devices[0]["role"] = "pv";
    const auto template_device = devices[0];
    for (unsigned unit = 2; unit <= 60; ++unit) {
        auto device = template_device;
        device["id"] = 100 + unit;
        device["unit"] = unit;
        devices.push_back(std::move(device));
    }
    const auto full = fleet;
    devices.erase(devices.begin() + 32, devices.end());
    EXPECT_NO_THROW(in.validate(fleet.dump()));
    fleet["devices"].push_back(full["devices"][32]);
    EXPECT_THROW(in.validate(fleet.dump()), std::invalid_argument);
    fleet = full;
    fleet["schema_version"] = 2;
    const auto input = fleet.dump();
    ASSERT_LT(input.size(), config::polling_document_max_bytes);
    ASSERT_GT(fleet.dump(2).size(), config::polling_document_max_bytes);
    auto restricted = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) /
        "configs/lab/lab-2rs485-2eth.hardware.json"));
    restricted["resource_limits"]["max_configured_devices"] = 59;
    file_test::put(in.root.path / "restricted.json", restricted.dump());
    const auto lower = config::HardwareConfigLoader{}.load_profile_file(in.root.path / "restricted.json");
    ASSERT_TRUE(lower.valid());
    EXPECT_THROW((void)config::validate_polling_document(input, *lower.profile, *in.catalog,
        config::PollingFormat::v2_lab), std::invalid_argument);

    file_test::TempRoot root;
    storage::StoreLimits limits;
    limits.document_bytes = limits.generation_bytes = 32 * 1024;
    manager::PollingConfigOwner owner(std::make_unique<storage::FileConfigStore>(file_test::files(root.path), limits),
        in.hardware, in.catalog, input, false, config::PollingFormat::v2_lab);
    ASSERT_TRUE(owner.current());
    EXPECT_EQ(owner.current()->version.binding_id, "polling-v2");
    EXPECT_EQ(owner.current()->files.front().schema_version, "2");
    EXPECT_GT(owner.current()->files.front().bytes.size(), config::polling_document_max_bytes);
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto reply = owner.handle({"runtime", id(1), id(2), now, now + 5'000'000'000LL, false, false},
        mc::GetPollingConfig{id(3), false});
    ASSERT_TRUE(reply && std::holds_alternative<mc::PollingConfig>(*reply));
    const auto& delivery = std::get<mc::PollingConfig>(*reply);
    EXPECT_EQ(delivery.document, input);
    ipc::Header header;
    header.kind = ipc::MessageKind::reply;
    header.request_id = id(4);
    header.server_instance = id(5);
    header.client_instance = id(6);
    header.host_boot = id(7);
    header.clock = {ipc::ClockMode::time_namespace, 5, 6};
    header.sampled_ns = now;
    header.deadline_ns = now + 5'000'000'000LL;
    const auto wire = mc::encoded_size({header, *reply}, ipc::MessageKind::reply, {32 * 1024, 32 * 1024});
    ASSERT_TRUE(wire.value);
    EXPECT_LT(*wire.value, 32U * 1024U);
    RecordProperty("fleet_wire_bytes", static_cast<int>(*wire.value));
}
TEST(PollingOwner, InvalidInputKeepsAuthorityCasAndExclusiveOwnerSurviveReopen) {
    Inputs in; file_test::TempRoot store;
    auto owner = in.owner(store.path);
    const auto version = owner->current()->version;
    EXPECT_THROW(in.owner(store.path), std::runtime_error);
    EXPECT_EQ(owner->save("{", version).get().outcome, storage::StoreOutcome::invalid_input);
    ASSERT_TRUE(owner->current()); EXPECT_EQ(owner->current()->version, version);
    auto changed = in.logical; changed["poll_interval_ms"] = 250;
    auto stale = version; stale.revision = 0;
    EXPECT_EQ(owner->save(changed.dump(), stale).get().outcome, storage::StoreOutcome::conflict);
    EXPECT_EQ(owner->save(changed.dump(), version).get().outcome, storage::StoreOutcome::saved);
    const auto saved = owner->current()->version;
    owner.reset(); owner = in.owner(store.path, false);
    EXPECT_EQ(owner->current()->version, saved);
}
TEST(PollingCatalog, WorkerCaptureCasStableSampleAndIndependentCredits) {
    Inputs in; file_test::TempRoot root; auto owner = in.owner(root.path); const auto current = owner->current()->version;
    const auto begin = std::chrono::steady_clock::now();
    auto result = owner->inspect_storage(begin + 2s, current).get(); ASSERT_EQ(result.outcome, manager::OwnerOutcome::loaded); ASSERT_TRUE(result.catalog);
    EXPECT_EQ(result.catalog->instance, owner->session_epoch()); EXPECT_EQ(result.catalog->metadata.version, current);
    EXPECT_GE(result.catalog->sampled_at, begin); EXPECT_EQ(result.catalog->metadata.documents.front().name, "devices.json");
    auto stale = current; ++stale.revision; auto conflict = owner->inspect_storage(begin + 2s, stale).get();
    EXPECT_EQ(conflict.outcome, manager::OwnerOutcome::conflict); EXPECT_FALSE(conflict.catalog);
    std::vector<std::shared_ptr<const manager::ConfigCatalogSample>> held{result.catalog}; result.catalog.reset();
    for (unsigned n = 1; n < 8; ++n) { auto sample = owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get(); ASSERT_TRUE(sample.catalog); held.push_back(std::move(sample.catalog)); }
    EXPECT_EQ(owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get().outcome, manager::OwnerOutcome::busy);
    held.erase(held.begin()); EXPECT_TRUE(owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get().catalog);
    const auto producer = owner->session_epoch(); owner.reset(); EXPECT_EQ(held.back()->metadata.version, current); held.clear();
    owner = in.owner(root.path, false); auto reopened = owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get();
    ASSERT_TRUE(reopened.catalog); EXPECT_NE(reopened.catalog->instance, producer); EXPECT_EQ(reopened.catalog->metadata.version, current);
}
TEST(PollingCatalog, ActualInventoryIsOptionalAndIncludesKnownAbsentResetContracts) {
    Inputs in; file_test::TempRoot root; auto owner = in.owner(root.path);
    const auto actual = owner->inspect_storage(std::chrono::steady_clock::now() + 2s, {}, true).get();
    ASSERT_EQ(actual.outcome, manager::OwnerOutcome::loaded); ASSERT_TRUE(actual.catalog); ASSERT_TRUE(actual.catalog->inventory);
    const auto& formats = actual.catalog->inventory->formats;
    const auto reset = std::find_if(formats.begin(), formats.end(), [](const auto& row) { return row.id == "sbk.config.reset"; });
    ASSERT_NE(reset, formats.end()); EXPECT_FALSE(reset->observed);
    const auto legacy = owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get(); ASSERT_TRUE(legacy.catalog); EXPECT_FALSE(legacy.catalog->inventory);
}
TEST(PollingCatalog, StalledStorageOwnerDoesNotAnswerFromCacheAndQueueStaysBounded) {
    Inputs in; file_test::TempRoot root; owner_test::Gate gate;
    auto faults = std::make_shared<file_test::FaultControl>();
    auto files = std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults);
    auto owner = std::make_unique<manager::PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(std::move(files)), in.hardware, in.catalog, in.logical.dump());
    struct Release { owner_test::Gate& gate; ~Release() { gate.release(); } } release{gate};
    faults->observe = [&](auto method, auto, bool after) { if (method == "write" && !after) { gate.block(); } };
    auto changed = in.logical; changed["poll_interval_ms"] = 250;
    auto save = owner->save(changed.dump(), owner->current()->version); gate.wait();
    const auto deadline = std::chrono::steady_clock::now() + 50ms;
    auto pending = owner->inspect_storage(deadline); EXPECT_EQ(pending.wait_for(75ms), std::future_status::timeout);
    std::vector<std::future<manager::OwnerResult>> queued;
    for (unsigned n = 0; n < 3; ++n) { queued.push_back(owner->inspect_storage(std::chrono::steady_clock::now() + 2s)); }
    EXPECT_EQ(owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get().outcome, manager::OwnerOutcome::busy);
    gate.release(); EXPECT_EQ(save.get().outcome, storage::StoreOutcome::saved);
    auto expired = pending.get(); EXPECT_EQ(expired.outcome, manager::OwnerOutcome::cancelled); EXPECT_FALSE(expired.catalog);
    for (auto& request : queued) { auto result = request.get(); EXPECT_EQ(result.outcome, manager::OwnerOutcome::loaded); EXPECT_TRUE(result.catalog); }
}
TEST(PollingOwner, ReceiptsBindPrincipalRuntimeSessionVersionAndConfirmedRecovery) {
    Inputs in; file_test::TempRoot store;
    auto owner = in.owner(store.path);
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    mc::RequestContext context{"runtime", id(1), id(2), now, now + 5'000'000'000LL, false, false};
    auto response = owner->handle(context, mc::GetPollingConfig{id(3), false});
    ASSERT_TRUE(response && std::holds_alternative<mc::PollingConfig>(*response));
    const auto config = std::get<mc::PollingConfig>(*response);
    mc::SubmitPollingReceipt accepted{{config.key, 1, mc::Outcome::accepted}};
    auto wrong = context; wrong.transport_session = id(4);
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(wrong, accepted)));
    wrong = context; wrong.principal = "other";
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(wrong, accepted)));
    auto altered = accepted; ++altered.receipt.key.version.revision;
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(context, altered)));
    EXPECT_TRUE(std::holds_alternative<mc::PollingReceiptAck>(*owner->handle(context, accepted)));
    EXPECT_TRUE(std::holds_alternative<mc::PollingReceiptAck>(*owner->handle(context, accepted)));
    mc::SubmitPollingReceipt applied{{config.key, 2, mc::Outcome::applied}};
    const auto until = std::chrono::steady_clock::now() + 3s;
    do {
        response = owner->handle(context, applied);
        if (response) { break; }
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < until);
    ASSERT_TRUE(response && std::holds_alternative<mc::PollingReceiptAck>(*response));
    owner->tick(now + 2'000'000'000LL);
    EXPECT_EQ(owner->phase(), mc::ApplyPhase::unavailable);
    auto changed = in.logical; changed["poll_interval_ms"] = 250;
    EXPECT_EQ(owner->save(changed.dump(), owner->current()->version).get().outcome, storage::StoreOutcome::saved);
    owner.reset(); owner = in.owner(store.path, false);
    response = owner->handle(context, mc::GetPollingConfig{id(5), true});
    ASSERT_TRUE(response && std::holds_alternative<mc::PollingConfig>(*response));
    EXPECT_EQ(std::get<mc::PollingConfig>(*response).key.version, config.key.version);
    EXPECT_EQ(owner->current()->version.revision, 2);
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(context, applied)));
}
manager::OwnerId reset_id(unsigned value) { return *manager::parse_owner_id(file_test::identifier(value)); }
manager::ResetStepReceipt reset_step(manager::PollingConfigOwner& owner, manager::ResetStepRequest request) {
    const auto deadline = std::chrono::steady_clock::now() + 4s;
    do {
        if (const auto receipt = owner.step(request)) { return *receipt; }
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("polling reset step timeout");
}
TEST(PollingReset, FencePurgeVerifyRotateEpochAndRejectOldCasAndReceipt) {
    Inputs in; file_test::TempRoot root;
    auto owner = in.owner(root.path);
    const auto old = owner->current()->version;
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    mc::RequestContext context{"runtime", id(1), id(2), now, now + 5'000'000'000LL, false, false};
    const auto delivery = std::get<mc::PollingConfig>(*owner->handle(context, mc::GetPollingConfig{id(3), false}));
    const mc::SubmitPollingReceipt accepted{{delivery.key, 1, mc::Outcome::accepted}}, applied{{delivery.key, 2, mc::Outcome::applied}};
    ASSERT_TRUE(std::holds_alternative<mc::PollingReceiptAck>(*owner->handle(context, accepted)));
    const auto confirmed_until = std::chrono::steady_clock::now() + 3s;
    std::optional<mc::Payload> acknowledgement;
    do {
        acknowledgement = owner->handle(context, applied);
        if (acknowledgement) { break; }
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < confirmed_until);
    ASSERT_TRUE(acknowledgement && std::holds_alternative<mc::PollingReceiptAck>(*acknowledgement));
    auto changed = in.logical; changed["poll_interval_ms"] = 300;
    ASSERT_EQ(owner->save(changed.dump(), old).get().outcome, storage::StoreOutcome::saved);
    for (unsigned interval = 310; interval <= 370; interval += 10) {
        changed["poll_interval_ms"] = interval;
        ASSERT_EQ(owner->save(changed.dump(), owner->current()->version).get().outcome, storage::StoreOutcome::saved);
    }
    const auto saved = owner->current()->version;
    manager::ResetStepRequest request{reset_id(81), file_test::identifier(82), file_test::identifier(83), file_test::identifier(84),
        "polling_store", owner->session_epoch(), manager::ResetStep::quiesce, reset_id(85), reset_id(86)};
    ASSERT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
    EXPECT_FALSE(owner->current());
    const auto captured = owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get();
    EXPECT_EQ(captured.outcome, manager::OwnerOutcome::unavailable); EXPECT_FALSE(captured.catalog);
    EXPECT_EQ(owner->save(changed.dump(), saved).get().outcome, storage::StoreOutcome::maintenance);
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(context, mc::GetPollingConfig{id(3), false})));
    request.step = manager::ResetStep::purge;
    ASSERT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
    request.step = manager::ResetStep::verify;
    ASSERT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
    owner->finish_attempt(manager::ResetDisposition::completed);
    const auto until = std::chrono::steady_clock::now() + 3s;
    while (!owner->current() && std::chrono::steady_clock::now() < until) { std::this_thread::sleep_for(1ms); }
    ASSERT_TRUE(owner->current());
    EXPECT_EQ(owner->current()->version.config_epoch, request.new_epoch);
    EXPECT_EQ(owner->current()->version.revision, 1);
    const auto catalog_after_reset = owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get();
    ASSERT_EQ(catalog_after_reset.outcome, manager::OwnerOutcome::loaded); ASSERT_TRUE(catalog_after_reset.catalog);
    EXPECT_EQ(catalog_after_reset.catalog->metadata.store_metadata_format, 3U);
    EXPECT_EQ(catalog_after_reset.catalog->metadata.generation_metadata_format, 2U);
    owner->tick(now + 3'000'000'000LL);
    EXPECT_EQ(owner->phase(), mc::ApplyPhase::unavailable);
    EXPECT_EQ(Json::parse(owner->current()->files[0].bytes)["poll_interval_ms"], 200);
    EXPECT_EQ(owner->save(changed.dump(), saved).get().outcome, storage::StoreOutcome::conflict);
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(context, applied)));
    EXPECT_TRUE(std::holds_alternative<mc::Error>(*owner->handle(context, mc::GetPollingConfig{id(3), true})));
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root.path)) {
        if (entry.path().filename() == "devices.json") { EXPECT_EQ(Json::parse(file_test::get(entry.path()))["poll_interval_ms"], 200); }
    }
    owner.reset(); owner = in.owner(root.path);
    EXPECT_EQ(owner->current()->version.config_epoch, request.new_epoch);
    const auto catalog_after_reopen = owner->inspect_storage(std::chrono::steady_clock::now() + 2s).get();
    ASSERT_TRUE(catalog_after_reopen.catalog); EXPECT_EQ(catalog_after_reopen.catalog->metadata.store_metadata_format, 3U);
}
TEST(PollingReset, InterruptedSecondaryJournalReopensFencedAndResumesSameParentOperation) {
    Inputs in; file_test::TempRoot root;
    const auto faults = std::make_shared<file_test::FaultControl>();
    auto owner = std::make_unique<manager::PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(
        std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults)), in.hardware, in.catalog, in.logical.dump());
    manager::ResetStepRequest request{reset_id(91), file_test::identifier(92), file_test::identifier(93), file_test::identifier(94),
        "polling_store", owner->session_epoch(), manager::ResetStep::quiesce, reset_id(95), reset_id(96)};
    ASSERT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
    bool fired = false;
    faults->fault = [&](std::string_view method, std::string_view path, bool after) -> std::optional<platform::FileError> {
        if (!fired && method == "replace" && path == "store.json" && after) { fired = true; return platform::FileError::io; }
        return {};
    };
    request.step = manager::ResetStep::purge;
    EXPECT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::failed);
    EXPECT_TRUE(fired);
    owner.reset(); owner = in.owner(root.path);
    EXPECT_FALSE(owner->current());
    request.session = owner->session_epoch(); request.attempt = reset_id(97);
    request.step = manager::ResetStep::quiesce;
    ASSERT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
    request.step = manager::ResetStep::purge;
    EXPECT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
    request.step = manager::ResetStep::verify;
    EXPECT_EQ(reset_step(*owner, request).outcome, manager::ResetStepOutcome::done);
}
void confirm_current(manager::PollingConfigOwner& owner) {
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    mc::RequestContext context{"runtime", id(1), id(2), now, now + 5'000'000'000LL, false, false};
    const auto config = std::get<mc::PollingConfig>(*owner.handle(context, mc::GetPollingConfig{id(3), false}));
    (void)owner.handle(context, mc::SubmitPollingReceipt{{config.key, 1, mc::Outcome::accepted}});
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!owner.handle(context, mc::SubmitPollingReceipt{{config.key, 2, mc::Outcome::applied}})) {
        if (std::chrono::steady_clock::now() >= deadline) { throw std::runtime_error("confirm timeout"); }
        std::this_thread::sleep_for(1ms);
    }
}
TEST(PollingReset, PreviousFinishCannotReleaseNewQuiesce) {
    Inputs in; file_test::TempRoot root;
    const auto faults = std::make_shared<file_test::FaultControl>();
    auto owner = std::make_unique<manager::PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(
        std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults)), in.hardware, in.catalog, in.logical.dump());
    confirm_current(*owner);
    manager::ResetStepRequest first{reset_id(501), file_test::identifier(502), file_test::identifier(503), file_test::identifier(504),
        "polling_store", owner->session_epoch(), manager::ResetStep::quiesce, reset_id(505), reset_id(506)};
    ASSERT_EQ(reset_step(*owner, first).outcome, manager::ResetStepOutcome::done);
    struct Block { std::binary_semaphore entered{0}, resume{0}; std::atomic_bool once{true}; };
    const auto block = std::make_shared<Block>();
    faults->observe = [block](std::string_view method, std::string_view path, bool after) {
        if (method == "read" && path.starts_with("bindings/") && after && block->once.exchange(false)) {
            block->entered.release();
            if (!block->resume.try_acquire_for(5s)) { throw std::runtime_error("finish gate timed out"); }
        }
    };
    owner->finish_attempt(manager::ResetDisposition::aborted_before_intent);
    const auto blocked = block->entered.try_acquire_for(2s);
    auto second = first; second.operation = reset_id(507); second.attempt = reset_id(508);
    if (blocked) { (void)owner->step(second); }
    if (blocked) {
        for (unsigned index = 0; index < 32; ++index) {
            auto rejected = owner->save(in.logical.dump(), std::nullopt);
            const auto immediate = rejected.wait_for(0ms) == std::future_status::ready;
            EXPECT_TRUE(immediate);
            if (immediate) { EXPECT_EQ(rejected.get().outcome, storage::StoreOutcome::maintenance); }
        }
    }
    block->resume.release();
    ASSERT_TRUE(blocked);
    EXPECT_EQ(reset_step(*owner, second).outcome, manager::ResetStepOutcome::done);
    EXPECT_FALSE(owner->current());
    EXPECT_EQ(owner->save(in.logical.dump(), std::nullopt).get().outcome, storage::StoreOutcome::maintenance);
}
TEST(DevelopmentReset, AdmissionMustMatchMaintenanceOperation) {
    Inputs in; file_test::TempRoot root;
    const auto source = std::filesystem::path(SBK_EDGE_SOURCE_ROOT);
    const auto site = file_test::get(source / "tests/fixtures/config/site/site.json");
    const auto network = Json{{"schema_version", 1}, {"ethernet", Json::array({
        {{"port_id", "eth_1"}, {"role", "wan"}, {"ipv4", {{"mode", "dhcp"}}}},
        {{"port_id", "eth_2"}, {"role", "lan"}, {"ipv4", {{"mode", "static"}, {"address", "198.51.100.2"}, {"prefix_length", 24}}}}})}}.dump();
    const std::array docs{config::SiteConfigInput{"site.json", site}, config::SiteConfigInput{"network.json", network}};
    const auto defaults = config::SiteConfigLoader{}.load(docs, in.hardware);
    ASSERT_TRUE(defaults.valid());
    const auto proof = in.root.path / "maintenance.json";
    auto boot = file_test::get("/proc/sys/kernel/random/boot_id"); boot.pop_back();
    file_test::put(proof, Json{{"schema_version", 1}, {"token", file_test::identifier(601)}, {"phase", "quiesced"},
        {"boot_id", boot}, {"supervisor_pid", ::getppid()}, {"services", {"runtime", "connector"}}}.dump());
    auto owner = std::shared_ptr<manager::PollingConfigOwner>{in.owner(root.path)};
    manager::development::GatewayResetEnvironment environment(owner, defaults.bundle, proof);
    const auto expected = owner->current()->version;
    const auto admitted = environment.admit({reset_id(602), reset_id(601), &expected, nullptr});
    ASSERT_TRUE(admitted);
    EXPECT_TRUE(admitted->lease->valid());
    EXPECT_FALSE(environment.admit({reset_id(602), reset_id(603), &expected, nullptr}));
    auto marker = Json::parse(file_test::get(proof)); marker["token"] = file_test::identifier(604);
    file_test::put(proof, marker.dump()); ASSERT_TRUE(environment.refresh());
    EXPECT_FALSE(admitted->lease->valid());
    manager::FactoryResetStatus completed;
    completed.phase = manager::ResetRunPhase::completed; completed.operation = reset_id(601);
    EXPECT_FALSE(environment.completed_for(completed));
    completed.operation = reset_id(604); EXPECT_TRUE(environment.completed_for(completed));
    marker["token"] = file_test::identifier(605); marker["phase"] = "aborted";
    file_test::put(proof, marker.dump()); ASSERT_TRUE(environment.refresh());
    EXPECT_FALSE(environment.reset_permitted());
    EXPECT_FALSE(environment.admit({reset_id(602), reset_id(605), &expected, nullptr}));
    EXPECT_TRUE(environment.aborted_for(completed));
    completed.phase = manager::ResetRunPhase::pending;
    EXPECT_FALSE(environment.aborted_for(completed));
}
#ifdef SBK_EDGE_TEST_RUNTIME_POLLING
class ExpiringDelivery final : public mc::Handler {
public:
    explicit ExpiringDelivery(bool late) : late_(late) {}
    std::optional<mc::Payload> handle(const mc::RequestContext& context, const mc::Payload& request) override {
        if (const auto* get = std::get_if<mc::GetPollingConfig>(&request)) {
            const std::string document = "{}";
            const auto digest = mc::polling_document_digest(document);
            return mc::PollingConfig{{{id(1), get->runtime}, id(2), {id(3), "polling-v1", id(4), 1, id(5)},
                *digest.value, context.now_ns + (late_ ? 700'000'000LL : 100'000'000LL)}, {9}, document, mc::ApplyPhase::pending, false};
        }
        if (late_) {
            if (const auto* receipt = std::get_if<mc::SubmitPollingReceipt>(&request)) {
                std::this_thread::sleep_for(300ms);
                return mc::PollingReceiptAck{receipt->receipt};
            }
        }
        return {}; // The Manager does not complete receipt delivery within the attempt.
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
private:
    bool late_{};
};
TEST(PollingApply, ExpiredAttemptRequestsNewProcessInsteadOfRetryingExpiredKeyForever) {
    for (const bool late : {false, true}) {
    SCOPED_TRACE(late);
    Inputs in; file_test::TempRoot endpoint, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server"); ipc::create_lab_keypair(keys.path, "runtime");
    mc::ServerOptions server_options{endpoint.path, keys.path / "server.secret",
        {{keys.path / "runtime.public", "runtime", static_cast<unsigned>(mc::Role::runtime_owner)}},
        std::make_shared<ExpiringDelivery>(late), {}, "test"};
    server_options.enable_polling = true;
    mc::Server server(std::move(server_options)); server.start();
    runtime::PollingApply apply(in.hardware, domain::RuntimeEpoch{id(6)}, in.catalog, {},
        {endpoint.path, keys.path / "runtime.secret", keys.path / "runtime.public", keys.path / "server.public", {}, {}});
    runtime::EvnTelemetrySlot telemetry;
    const auto deadline = std::chrono::steady_clock::now() + 1500ms;
    do {
        apply.tick(telemetry);
        if (apply.report().restart_required) { break; }
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    EXPECT_TRUE(apply.report().restart_required);
    EXPECT_EQ(apply.report().applied, 0);
    EXPECT_EQ(apply.report().active_revision, 0);
    apply.stop(telemetry);
    }
}
#endif
}  // namespace
