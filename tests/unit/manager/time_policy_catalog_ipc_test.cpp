#include <sbk_edge/manager/config_catalog_ipc.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "manager/owner_fixture.hpp"
#include <gtest/gtest.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;
namespace td = manager::development;
using Error = ipc::ErrorCode;
std::int64_t ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
ipc::Uuid uuid(unsigned char n) { ipc::Uuid out{}; out.back() = n; return out; }
ipc::Uuid unhex(std::string_view text) {
    ipc::Uuid value{};
    for (std::size_t i = 0; i < value.size(); ++i) { value[i] = static_cast<std::uint8_t>(std::stoul(std::string(text.substr(i * 2, 2)), nullptr, 16)); }
    return value;
}
mc::Version wire_version(const storage::ConfigVersion& value) {
    return {unhex(value.store_id), value.binding_id, unhex(value.config_epoch), value.revision, unhex(value.generation_id)};
}
std::string policy(int stable = 500) { return Json{{"schema_version", 1}, {"backend", "fixture"}, {"policy", {{"stable_ms", stable}}}}.dump(); }
bool is_error(const std::optional<mc::Payload>& result, Error code) {
    const auto* error = result ? std::get_if<mc::Error>(&*result) : nullptr; return error && error->code == code;
}
class SourceGate {
public:
    void hold() { std::lock_guard lock(mutex_); held_ = true; entered_ = false; }
    void arrive() { std::unique_lock lock(mutex_); entered_ = true; cv_.notify_all(); cv_.wait(lock, [&] { return !held_; }); }
    bool entered() { std::unique_lock lock(mutex_); return cv_.wait_for(lock, 5s, [&] { return entered_; }); }
    void release() { std::lock_guard lock(mutex_); held_ = false; cv_.notify_all(); }
private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool held_{}, entered_{};
};
struct AdmissionState {
    const std::thread::id controller = std::this_thread::get_id();
    std::atomic_bool allowed{true};
    std::atomic_uint worker_checks{};
};
class ReadLease final : public AdmissionLease {
public:
    explicit ReadLease(std::shared_ptr<AdmissionState> state) : state_(std::move(state)) {}
    bool valid() const noexcept override {
        if (std::this_thread::get_id() != state_->controller) { ++state_->worker_checks; }
        return live.load() && state_->allowed.load();
    }
    std::atomic_bool live{true};
private:
    std::shared_ptr<AdmissionState> state_;
};
class TimePolicyCatalogBridge : public testing::Test {
protected:
    file_test::TempRoot time_root, other_root, definitions;
    std::shared_ptr<Harness> h = std::make_shared<Harness>();
    SourceGate samples, primary_io;
    std::atomic_bool block_primary{}, invalid_clock{}, fail_source{};
    std::shared_ptr<AdmissionState> admission = std::make_shared<AdmissionState>();
    std::weak_ptr<ReadLease> first_lease;
    std::shared_ptr<ConfigOwner> primary;
    std::shared_ptr<td::TimeOwner> time_owner, published, spare;
    std::shared_ptr<mc::Handler> adapter;
    std::shared_ptr<const AdmissionLease> provision = std::make_shared<Permit>();
    bool allowed{true}, time_allowed{true};
    std::atomic_bool wrong_thread{};
    AuthContext identity = admin();
    std::function<void()> generic_hook, dedicated_hook;
    void SetUp() override {
        h->faults->observe = [this](auto method, auto, bool after) {
            if (!after && method == "write" && block_primary.load()) { primary_io.arrive(); }
        };
        h->ready(); primary = std::shared_ptr<ConfigOwner>(h, h->owner.get());
        time_owner = make_time(time_root.path); published = time_owner; configure();
    }
    void TearDown() override {
        samples.release(); primary_io.release();
        if (adapter) { adapter->closed(); adapter.reset(); }
        published.reset(); spare.reset(); time_owner.reset(); primary.reset(); h->stop();
    }
    td::ManagedTimeOptions options(const std::filesystem::path& root, bool enroll = true) {
        td::ManagedTimeOptions value;
        value.hardware = h->hardware; value.repository = std::make_unique<TimePolicyStore>(file_test::files(root), h->hardware);
        value.expected_store_id = file_test::identifier(1); value.expected_config_epoch = file_test::identifier(2); value.startup_admission = provision;
        if (enroll) {
            value.bootstrap = td::TimePolicyBootstrap{policy(), {value.expected_store_id, value.expected_config_epoch,
                file_test::identifier(3), {file_test::identifier(4), storage::ChangeSource::provisioner, file_test::identifier(5)}}};
        }
        value.observation_factory = [this](const auto&) { return [this] {
            samples.arrive(); if (fail_source.load()) { throw std::runtime_error("time source failed"); }
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
            return time::Observation{now, now, 1788393600000LL + now, !invalid_clock.load(), false, false, {}, {}};
        }; };
        return value;
    }
    std::shared_ptr<td::TimeOwner> make_time(const std::filesystem::path& root, bool enroll = true) {
        auto owner = std::make_shared<td::TimeOwner>(options(root, enroll)); owner->start();
        const auto until = Clock::now() + 5s;
        while (owner->policy_status()->phase == td::TimePolicyPhase::starting && Clock::now() < until) { std::this_thread::sleep_for(1ms); }
        if (owner->policy_status()->phase == td::TimePolicyPhase::starting) { throw std::runtime_error("time bootstrap"); }
        return owner;
    }
    ConfigCatalogIpcOptions settings() {
        return {[this] { return primary; }, [] { return std::shared_ptr<PollingConfigOwner>{}; },
            [this](std::string_view principal, mc::CatalogOwner) -> std::optional<AuthContext> {
                if (std::this_thread::get_id() != admission->controller) { wrong_thread.store(true); }
                if (generic_hook) { generic_hook(); }
                return allowed && principal == "updater" ? std::optional(identity) : std::nullopt;
            }, h->hardware, {}, [this] { return published; },
            [this](std::string_view principal) -> std::shared_ptr<const AdmissionLease> {
                if (std::this_thread::get_id() != admission->controller) { wrong_thread.store(true); }
                if (dedicated_hook) { dedicated_hook(); }
                if (!time_allowed || principal != "updater") { return {}; }
                auto lease = std::make_shared<ReadLease>(admission);
                if (first_lease.expired()) { first_lease = lease; }
                return lease;
            }};
    }
    void configure() { adapter = make_config_catalog_ipc_adapter(settings()); }
    mc::RequestContext context(unsigned char request = 1, std::chrono::nanoseconds ttl = 1s) {
        const auto now = ns(); return {"updater", uuid(1), uuid(request), now, now + ttl.count(), false, false};
    }
    mc::GetConfigCatalog query(std::optional<mc::Version> expected = {}) { return {mc::CatalogOwner::time_policy, std::move(expected)}; }
    std::optional<mc::Payload> await(mc::RequestContext ctx, mc::Payload value) {
        do {
            ctx.now_ns = ns(); auto result = adapter->handle(ctx, value); if (result) { return result; }
            std::this_thread::sleep_for(1ms);
        } while (ns() < ctx.deadline_ns);
        ctx.now_ns = ns(); return adapter->handle(ctx, value);
    }
    mc::ConfigCatalog capture(unsigned char request = 1) {
        auto result = await(context(request), query());
        if (!result || !std::holds_alternative<mc::ConfigCatalog>(*result)) { throw std::runtime_error("time catalog unavailable"); }
        return std::get<mc::ConfigCatalog>(std::move(*result));
    }
    td::TimePolicyReply completed(td::TimeSubmission operation) {
        if (operation.outcome != td::TimePolicyOutcome::accepted || operation.completion.wait_for(5s) != std::future_status::ready) { throw std::runtime_error("time barrier"); }
        return operation.completion.get();
    }
    td::TimeRequestContext local() { return {Clock::now() + 3s, {}, provision}; }
    void block_time() { samples.hold(); ASSERT_TRUE(samples.entered()); }
    void barrier() { EXPECT_EQ(completed(time_owner->reconcile(local())).outcome, td::TimePolicyOutcome::loaded); }
    mc::RequestContext complete_capture(unsigned char request = 1, std::chrono::nanoseconds ttl = 1s) {
        block_time(); const auto ctx = context(request, ttl);
        EXPECT_FALSE(adapter->handle(ctx, query())); samples.release();
        // A second serial inspect is a barrier without disk I/O. The adapter
        // still retains the original sample/time and original request deadline.
        EXPECT_EQ(completed(time_owner->inspect_storage(local())).outcome, td::TimePolicyOutcome::loaded);
        return ctx;
    }
    void restart_time() {
        published.reset(); time_owner.reset(); time_owner = make_time(time_root.path, false); published = time_owner;
    }
};
TEST_F(TimePolicyCatalogBridge, ActualWorkerReturnsAppliedMetadataWithOriginalProgressEvenWhenUtcInvalid) {
    const auto ctx = context(); const auto value = capture();
    EXPECT_EQ(value.owner, mc::CatalogOwner::time_policy); EXPECT_EQ(value.current, wire_version(*time_owner->policy_status()->applied_version));
    EXPECT_EQ(value.producer, unhex(id_text(time_owner->policy_status()->instance))); EXPECT_GE(value.sampled_ns, ctx.now_ns);
    ASSERT_EQ(value.documents.size(), 1U); EXPECT_EQ(value.documents[0], (mc::CatalogDocumentSchema{"time.json", "sbk.config.time", "1"}));
    EXPECT_EQ(value.generation_metadata_format, 2U); EXPECT_GE(value.store_metadata_format, 2U);
    invalid_clock.store(true); const auto until = Clock::now() + 3s;
    while ((!time_owner->view() || time_owner->view()->state != time::State::unavailable) && Clock::now() < until) { std::this_thread::sleep_for(1ms); }
    ASSERT_TRUE(time_owner->view()); ASSERT_EQ(time_owner->view()->state, time::State::unavailable); EXPECT_FALSE(time_owner->view()->valid);
    const auto next = capture(2);
    EXPECT_GT(next.sequence, value.sequence); EXPECT_GE(next.sampled_ns, value.sampled_ns); EXPECT_EQ(next.current, value.current);
    EXPECT_EQ(next.producer, value.producer); EXPECT_FALSE(wrong_thread); EXPECT_GT(admission->worker_checks.load(), 0U);
}
TEST_F(TimePolicyCatalogBridge, OptionalProviderPairAndLegacyPrimaryBehaviorRemainExplicit) {
    auto value = settings(); value.authorize_time = {}; EXPECT_THROW((void)make_config_catalog_ipc_adapter(value), std::invalid_argument);
    value = settings(); value.time = {}; EXPECT_THROW((void)make_config_catalog_ipc_adapter(value), std::invalid_argument);
    value.authorize_time = {}; adapter = make_config_catalog_ipc_adapter(value);
    EXPECT_TRUE(is_error(await(context(), query()), Error::unsupported_operation));
    const auto primary_reply = await(context(2), mc::GetConfigCatalog{mc::CatalogOwner::primary, {}});
    ASSERT_TRUE(primary_reply); EXPECT_TRUE(std::holds_alternative<mc::ConfigCatalog>(*primary_reply));
}
TEST_F(TimePolicyCatalogBridge, FullExpectedVersionIsCheckedWithoutSynthesizingNewRevision) {
    auto current = capture().current; auto wrong = current; ++wrong.revision;
    EXPECT_TRUE(is_error(await(context(2), query(wrong)), Error::view_changed));
    const auto right = await(context(3), query(current)); ASSERT_TRUE(right); EXPECT_TRUE(std::holds_alternative<mc::ConfigCatalog>(*right));
    wrong.binding = "site"; EXPECT_TRUE(is_error(adapter->handle(context(4), query(wrong)), Error::bad_request));
}
TEST_F(TimePolicyCatalogBridge, AdmissionIsOwnedAcrossQueueAndClosedCancellationDoesNotMakeProgress) {
    block_time(); auto ctx = context(); EXPECT_FALSE(adapter->handle(ctx, query())); EXPECT_FALSE(first_lease.expired());
    adapter->closed(); EXPECT_FALSE(first_lease.expired()); samples.release(); barrier();
    const auto until = Clock::now() + 2s;
    while (!first_lease.expired() && Clock::now() < until) { std::this_thread::sleep_for(1ms); }
    EXPECT_TRUE(first_lease.expired());
    const auto fresh = capture(2); EXPECT_EQ(fresh.sequence, 1U); EXPECT_FALSE(wrong_thread);
}
TEST_F(TimePolicyCatalogBridge, RevokedPendingAdmissionCannotReturnCachedMetadata) {
    block_time(); const auto ctx = context(); EXPECT_FALSE(adapter->handle(ctx, query()));
    admission->allowed.store(false); EXPECT_TRUE(is_error(adapter->handle(ctx, query()), Error::forbidden));
    samples.release(); barrier(); admission->allowed.store(true); EXPECT_EQ(capture(2).sequence, 1U);
}
TEST_F(TimePolicyCatalogBridge, DedicatedFinalResolverCanRevokeAnAlreadyCompletedCapture) {
    const auto ctx = complete_capture(); unsigned calls{};
    dedicated_hook = [&] { if (++calls == 2) { time_allowed = false; } };
    EXPECT_TRUE(is_error(await(ctx, query()), Error::forbidden)); dedicated_hook = {};
}
TEST_F(TimePolicyCatalogBridge, NewGrantCannotReviveARevokedOriginalLease) {
    const auto ctx = complete_capture(); const auto original = first_lease.lock(); ASSERT_TRUE(original); unsigned calls{};
    dedicated_hook = [&] { if (++calls == 2) { original->live.store(false); } };
    EXPECT_TRUE(is_error(await(ctx, query()), Error::forbidden)); dedicated_hook = {};
}
TEST_F(TimePolicyCatalogBridge, FinalSessionChangeCannotPublishCompletedMetadata) {
    const auto ctx = complete_capture(); unsigned calls{};
    generic_hook = [&] { if (++calls == 2) { identity = factory(); } };
    EXPECT_TRUE(is_error(await(ctx, query()), Error::forbidden)); generic_hook = {};
}
TEST_F(TimePolicyCatalogBridge, ProviderReplacementCancelsPendingAndFinalReplacementRejectsProjection) {
    block_time(); spare = make_time(other_root.path); const auto pending = context();
    EXPECT_FALSE(adapter->handle(pending, query())); published = spare;
    EXPECT_TRUE(is_error(adapter->handle(pending, query()), Error::view_changed)); samples.release(); barrier();
    published = time_owner; spare->stop(); spare.reset();
    const auto ctx = complete_capture(2); spare = make_time(other_root.path); unsigned calls{};
    generic_hook = [&] { if (++calls == 2) { published = spare; } };
    EXPECT_TRUE(is_error(await(ctx, query()), Error::view_changed)); generic_hook = {};
}
TEST_F(TimePolicyCatalogBridge, StoppedSourceCannotPublishAlreadyCompletedMetadata) {
    const auto ctx = complete_capture(); time_owner->stop();
    EXPECT_TRUE(is_error(await(ctx, query()), Error::view_unavailable));
}
TEST_F(TimePolicyCatalogBridge, SavePendingAndReconcileStayUnavailableUntilRestartAppliesNewVersion) {
    const auto first = capture(); const auto expected = *time_owner->policy_status()->persisted_version;
    const auto saved = completed(time_owner->save(policy(600), expected, file_test::identifier(20),
        {file_test::identifier(21), storage::ChangeSource::local_cli, file_test::identifier(22)}, local()));
    ASSERT_EQ(saved.outcome, td::TimePolicyOutcome::saved);
    ASSERT_TRUE(saved.operation_version);
    EXPECT_TRUE(is_error(await(context(2), query()), Error::view_unavailable)); barrier();
    EXPECT_TRUE(is_error(await(context(3), query()), Error::view_unavailable));
    restart_time(); const auto applied = capture(4); EXPECT_EQ(applied.current.revision, 2U);
    EXPECT_NE(applied.producer, first.producer); EXPECT_NE(applied.content, first.content);
    EXPECT_EQ(applied.current, wire_version(*saved.operation_version));
}
TEST_F(TimePolicyCatalogBridge, EmptyAndRawOwnersNeverClaimVerifiedManagedMetadata) {
    published.reset(); EXPECT_TRUE(is_error(await(context(), query()), Error::view_unavailable));
    published = make_time(other_root.path, false);
    EXPECT_TRUE(is_error(await(context(2), query()), Error::view_unavailable));
    const auto path = definitions.path / "time.json"; file_test::put(path, policy());
    published = std::make_shared<td::TimeOwner>(path, *h->hardware); published->start();
    EXPECT_TRUE(is_error(await(context(3), query()), Error::view_unavailable));
}
TEST_F(TimePolicyCatalogBridge, HardwareMismatchCannotBeReportedAsActualCatalog) {
    const auto profile = config::HardwareConfigLoader{}.load_profile_file(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-2rs485-2eth.hardware.json");
    ASSERT_TRUE(profile.valid()); ASSERT_NE(profile.profile->sha256(), h->hardware->sha256());
    auto value = settings(); value.hardware = profile.profile; adapter = make_config_catalog_ipc_adapter(std::move(value));
    EXPECT_TRUE(is_error(await(context(), query()), Error::view_unavailable));
}
TEST_F(TimePolicyCatalogBridge, WorkerStallAndExpiredOriginalDeadlineCannotRefreshAStoredView) {
    const auto before = capture(); block_time(); auto ctx = context(2, 40ms); EXPECT_FALSE(adapter->handle(ctx, query()));
    auto changed = ctx; ++changed.deadline_ns;
    EXPECT_TRUE(is_error(adapter->handle(changed, query()), Error::bad_request));
    std::this_thread::sleep_for(60ms); adapter->tick(ns()); ctx.now_ns = ns();
    EXPECT_TRUE(is_error(adapter->handle(ctx, query()), Error::deadline_expired));
    samples.release(); barrier(); const auto next = capture(3); EXPECT_EQ(next.sequence, before.sequence + 1); EXPECT_GT(next.sampled_ns, before.sampled_ns);
}
TEST_F(TimePolicyCatalogBridge, PendingBudgetIsSharedAndErasingOneSlotDoesNotCancelMovedSurvivors) {
    block_time(); primary_io.hold(); block_primary.store(true);
    auto saving = h->save_async("pending catalog writer", h->version(), 710); ASSERT_TRUE(primary_io.entered());
    const auto old = context(1, 30ms), primary_a = context(2), time_b = context(3), primary_b = context(4);
    const mc::Payload primary_query = mc::GetConfigCatalog{mc::CatalogOwner::primary, {}};
    EXPECT_FALSE(adapter->handle(old, query())); EXPECT_FALSE(adapter->handle(primary_a, primary_query));
    EXPECT_FALSE(adapter->handle(time_b, query())); EXPECT_FALSE(adapter->handle(primary_b, primary_query));
    EXPECT_TRUE(is_error(adapter->handle(context(5), query()), Error::busy));
    std::this_thread::sleep_for(50ms); adapter->tick(ns());
    samples.release(); primary_io.release(); block_primary.store(false);
    EXPECT_EQ(h->wait(std::move(saving)).outcome, OwnerOutcome::saved);
    const auto kept = await(time_b, query()); ASSERT_TRUE(kept); ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(*kept));
    EXPECT_EQ(std::get<mc::ConfigCatalog>(*kept).sequence, 1U);
    EXPECT_TRUE(await(primary_a, primary_query)); EXPECT_TRUE(await(primary_b, primary_query));
}
TEST_F(TimePolicyCatalogBridge, RetainedPoolCreditsAreBoundedAndBridgeRepliesDoNotRetainThem) {
    std::array<std::shared_ptr<const ConfigCatalogSample>, 8> retained;
    for (auto& value : retained) { value = completed(time_owner->inspect_storage(local())).catalog; ASSERT_TRUE(value); }
    EXPECT_TRUE(is_error(await(context(), query()), Error::busy)); retained.back().reset();
    for (unsigned char n = 2; n < 14; ++n) { EXPECT_EQ(capture(n).current.revision, 1U); }
}
TEST_F(TimePolicyCatalogBridge, LateFinalPolicyCannotRenewOriginalDeadline) {
    const auto ctx = complete_capture(1, 250ms); unsigned calls{};
    generic_hook = [&] { if (++calls == 2) { std::this_thread::sleep_until(Clock::time_point{std::chrono::nanoseconds(ctx.deadline_ns)} + 1ms); } };
    EXPECT_TRUE(is_error(await(ctx, query()), Error::deadline_expired)); EXPECT_EQ(calls, 2U); generic_hook = {};
}
TEST_F(TimePolicyCatalogBridge, SourceFailureAndUnauthorizedReadersCannotReturnPolicyMetadata) {
    allowed = false; EXPECT_TRUE(is_error(adapter->handle(context(), query()), Error::forbidden)); allowed = true;
    time_allowed = false; EXPECT_TRUE(is_error(adapter->handle(context(2), query()), Error::forbidden)); time_allowed = true;
    block_time(); const auto ctx = context(3); EXPECT_FALSE(adapter->handle(ctx, query())); fail_source.store(true); samples.release();
    const auto until = Clock::now() + 3s;
    while (time_owner->policy_status()->phase != td::TimePolicyPhase::failed && Clock::now() < until) { std::this_thread::sleep_for(1ms); }
    EXPECT_TRUE(is_error(await(ctx, query()), Error::view_unavailable));
}
TEST_F(TimePolicyCatalogBridge, ActualTransportReadsWorkerAndKeepsUtcReaderOutOfStorageScope) {
    auto value = settings();
    value.authorize = [](std::string_view principal, mc::CatalogOwner) { return principal == "updater" ? std::optional(admin()) : std::nullopt; };
    value.authorize_time = [this](std::string_view principal) { return principal == "updater" ? provision : std::shared_ptr<const AdmissionLease>{}; };
    adapter = make_config_catalog_ipc_adapter(std::move(value));
    file_test::TempRoot endpoint, keys;
    for (auto name : {"server", "updater", "clock"}) { ipc::create_lab_keypair(keys.path, name); }
    mc::ServerOptions server_options{endpoint.path, keys.path / "server.secret",
        {{keys.path / "updater.public", "updater", static_cast<unsigned>(mc::Role::catalog_reader)},
         {keys.path / "clock.public", "clock", static_cast<unsigned>(mc::Role::time_reader)}}, adapter, {}, "time-policy-test"};
    server_options.enable_config_catalog = true; server_options.enable_time_policy_catalog = true; server_options.enable_time = true;
    mc::Server server(server_options);
    { struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{::umask(0177)}; server.start(); }
    const auto client_options = [&](std::string name) {
        mc::ClientOptions options{endpoint.path, keys.path / (name + ".secret"), keys.path / (name + ".public"), keys.path / "server.public", {}, {}};
        options.offer_config_catalog = true; options.offer_time_policy_catalog = true;
        options.required_features = {std::string(mc::config_catalog_read_v1), std::string(mc::time_policy_catalog_v1)}; return options;
    };
    mc::Client reader(client_options("updater"));
    const auto result = reader.call(query(), Clock::now() + 2s); ASSERT_TRUE(result.value);
    const auto* actual = std::get_if<mc::ConfigCatalog>(&result.value->payload); ASSERT_TRUE(actual);
    EXPECT_EQ(actual->current, wire_version(*time_owner->policy_status()->applied_version)); EXPECT_EQ(actual->sequence, 1U);
    mc::Client clock_only(client_options("clock")); const auto denied = clock_only.call(query(), Clock::now() + 2s);
    ASSERT_TRUE(denied.value); ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.value->payload));
    EXPECT_EQ(std::get<mc::Error>(denied.value->payload).code, Error::unsupported_feature);
    const auto again = reader.call(query(), Clock::now() + 2s); ASSERT_TRUE(again.value);
    ASSERT_TRUE(std::holds_alternative<mc::ConfigCatalog>(again.value->payload));
    EXPECT_EQ(std::get<mc::ConfigCatalog>(again.value->payload).sequence, 2U);
    server.stop();
}
}  // namespace
