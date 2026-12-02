#include <sbk_edge/manager/config_catalog_ipc.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "owner_fixture.hpp"
#include <gtest/gtest.h>
#include <future>
#include <sys/stat.h>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;
std::int64_t ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
ipc::Uuid uuid(unsigned char n) { ipc::Uuid out{}; out.back() = n; return out; }
bool is_error(const std::optional<mc::Payload>& reply, ipc::ErrorCode code) {
    const auto* error = reply ? std::get_if<mc::Error>(&*reply) : nullptr; return error && error->code == code;
}
class ConfigCatalogBridge : public ::testing::Test {
protected:
    Gate gate;
    file_test::TempRoot polling_root, definitions;
    std::shared_ptr<Harness> h = std::make_shared<Harness>();
    std::shared_ptr<ConfigOwner> active;
    std::shared_ptr<PollingConfigOwner> polling;
    std::shared_ptr<mc::Handler> adapter;
    std::atomic<bool> allowed{true};
    std::atomic<unsigned> owner_checks{};
    std::function<void()> policy_hook;
    void SetUp() override {
        h->ready(); active = std::shared_ptr<ConfigOwner>(h, h->owner.get());
        const auto source = std::filesystem::path(SBK_EDGE_SOURCE_ROOT);
        file_test::put(definitions.path / "catalog.json", Json{{"schema_version", 1}, {"profiles", Json::array({
            {{"id", "schneider.pm5300"}, {"revision", 1}, {"path", (source / "configs/device-profiles/schneider-pm5300-v1.json").string()}}})}}.dump());
        const Json logical{{"schema_version", 1}, {"poll_interval_ms", 200}, {"max_age_ms", 1000}, {"max_skew_ms", 500},
            {"tcp_endpoints", Json::array()}, {"devices", Json::array({{{"id", 101}, {"role", "pcc"},
            {"profile", {{"id", "schneider.pm5300"}, {"revision", 1}}}, {"transport", "rtu"}, {"endpoint", "rs485_1"},
            {"unit", 1}, {"power_point", "ac.active_power.total"}, {"inverted", false}}})}};
        polling = std::make_shared<PollingConfigOwner>(std::make_unique<storage::FileConfigStore>(file_test::files(polling_root.path)),
            h->hardware, std::make_shared<const config::PollingProfileCatalog>(definitions.path / "catalog.json"), logical.dump());
        adapter = make_config_catalog_ipc_adapter({[this] { return active; }, [this] { return polling; },
            [this](std::string_view principal, mc::CatalogOwner) -> std::optional<AuthContext> {
                if (policy_hook) { policy_hook(); }
                return allowed.load() && principal == "updater" ? std::optional(admin()) : std::nullopt;
            }, h->hardware});
    }
    void TearDown() override { gate.release(); adapter->closed(); adapter.reset(); active.reset(); polling.reset(); h->stop(); }
    mc::RequestContext context(unsigned char n = 1, std::chrono::nanoseconds ttl = 2s) {
        const auto now = ns(); return {"updater", uuid(1), uuid(n), now, now + ttl.count(), false, false};
    }
    std::optional<mc::Payload> await(mc::RequestContext ctx, const mc::Payload& query) {
        do {
            ctx.now_ns = ns(); auto result = adapter->handle(ctx, query); if (result) { return result; }
            std::this_thread::sleep_for(1ms);
        } while (ns() < ctx.deadline_ns);
        return {};
    }
    Submission stall() {
        h->faults->observe = [this](auto method, auto, bool after) { if (method == "write" && !after) { gate.block(); } };
        auto save = h->save_async("blocked writer", h->version(), 701); gate.wait(); return save;
    }
    void complete_blocked_capture(const mc::RequestContext& ctx, const mc::Payload& query) {
        h->authority->observe = [this](const AuthorizationScope& scope) {
            if (scope.action == OwnerAction::inspect_storage && ++owner_checks == 2) { gate.block(); }
        };
        EXPECT_FALSE(adapter->handle(ctx, query)); gate.wait(); gate.release();
        // The same serial worker executes this barrier after the capture; no
        // scheduling sleep or assumption about how quickly the worker finishes.
        (void)h->call(h->request(OwnerAction::query_operation, 704));
        h->authority->observe = {};
    }
};
TEST_F(ConfigCatalogBridge, ActualPrimaryAndPollingInventoryRemainFeatureSelectedWorkerSamples) {
    for (const auto owner : {mc::CatalogOwner::primary, mc::CatalogOwner::polling}) {
        const auto captured = await(context(owner == mc::CatalogOwner::primary ? 31 : 32), mc::GetConfigCatalog{owner, {}, true});
        ASSERT_TRUE(captured); const auto* value = std::get_if<mc::ConfigCatalog>(&*captured); ASSERT_TRUE(value); ASSERT_TRUE(value->inventory);
        EXPECT_GE(value->sampled_ns, value->inventory->began_ns); EXPECT_LT(value->sampled_ns, value->inventory->valid_until_ns);
        EXPECT_EQ(value->inventory->generation_count, 1U); EXPECT_GE(value->inventory->formats.size(), 7U);
    }
    const auto old = await(context(33), mc::GetConfigCatalog{mc::CatalogOwner::primary, {}});
    ASSERT_TRUE(old); ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(*old)); EXPECT_FALSE(std::get<mc::ConfigCatalog>(*old).inventory);
}
TEST_F(ConfigCatalogBridge, RealOwnersReturnMetadataAndFreshWorkerProgress) {
    auto ctx = context(); const auto first = await(ctx, mc::GetConfigCatalog{mc::CatalogOwner::primary, {}});
    ASSERT_TRUE(first); const auto* primary = std::get_if<mc::ConfigCatalog>(&*first); ASSERT_TRUE(primary);
    EXPECT_EQ(primary->documents.size(), 2U); EXPECT_GE(primary->sampled_ns, ctx.now_ns);
    EXPECT_EQ(primary->current.revision, h->version().revision);
    const auto second = await(context(2), mc::GetConfigCatalog{mc::CatalogOwner::primary, primary->current});
    ASSERT_TRUE(second); const auto* next = std::get_if<mc::ConfigCatalog>(&*second); ASSERT_TRUE(next);
    EXPECT_EQ(next->producer, primary->producer); EXPECT_GT(next->sequence, primary->sequence); EXPECT_GE(next->sampled_ns, primary->sampled_ns);
    const auto result = await(context(3), mc::GetConfigCatalog{mc::CatalogOwner::polling, {}});
    ASSERT_TRUE(result); const auto* polled = std::get_if<mc::ConfigCatalog>(&*result); ASSERT_TRUE(polled);
    ASSERT_EQ(polled->documents.size(), 1U); EXPECT_EQ(polled->documents[0].name, "devices.json");
    EXPECT_EQ(polled->hardware, primary->hardware); EXPECT_NE(polled->producer, primary->producer);
    auto stale = primary->current; ++stale.revision;
    EXPECT_TRUE(is_error(await(context(4), mc::GetConfigCatalog{mc::CatalogOwner::primary, stale}), ipc::ErrorCode::view_changed));
    stale = polled->current; ++stale.revision;
    EXPECT_TRUE(is_error(await(context(5), mc::GetConfigCatalog{mc::CatalogOwner::polling, stale}), ipc::ErrorCode::view_changed));
}
TEST_F(ConfigCatalogBridge, StalledWorkerPendingKeyCapAndDeadlineCannotBeRenewed) {
    auto save = stall(); auto ctx = context(1, 60ms); const mc::Payload query = mc::GetConfigCatalog{mc::CatalogOwner::primary, {}};
    EXPECT_FALSE(adapter->handle(ctx, query));
    auto changed = ctx; ++changed.deadline_ns;
    EXPECT_TRUE(is_error(adapter->handle(changed, query), ipc::ErrorCode::bad_request));
    EXPECT_TRUE(is_error(adapter->handle(ctx, mc::GetConfigCatalog{mc::CatalogOwner::polling, {}}), ipc::ErrorCode::bad_request));
    for (unsigned char n = 2; n <= 4; ++n) { EXPECT_FALSE(adapter->handle(context(n), query)); }
    EXPECT_TRUE(is_error(adapter->handle(context(5), query), ipc::ErrorCode::busy));
    std::this_thread::sleep_for(80ms); adapter->tick(ns()); ctx.now_ns = ns();
    EXPECT_TRUE(is_error(adapter->handle(ctx, query), ipc::ErrorCode::deadline_expired));
    EXPECT_FALSE(adapter->handle(context(6), query));
    adapter->closed(); gate.release(); EXPECT_EQ(h->wait(std::move(save)).outcome, OwnerOutcome::saved);
    EXPECT_TRUE(await(context(7), query));
}
TEST_F(ConfigCatalogBridge, RevocationAndProviderReplacementDropPendingResults) {
    auto save = stall(); auto ctx = context(); const mc::Payload query = mc::GetConfigCatalog{mc::CatalogOwner::primary, {}};
    EXPECT_FALSE(adapter->handle(ctx, query)); allowed.store(false);
    EXPECT_TRUE(is_error(adapter->handle(ctx, query), ipc::ErrorCode::forbidden)); allowed.store(true);
    ctx = context(2); EXPECT_FALSE(adapter->handle(ctx, query));
    active.reset(); EXPECT_TRUE(is_error(adapter->handle(ctx, query), ipc::ErrorCode::view_changed));
    gate.release(); EXPECT_EQ(h->wait(std::move(save)).outcome, OwnerOutcome::saved);
    EXPECT_TRUE(is_error(adapter->handle(context(3), query), ipc::ErrorCode::view_unavailable));
}
TEST_F(ConfigCatalogBridge, FinalPolicyCannotChangeProviderAfterResultProjection) {
    const mc::Payload query = mc::GetConfigCatalog{mc::CatalogOwner::primary, {}};
    auto ctx = context(); unsigned calls{};
    complete_blocked_capture(ctx, query);
    policy_hook = [&] { if (++calls == 2) { active.reset(); } };
    auto result = await(ctx, query);
    EXPECT_TRUE(is_error(result, ipc::ErrorCode::view_changed));
    policy_hook = {};
}
TEST_F(ConfigCatalogBridge, FinalPolicyCannotHideExpiredOriginalDeadline) {
    const mc::Payload query = mc::GetConfigCatalog{mc::CatalogOwner::primary, {}};
    const auto ctx = context(1, 250ms); complete_blocked_capture(ctx, query); unsigned calls{};
    policy_hook = [&] { if (++calls == 2) { std::this_thread::sleep_for(300ms); } };
    EXPECT_TRUE(is_error(await(ctx, query), ipc::ErrorCode::deadline_expired)); policy_hook = {};
}
TEST_F(ConfigCatalogBridge, StoppedProducerCannotReturnAlreadyCompletedMetadata) {
    const mc::Payload query = mc::GetConfigCatalog{mc::CatalogOwner::primary, {}};
    const auto ctx = context(); complete_blocked_capture(ctx, query);
    h->owner->request_stop(); ASSERT_TRUE(h->owner->wait_stopped(Clock::now() + 2s));
    EXPECT_TRUE(is_error(await(ctx, query), ipc::ErrorCode::view_unavailable));
}
TEST_F(ConfigCatalogBridge, DecoratorPreservesExistingOwnerReadAuthorization) {
    auto original = make_config_ipc_adapter({[this] { return active; }, h->hardware,
        [](std::string_view principal, OwnerAction action) -> std::optional<AuthContext> {
            return principal == "observer" && action == OwnerAction::read_view ? std::optional(admin()) : std::nullopt;
        }});
    adapter = make_config_catalog_ipc_adapter({[this] { return active; }, [this] { return polling; },
        [](std::string_view, mc::CatalogOwner) -> std::optional<AuthContext> { return {}; }, h->hardware, original});
    auto ctx = context(); ctx.principal = "observer";
    const auto reply = adapter->handle(ctx, mc::GetOwnerStatus{});
    ASSERT_TRUE(reply); const auto* status = std::get_if<mc::OwnerStatus>(&*reply); ASSERT_TRUE(status); ASSERT_TRUE(status->current);
    EXPECT_EQ(status->current->revision, h->version().revision);
    EXPECT_TRUE(is_error(adapter->handle(ctx, mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}), ipc::ErrorCode::forbidden));
}
TEST_F(ConfigCatalogBridge, WrongHardwareScopeIsNotAcceptedAsActualCatalog) {
    const auto other = config::HardwareConfigLoader{}.load_profile_file(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-2rs485-2eth.hardware.json");
    ASSERT_TRUE(other.profile); ASSERT_NE(other.profile->sha256(), h->hardware->sha256());
    adapter = make_config_catalog_ipc_adapter({[this] { return active; }, [this] { return polling; },
        [](std::string_view, mc::CatalogOwner) { return std::optional(admin()); }, other.profile});
    EXPECT_TRUE(is_error(await(context(), mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}), ipc::ErrorCode::view_unavailable));
    EXPECT_TRUE(is_error(await(context(2), mc::GetConfigCatalog{mc::CatalogOwner::polling, {}}), ipc::ErrorCode::view_unavailable));
}
TEST_F(ConfigCatalogBridge, PollingResetFenceAndClosedPendingDoNotUseCachedView) {
    ResetStepRequest reset; reset.operation = id(702); reset.store_id = h->version().store_id;
    reset.old_epoch = h->version().config_epoch; reset.new_epoch = file_test::identifier(703);
    reset.participant = "polling_store"; reset.session = polling->session_epoch(); reset.step = ResetStep::quiesce;
    reset.manager_instance = id(705); reset.attempt = id(706);
    std::optional<ResetStepReceipt> receipt; const auto deadline = Clock::now() + 3s;
    do { receipt = polling->step(reset); if (receipt) { break; } std::this_thread::sleep_for(1ms); } while (Clock::now() < deadline);
    ASSERT_TRUE(receipt); ASSERT_EQ(receipt->outcome, ResetStepOutcome::done);
    EXPECT_TRUE(is_error(await(context(), mc::GetConfigCatalog{mc::CatalogOwner::polling, {}}), ipc::ErrorCode::view_unavailable));
    auto save = stall(); const auto ctx = context(2);
    EXPECT_FALSE(adapter->handle(ctx, mc::GetConfigCatalog{mc::CatalogOwner::primary, {}}));
    const auto before = Clock::now(); adapter->closed(); EXPECT_LT(Clock::now() - before, 100ms);
    gate.release(); EXPECT_EQ(h->wait(std::move(save)).outcome, OwnerOutcome::saved);
}
TEST_F(ConfigCatalogBridge, ActualTransportReturnsPrimaryAndPollingWithoutAdditionalAuthority) {
    file_test::TempRoot endpoint, keys;
    const auto old_mask = ::umask(0177); struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{old_mask};
    for (auto name : {"server", "updater"}) { ipc::create_lab_keypair(keys.path, name); }
    mc::ServerOptions settings{endpoint.path, keys.path / "server.secret",
        {{keys.path / "updater.public", "updater", static_cast<unsigned>(mc::Role::catalog_reader)}}, adapter, {}, "test"};
    settings.enable_config_catalog = true; settings.resource_profile = ipc::ResourceProfile::low_memory_256_mib;
    mc::Server server(settings); server.start();
    mc::ClientOptions options{endpoint.path, keys.path / "updater.secret", keys.path / "updater.public", keys.path / "server.public", {}, {std::string(mc::config_catalog_read_v1)}};
    options.offer_config_catalog = true; mc::Client client(options);
    for (auto source : {mc::CatalogOwner::primary, mc::CatalogOwner::polling}) {
        const auto reply = client.call(mc::GetConfigCatalog{source, {}}, Clock::now() + 2s);
        ASSERT_TRUE(reply.value); const auto* catalog = std::get_if<mc::ConfigCatalog>(&reply.value->payload); ASSERT_TRUE(catalog); EXPECT_EQ(catalog->owner, source);
    }
    const auto denied = client.call(mc::GetOwnerStatus{}, Clock::now() + 2s); ASSERT_TRUE(denied.value);
    ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.value->payload)); EXPECT_EQ(std::get<mc::Error>(denied.value->payload).code, ipc::ErrorCode::forbidden);
}
}
