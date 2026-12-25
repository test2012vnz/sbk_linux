#include "wan_workflow.hpp"

#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <nlohmann/json.hpp>
#include <arpa/inet.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace sbk::edge::manager {
namespace {
namespace mc = ipc::manager_config;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using State = mc::WanOperationState;
using namespace std::chrono_literals;
constexpr auto journal_name = "wan-operations.json";
constexpr auto staging_name = "wan-operations.next";
constexpr std::size_t max_records = 16;
constexpr std::size_t journal_cap = 64U * 1024U;
constexpr auto owner_budget = 2s;
constexpr auto apply_budget = 14s;
constexpr auto rollback_budget = 20s;
constexpr auto schema2_apply_budget = 28s;
constexpr auto schema2_rollback_budget = 29s;
constexpr auto schema2_transaction_window = schema2_apply_budget + schema2_rollback_budget + 5 * owner_budget;

bool active(State state) {
    return state == State::pending || state == State::saved || state == State::applying ||
        state == State::verifying || state == State::rolling_back;
}

Json version_json(const storage::ConfigVersion& version) {
    return Json::array({version.store_id, version.binding_id, version.config_epoch, version.revision, version.generation_id});
}

storage::ConfigVersion stored_version(const Json& value) {
    if (!value.is_array() || value.size() != 5) { throw std::runtime_error("wan_journal_version"); }
    storage::ConfigVersion version{value.at(0), value.at(1), value.at(2), value.at(3), value.at(4)};
    if (!parse_owner_id(version.store_id) || !parse_owner_id(version.config_epoch) ||
        !parse_owner_id(version.generation_id) || !version.revision) { throw std::runtime_error("wan_journal_version"); }
    return version;
}

ipc::Uuid wire_id(std::string_view text) {
    constexpr std::string_view hex = "0123456789abcdef";
    if (!parse_owner_id(text)) { throw std::runtime_error("wan_identity"); }
    ipc::Uuid result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i] = static_cast<std::uint8_t>(16 * hex.find(text[2 * i]) + hex.find(text[2 * i + 1]));
    }
    return result;
}

mc::Version wire_version(const storage::ConfigVersion& version) {
    return {wire_id(version.store_id), version.binding_id, wire_id(version.config_epoch),
        version.revision, wire_id(version.generation_id)};
}

ipc::ProfileHash profile_hash(std::string_view text) {
    constexpr std::string_view hex = "0123456789abcdef";
    ipc::ProfileHash result{};
    if (text.size() != 2 * result.size()) { throw std::runtime_error("wan_profile"); }
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto high = hex.find(text[2 * i]), low = hex.find(text[2 * i + 1]);
        if (high == hex.npos || low == hex.npos) { throw std::runtime_error("wan_profile"); }
        result[i] = static_cast<std::uint8_t>(16 * high + low);
    }
    return result;
}

OwnerId operation_id(const Json& record, std::string_view action) {
    const auto identity = Json::array({"sbk.wan.job.v1", record.at("key"), record.at("account"),
        record.at("expected"), record.at("request"), action}).dump();
    const auto digest = mc::polling_document_digest(identity);
    if (!digest.successful()) { throw std::runtime_error("wan_operation_id"); }
    const auto id = parse_owner_id(ipc::development::health_identity(*digest.value).substr(0, 32));
    if (!id) { throw std::runtime_error("wan_operation_id"); }
    return *id;
}

Json ipv4_json(const mc::Ethernet& change) {
    if (std::holds_alternative<mc::Dhcp>(change.ipv4)) { return {{"mode", "dhcp"}}; }
    const auto& ip = std::get<mc::StaticIpv4>(change.ipv4);
    Json value{{"mode", "static"}, {"address", ip.address}, {"prefix_length", ip.prefix}};
    if (ip.gateway) { value["gateway"] = *ip.gateway; }
    if (ip.dns && !ip.dns->empty()) { value["dns"] = *ip.dns; }
    return value;
}

Json& wan_port(Json& network, std::string_view id) {
    auto& ports = network.at("ethernet");
    const auto port = std::find_if(ports.begin(), ports.end(), [id](const Json& row) {
        return row.at("port_id").get_ref<const std::string&>() == id && row.at("role") == "wan";
    });
    if (port == ports.end()) { throw std::invalid_argument("wan_port"); }
    return *port;
}

std::string policy_digest(Json network, std::string_view wan) {
    wan_port(network, wan).erase("ipv4");
    const auto bytes = network.dump();
    ipc::ProfileHash digest{};
    unsigned size{};
    if (bytes.size() > config::network_document_max_bytes ||
        EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 || size != digest.size()) {
        throw std::runtime_error("wan_policy_digest");
    }
    return ipc::development::health_identity(digest);
}

std::string ip_text(const mc::ObservedIpv4Address& address) {
    std::array<char, INET_ADDRSTRLEN> buffer{};
    if (!::inet_ntop(AF_INET, address.data(), buffer.data(), buffer.size())) { throw std::runtime_error("wan_ip_format"); }
    return buffer.data();
}

mc::WanOperationReply reply(const Json& record) {
    mc::WanOperationReply result{wire_id(record.at("key").get_ref<const std::string&>()),
        static_cast<State>(record.at("state").get<unsigned>()), {}, {}};
    if (record.contains("candidate")) { result.candidate_revision = stored_version(record.at("candidate")).revision; }
    if (record.contains("restored")) { result.restored_revision = stored_version(record.at("restored")).revision; }
    return result;
}

class WanAuthority final : public OwnerAuthority {
public:
    explicit WanAuthority(std::shared_ptr<const OwnerAuthority> fallback) : fallback_(std::move(fallback)) {}
    struct Grant final : AdmissionLease {
        AuthContext auth;
        std::string actor;
        std::atomic<bool> open{true};
        std::atomic<Clock::time_point> confirm_until{};
        std::atomic<std::shared_ptr<const mc::NetworkObservation>> confirmation_sample;
        std::optional<WanWorkflowFence> root;
        bool schema2{}, baseline{}, confirm_factory{};
        bool valid() const noexcept override {
            return open.load() && (!root || (Clock::now() < root->expires && root->lease->valid()));
        }
    };
    std::shared_ptr<Grant> begin(std::string account, bool schema2, const std::optional<WanWorkflowFence>& root,
                                 bool baseline = false, bool confirm_factory = false) {
        auto grant = std::make_shared<Grant>();
        grant->schema2 = schema2;
        grant->root = root;
        grant->baseline = baseline;
        grant->confirm_factory = confirm_factory;
        ipc::Uuid bytes{};
        if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) { throw std::runtime_error("wan_entropy"); }
        const auto id = parse_owner_id(ipc::development::health_identity(bytes));
        if (!id) { throw std::runtime_error("wan_entropy"); }
        grant->auth = {*id};
        const auto digest = mc::polling_document_digest("sbk.wan.actor.v1/" + account);
        if (!digest.successful()) { throw std::runtime_error("wan_actor"); }
        grant->actor = ipc::development::health_identity(*digest.value).substr(0, 32);
        active_.store(grant);
        return grant;
    }
    void end() noexcept {
        if (const auto grant = active_.exchange({})) { grant->open = false; }
    }
    std::optional<Authorization> authorize(const AuthContext& context, const AuthorizationScope& scope) const override {
        const auto grant = active_.load();
        if (!grant || grant->auth.session != context.session) { return fallback_->authorize(context, scope); }
        if (!grant->valid()) { return {}; }
        if (grant->baseline && scope.action != OwnerAction::start_apply &&
            (!grant->confirm_factory || scope.action != OwnerAction::confirm)) { return {}; }
        const auto sample = grant->confirmation_sample.load();
        const bool confirming = scope.action == OwnerAction::confirm && Clock::now() < grant->confirm_until.load() &&
            (!grant->schema2 || (sample && sample == observation.load()));
        const bool proof = confirming &&
            scope.evidence.size() == 2 && std::ranges::all_of(scope.evidence, [](const auto& row) {
                return row.phase == ApplyPhase::applied;
            });
        if (scope.action != OwnerAction::read_view && scope.action != OwnerAction::save &&
            scope.action != OwnerAction::start_apply && scope.action != OwnerAction::query_operation && !confirming) { return {}; }
        return Authorization{grant->actor, storage::ChangeSource::web, grant, false, true, proof,
            grant->schema2, false, {}};
    }
    std::atomic<std::shared_ptr<const mc::NetworkObservation>> observation;
private:
    std::shared_ptr<const OwnerAuthority> fallback_;
    std::atomic<std::shared_ptr<Grant>> active_;
};
}

class WanWorkflow::Impl {
public:
    Impl(const std::filesystem::path& journal, std::shared_ptr<const OwnerAuthority> fallback,
        std::shared_ptr<const domain::HardwareProfile> profile, AuthContext read_context, AuthContext site_context,
        bool schema2, std::optional<WanWorkflowFence> root)
        : authority(std::make_shared<WanAuthority>(std::move(fallback))), profile_(std::move(profile)),
          hardware_(profile_hash(profile_->sha256())), read_(read_context), site_(site_context), schema2_(schema2),
          root_(std::move(root)) {
        if (root_ && (!schema2_ || !root_->lease || !root_live())) { throw std::runtime_error("wan_root_lease"); }
        auto opened = platform::linux::open_durable_files(journal);
        if (!opened.ok()) { throw std::runtime_error("wan_journal_open"); }
        journal_ = std::move(opened.files);
        const auto saved = journal_->read(journal_name, journal_cap);
        if (saved.error == platform::FileError::missing) { return; }
        if (!saved.ok()) { throw std::runtime_error("wan_journal_read"); }
        const auto envelope = Json::parse(saved.bytes);
        const auto schema = envelope.at("schema_version");
        if ((schema != 1 && schema != 2) || (schema == 2 && !schema2_) || envelope.at("profile") != profile_->sha256()) {
            throw std::runtime_error("wan_journal_schema");
        }
        records_ = envelope.at("records");
        if (!records_.is_array() || records_.size() > max_records) { throw std::runtime_error("wan_journal_limit"); }
        unsigned running{};
        std::vector<std::string> keys;
        for (const auto& row : records_) {
            const auto state = reply(row).state;
            if (state < State::pending || state > State::missing || !row.at("account").is_string() ||
                !row.at("request").is_object()) { throw std::runtime_error("wan_journal_record"); }
            const auto key = row.at("key").get<std::string>();
            if (std::ranges::find(keys, key) != keys.end()) { throw std::runtime_error("wan_journal_duplicate"); }
            keys.push_back(key);
            (void)stored_version(row.at("expected"));
            if ((root_ && !row.contains("policy_sha256")) ||
                (row.contains("policy_sha256") && (schema != 2 || !row.at("policy_sha256").is_string()))) {
                throw std::runtime_error("wan_journal_policy");
            }
            if (active(state)) { ++running; }
        }
        if (running > 1) { throw std::runtime_error("wan_journal_multiple"); }
        published_ = records_;
    }

    void start(std::shared_ptr<ConfigOwner> owner, ParticipantSession site) {
        if (!root_live()) { throw std::runtime_error("wan_root_lease"); }
        owner_ = std::move(owner);
        site_session_ = site;
        if (!records_.empty()) {
            const auto pinned = view();
            if (!pinned) { throw std::runtime_error("wan_journal_owner"); }
            const auto& current = *pinned.view().version();
            for (const auto& row : records_) {
                for (const auto key : {"expected", "candidate", "restored"}) {
                    if (!row.contains(key)) { continue; }
                    const auto recorded = stored_version(row.at(key));
                    if (current.store_id != recorded.store_id || current.binding_id != recorded.binding_id ||
                        current.config_epoch != recorded.config_epoch) { throw std::runtime_error("wan_journal_binding"); }
                }
            }
        }
        // Leave another binding's journal intact, including an interrupted write.
        if (!root_live()) { throw std::runtime_error("wan_root_lease"); }
        const auto residue = journal_->remove_file(staging_name);
        if ((!residue.ok() && residue.error != platform::FileError::missing) || !journal_->sync_directory("").ok()) {
            throw std::runtime_error("wan_journal_staging");
        }
        worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
        started_ = true;
    }

    void stop() noexcept {
        started_ = false;
        worker_.request_stop();
        queue_ready_.notify_all();
        if (worker_.joinable()) { worker_.join(); }
        authority->end();
    }

    void observe(std::shared_ptr<const mc::NetworkObservation> sample) noexcept { authority->observation.store(std::move(sample)); }

    bool baseline_verified(const OwnerView& value) const {
        if (!root_live() || failed_.load() || !schema2_ || !value.version() || !value.network() ||
            !value.network()->policy_v2) { return false; }
        if (root_ && (!value.confirmed_version() || *value.confirmed_version() != *value.version() ||
            value.status().source_maintenance || value.status().readiness != ConfigReadiness::ready)) { return false; }
        if (root_) {
            std::lock_guard lock(mutex_);
            if (std::ranges::any_of(published_, [](const Json& row) {
                const auto state = reply(row).state;
                return active(state) || state == State::recovery_required;
            })) { return false; }
        }
        const auto& ethernet = value.network()->ethernet;
        const auto wan = std::ranges::find(ethernet, config::EthernetRole::wan, &config::EthernetConfig::role);
        return wan != ethernet.end() && proof(value, wan->port_id, authority->observation.load());
    }

    std::optional<mc::Payload> request(const mc::WanOperationRequest& message, Clock::time_point deadline) {
        const auto fail = [&](State state) { return mc::Payload{mc::WanOperationReply{message.operation, state, {}, {}}}; };
        if (!started_.load() || failed_.load() || !root_live()) { return fail(State::unavailable); }
        const auto key = ipc::development::health_identity(message.operation);
        const Json change = message.change ? Json{{"port_id", message.change->port_id}, {"ipv4", ipv4_json(*message.change)},
            {"etag", ipc::development::health_identity(*message.expected_etag)}} : Json(nullptr);
        std::lock_guard lock(mutex_);
        const auto match = [&](const Json& row) { return row.at("key") == key; };
        const auto existing = std::find_if(published_.begin(), published_.end(), match);
        if (existing != published_.end()) {
            if (existing->at("account") != message.account) { return fail(message.change ? State::conflict : State::missing); }
            if (message.change && existing->at("request") != change) { return fail(State::conflict); }
            return reply(*existing);
        }
        if (!message.change) { return fail(State::missing); }
        if (last_rejection_ && last_rejection_->key == key && last_rejection_->account == message.account &&
            last_rejection_->request == change && Clock::now() < last_rejection_->deadline) { return fail(last_rejection_->state); }
        if (pending_) {
            if (pending_->key == key && pending_->account == message.account && pending_->request == change) { return {}; }
            return fail(State::conflict);
        }
        if (std::ranges::any_of(published_, [](const Json& row) {
            const auto state = reply(row).state;
            return active(state) || state == State::recovery_required;
        })) { return fail(State::conflict); }
        pending_ = Input{key, message.account, change, deadline};
        queue_ready_.notify_one();
        return {};
    }

    std::shared_ptr<WanAuthority> authority;
private:
    struct Input {
        std::string key, account;
        Json request;
        Clock::time_point deadline;
        State state{State::pending};
    };
    std::shared_ptr<const domain::HardwareProfile> profile_;
    ipc::ProfileHash hardware_;
    AuthContext read_, site_;
    std::unique_ptr<platform::DurableFiles> journal_;
    std::shared_ptr<ConfigOwner> owner_;
    ParticipantSession site_session_;
    mutable std::mutex mutex_;
    std::condition_variable_any queue_ready_;
    Json records_ = Json::array(), published_ = Json::array();
    std::optional<Input> pending_, last_rejection_;
    const bool schema2_;
    const std::optional<WanWorkflowFence> root_;
    std::atomic<bool> started_{}, failed_{};
    std::jthread worker_;

    bool root_live() const noexcept {
        return !root_ || (Clock::now() < root_->expires && root_->lease->valid());
    }

    void persist() {
        const int schema = std::ranges::any_of(records_, [](const Json& row) { return row.contains("policy_sha256"); }) ? 2 : 1;
        const auto bytes = Json{{"schema_version", schema}, {"profile", profile_->sha256()}, {"records", records_}}.dump();
        if (!root_live() || bytes.size() > journal_cap || !journal_->write_new(staging_name, bytes).ok() || !root_live() ||
            !journal_->replace_file(staging_name, journal_name).ok() || !journal_->sync_directory("").ok()) {
            throw std::runtime_error("wan_journal_commit");
        }
        std::lock_guard lock(mutex_);
        published_ = records_;
    }

    void transition(Json& record, State next) {
        record["state"] = static_cast<unsigned>(next);
        persist();
    }

    ViewLease view() const {
        auto result = owner_->acquire_view(read_);
        if (!result.lease || !result.lease.view().authoritative() ||
            result.lease.view().status().readiness != ConfigReadiness::ready || !result.lease.view().version()) { return {}; }
        return std::move(result.lease);
    }

    bool proof(const OwnerView& owner, const std::string& wan,
        const std::shared_ptr<const mc::NetworkObservation>& cached) const {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        if (!cached || cached->version != wire_version(*owner.version()) || cached->hardware != hardware_ ||
            cached->sampled_ns > now || now - cached->sampled_ns >= mc::network_observation_max_age_ns ||
            owner.status().apply_phase != ApplyPhase::applied) { return false; }
        if (const auto& policy = owner.network()->policy_v2; policy &&
            (!cached->policy || cached->policy->apply != wire_id(id_text(owner.status().apply_id)) ||
             cached->policy->tunnel_open != (policy->ipsec && policy->ipsec->enabled))) { return false; }
        auto sample = *cached;
        mc::expire_network_leases(sample);
        const auto dns_is_current = sample.dns && sample.dns->sampled_ns <= now &&
            now - sample.dns->sampled_ns < mc::network_observation_max_age_ns &&
            (sample.dns->servers.empty() || sample.dns->source_port_id == wan);
        bool lan{}, verified_wan{};
        for (const auto& port : owner.network()->ethernet) {
            const bool is_lan = port.role == config::EthernetRole::lan;
            if (!is_lan && port.port_id != wan) { continue; }
            const auto seen = std::find_if(sample.ports.begin(), sample.ports.end(), [&](const auto& row) { return row.id == port.port_id; });
            if (seen == sample.ports.end() || !seen->address || !seen->prefix || !port.ipv4) { return false; }
            if (const auto& ip = port.ipv4->static_config) {
                if (ip_text(*seen->address) != ip->address || *seen->prefix != ip->prefix_length ||
                    (seen->gateway ? std::optional{ip_text(*seen->gateway)} : std::nullopt) != ip->gateway) { return false; }
                if (!is_lan) {
                    if (!dns_is_current) { return false; }
                    std::vector<std::string> servers;
                    for (const auto& server : sample.dns->servers) { servers.push_back(ip_text(server)); }
                    if (servers != ip->dns.value_or(std::vector<std::string>{})) { return false; }
                }
            } else if (!seen->lease_until_boot_ns || !dns_is_current) { return false; }
            if (is_lan) { lan = true; }
            else { verified_wan = true; }
        }
        return lan && verified_wan;
    }

    struct WanDocuments {
        std::string site;
        std::string network;
        std::optional<std::string> storage;

        std::vector<config::SiteConfigInput> inputs() const {
            std::vector<config::SiteConfigInput> result{{"site.json", site}, {"network.json", network}};
            if (storage) { result.push_back({"storage.json", *storage}); }
            return result;
        }
    };

    std::optional<WanDocuments> documents(const OwnerView& value, const Json& record,
        const Json& ipv4) const {
        const auto docs = value.documents();
        const auto site = std::find_if(docs.begin(), docs.end(), [](const auto& doc) { return doc.name == "site.json"; });
        const auto network = std::find_if(docs.begin(), docs.end(), [](const auto& doc) { return doc.name == "network.json"; });
        const bool schema2 = record.contains("policy_sha256");
        if (site == docs.end() || network == docs.end() || network->schema_version != (schema2 ? "2" : "1")) { return {}; }
        const auto& port = record.at("request").at("port_id").get_ref<const std::string&>();
        auto patched = Json::parse(network->bytes);
        if (schema2 && policy_digest(patched, port) != record.at("policy_sha256").get_ref<const std::string&>()) {
            return {};
        }
        wan_port(patched, port)["ipv4"] = ipv4;
        const auto storage = std::ranges::find(docs, "storage.json", &config::SiteConfigDocument::name);
        return WanDocuments{site->bytes, patched.dump(),
            storage == docs.end() ? std::nullopt : std::optional{storage->bytes}};
    }

    State admit(const Input& input) {
        if (Clock::now() >= input.deadline) { return State::unavailable; }
        if (root_ && (!root_live() || root_->expires - Clock::now() < schema2_transaction_window)) {
            return State::unavailable;
        }
        auto pinned = view();
        if (!pinned) { return State::unavailable; }
        const auto& value = pinned.view();
        const auto expected = *value.version();
        const auto tag = mc::wan_etag(wire_version(expected), hardware_);
        if (!tag.successful() || input.request.at("etag") != ipc::development::health_identity(*tag.value)) {
            return State::precondition_failed;
        }
        const bool schema2 = value.network()->policy_v2.has_value();
        if (value.status().source_maintenance || (schema2 && !schema2_) || (root_ && !schema2)) { return State::unavailable; }
        const auto net = std::find_if(value.documents().begin(), value.documents().end(),
            [](const auto& doc) { return doc.name == "network.json"; });
        if (net == value.documents().end()) { return State::unavailable; }
        const auto& port = input.request.at("port_id").get_ref<const std::string&>();
        auto network_document = Json::parse(net->bytes);
        Json before;
        try { before = wan_port(network_document, port).at("ipv4"); }
        catch (const std::invalid_argument&) { return State::rejected; }
        auto candidate = input.request.at("ipv4");
        if (before.value("dns", Json::array()).empty()) { before.erase("dns"); }
        const bool unchanged = before == candidate;
        Json row{{"key", input.key}, {"account", input.account}, {"request", input.request},
            {"expected", version_json(expected)}, {"before", before},
            {"state", static_cast<unsigned>(unchanged ? State::no_change : State::pending)}};
        if (schema2) {
            if (!value.confirmed_version() || *value.confirmed_version() != expected ||
                !proof(value, port, authority->observation.load())) { return State::unavailable; }
            row["policy_sha256"] = policy_digest(std::move(network_document), port);
        }
        if (!unchanged) {
            const auto merged = documents(value, row, candidate);
            if (!merged) { return State::unavailable; }
            const auto files = merged->inputs();
            const auto support = schema2 ? config::NetworkSchemaSupport::v1_and_v2 : config::NetworkSchemaSupport::v1_only;
            if (!config::SiteConfigLoader{support}.load(files, profile_).valid()) { return State::rejected; }
            if (!schema2 && !proof(value, port, authority->observation.load())) { return State::unavailable; }
        }
        if (records_.size() == max_records) { records_.erase(records_.begin()); }
        records_.push_back(std::move(row));
        persist();
        return State::pending;
    }

    OwnerResult call(OwnerAction action, const Json& row, const WanAuthority::Grant& grant,
        std::string_view identity, const storage::ConfigVersion* expected = nullptr,
        std::span<const config::SiteConfigInput> docs = {}, Clock::time_point until = Clock::time_point::max(),
        OwnerId apply_id = {}) {
        OwnerRequest request;
        request.action = action;
        request.auth = grant.auth;
        request.operation_id = operation_id(row, identity);
        request.trace_id = operation_id(row, "trace");
        request.expected = expected;
        request.apply_id = apply_id;
        request.documents = docs;
        const auto now = Clock::now();
        request.deadline = std::min(until, now + owner_budget);
        if (action == OwnerAction::start_apply) { request.deadline = until; }
        const auto result = owner_->submit(request);
        if (result.outcome != OwnerOutcome::accepted) { OwnerResult out; out.outcome = result.outcome; return out; }
        if (result.handle.wait_until(std::min(until, now + owner_budget))) { return *result.handle.result(); }
        OwnerResult out; out.outcome = OwnerOutcome::indeterminate; return out;
    }

    OwnerResult save(const Json& row, const WanAuthority::Grant& grant, const storage::ConfigVersion& expected, bool restore) {
        auto pinned = view();
        OwnerResult out;
        out.outcome = OwnerOutcome::conflict;
        if (!pinned || *pinned.view().version() != expected) { return out; }
        const auto merged = documents(pinned.view(), row, restore ? row.at("before") : row.at("request").at("ipv4"));
        if (!merged) { return out; }
        pinned = {};
        const auto files = merged->inputs();
        return call(OwnerAction::save, row, grant, restore ? "rollback" : "candidate", &expected, files);
    }

    bool site_receipt(const OwnerId& apply, const Json& row, Clock::time_point deadline) {
        const auto lease = owner_->take_apply(site_, site_session_);
        if (!lease || lease.envelope().apply_id() != apply || !lease.envelope().site()) { return false; }
        const auto& payload = lease.envelope();
        ApplyReceipt receipt{payload.manager_instance(), apply, payload.version(), Participant::site,
            payload.session_epoch(), 1, ReceiptOutcome::applied};
        OwnerRequest request;
        request.action = OwnerAction::receive_receipt;
        request.auth = site_;
        request.operation_id = operation_id(row, "site-receipt");
        request.trace_id = operation_id(row, "trace");
        request.receipt = &receipt;
        request.deadline = deadline;
        const auto sent = owner_->submit(request);
        return sent.outcome == OwnerOutcome::accepted && sent.handle.wait_until(deadline) &&
            sent.handle.result()->outcome == OwnerOutcome::accepted;
    }

    enum class ApplyResult { verified, failed, uncertain };

    ApplyResult apply(Json& row, WanAuthority::Grant& grant, const storage::ConfigVersion& version, bool restore,
        std::stop_token stop) {
        const auto budget = grant.schema2 ? (restore ? schema2_rollback_budget : schema2_apply_budget) :
            (restore ? rollback_budget : apply_budget);
        const auto until = std::min(Clock::now() + budget, root_ ? root_->expires : Clock::time_point::max());
        while (!stop.stop_requested() && grant.valid() && Clock::now() < until) {
            const auto started = call(OwnerAction::start_apply, row, grant, restore ? "restore-apply" : "apply", &version, {}, until);
            if (started.outcome == OwnerOutcome::conflict) { return ApplyResult::failed; }
            if (started.outcome == OwnerOutcome::unavailable || started.outcome == OwnerOutcome::busy) {
                std::this_thread::sleep_for(60ms);
                continue;
            }
            if (started.outcome != OwnerOutcome::accepted || !site_receipt(started.apply_id, row, std::min(until, Clock::now() + owner_budget))) {
                return ApplyResult::failed;
            }
            if (!restore && !grant.baseline) { transition(row, State::applying); }
            const auto& port = row.at("request").at("port_id").get_ref<const std::string&>();
            while (!stop.stop_requested() && grant.valid() && Clock::now() < until) {
                auto pinned = view();
                if (!pinned || *pinned.view().version() != version) { return ApplyResult::failed; }
                const auto& current = pinned.view();
                const auto phase = current.status().apply_phase;
                if (current.status().apply_id != started.apply_id || phase == ApplyPhase::failed ||
                    phase == ApplyPhase::unavailable) { return ApplyResult::failed; }
                if (phase == ApplyPhase::applied) {
                    if (!restore && !grant.baseline && reply(row).state != State::verifying) { transition(row, State::verifying); }
                    const auto sample = authority->observation.load();
                    if (proof(current, port, sample)) {
                        if (grant.baseline && !grant.confirm_factory) { return ApplyResult::verified; }
                        pinned = {};
                        const auto sample_expiry = Clock::time_point(std::chrono::nanoseconds(sample->sampled_ns) +
                            std::chrono::nanoseconds(mc::network_observation_max_age_ns));
                        grant.confirmation_sample.store(sample);
                        grant.confirm_until = std::min({until, Clock::now() + 500ms, sample_expiry});
                        const auto confirmed = call(OwnerAction::confirm, row, grant, restore ? "restore-confirm" : "confirm",
                            &version, {}, until, started.apply_id);
                        grant.confirm_until.store(Clock::time_point{});
                        grant.confirmation_sample.store({});
                        if (confirmed.outcome == OwnerOutcome::saved || confirmed.outcome == OwnerOutcome::no_change) {
                            return ApplyResult::verified;
                        }
                        if (grant.schema2 && (confirmed.outcome == OwnerOutcome::denied ||
                            confirmed.outcome == OwnerOutcome::unavailable)) {
                            std::this_thread::sleep_for(40ms);
                            continue;
                        }
                        return confirmed.outcome == OwnerOutcome::indeterminate ? ApplyResult::uncertain : ApplyResult::failed;
                    }
                }
                std::this_thread::sleep_for(40ms);
            }
            return ApplyResult::failed;
        }
        return ApplyResult::failed;
    }

    void process(Json& row, bool restart, std::stop_token stop) {
        const bool schema2 = row.contains("policy_sha256");
        if (!root_live() || (root_ && !schema2)) { return; }
        const auto grant = authority->begin(row.at("account").get<std::string>(), schema2, root_);
        struct Release { WanAuthority& authority; ~Release() { authority.end(); } } release{*authority};
        auto state = reply(row).state;
        if (state == State::pending) {
            auto saved = restart ? call(OwnerAction::query_operation, row, *grant, "candidate") :
                save(row, *grant, stored_version(row.at("expected")), false);
            if (stop.stop_requested() || !grant->valid()) { return; }
            if (saved.outcome == OwnerOutcome::indeterminate) {
                saved = call(OwnerAction::query_operation, row, *grant, "candidate");
                if (saved.outcome == OwnerOutcome::operation_unknown) {
                    transition(row, State::recovery_required);
                    return;
                }
            }
            if (saved.outcome != OwnerOutcome::saved || !saved.version) {
                transition(row, saved.outcome == OwnerOutcome::no_change ? State::no_change :
                    saved.outcome == OwnerOutcome::conflict ? State::conflict :
                    saved.outcome == OwnerOutcome::operation_unknown || saved.outcome == OwnerOutcome::not_committed ? State::rejected :
                    saved.outcome == OwnerOutcome::invalid ? State::rejected : State::recovery_required);
                return;
            }
            row["candidate"] = version_json(*saved.version);
            transition(row, State::saved);
            state = State::saved;
        }

        const auto candidate = stored_version(row.at("candidate"));
        bool verify_again{};
        if (restart && state == State::verifying) {
            const auto pinned = view();
            if (pinned && *pinned.view().version() == candidate && pinned.view().confirmed_version() &&
                *pinned.view().confirmed_version() == candidate) {
                if (!schema2) { transition(row, State::confirmed); return; }
                verify_again = true;
            }
        }
        if (!restart || verify_again) {
            const auto applied = apply(row, *grant, candidate, false, stop);
            if (applied == ApplyResult::verified) { transition(row, State::confirmed); return; }
            if (applied == ApplyResult::uncertain) { transition(row, State::recovery_required); return; }
        }
        if (stop.stop_requested() || !grant->valid()) { return; }
        transition(row, State::rolling_back);

        std::optional<storage::ConfigVersion> restored;
        if (row.contains("restored")) { restored = stored_version(row.at("restored")); }
        if (restart && restored && !schema2) {
            const auto pinned = view();
            if (pinned && *pinned.view().version() == *restored && pinned.view().confirmed_version() &&
                *pinned.view().confirmed_version() == *restored) { transition(row, State::rolled_back); return; }
        }
        if (!restored) {
            auto result = call(OwnerAction::query_operation, row, *grant, "rollback");
            if (result.outcome == OwnerOutcome::operation_unknown) {
                const auto deadline = Clock::now() + apply_budget;
                do {
                    result = save(row, *grant, candidate, true);
                    if (result.outcome != OwnerOutcome::busy) { break; }
                    std::this_thread::sleep_for(50ms);
                } while (!stop.stop_requested() && Clock::now() < deadline);
            }
            if (stop.stop_requested() || !grant->valid()) { return; }
            if (result.outcome == OwnerOutcome::indeterminate) { result = call(OwnerAction::query_operation, row, *grant, "rollback"); }
            if (result.outcome == OwnerOutcome::saved && result.version) {
                restored = *result.version;
                row["restored"] = version_json(*restored);
                persist();
            }
        }
        if (restored && apply(row, *grant, *restored, true, stop) == ApplyResult::verified) { transition(row, State::rolled_back); }
        else if (!stop.stop_requested() && grant->valid()) { transition(row, State::recovery_required); }
    }

    void bootstrap_baseline(std::stop_token stop) {
        auto pinned = view();
        if (!pinned) { return; }
        const auto& view = pinned.view();
        if (view.status().source_maintenance || view.status().apply_phase == ApplyPhase::applying ||
            view.status().apply_phase == ApplyPhase::applied || !view.network()->policy_v2) { return; }
        const auto* confirmed = view.confirmed_version();
        const bool confirm_factory = !confirmed;
        if (confirm_factory) {
            // A factory seed comes from a protected Horus startup input. Never
            // seed over an existing WAN operation or a different document.
            if (!records_.empty() || !root_->factory_network_sha256) { return; }
            const auto docs = view.documents();
            const auto network = std::ranges::find(docs, "network.json", &config::SiteConfigDocument::name);
            if (network == docs.end()) { return; }
            const auto digest = mc::polling_document_digest(network->bytes);
            if (!digest.successful() || ipc::development::health_identity(*digest.value) != *root_->factory_network_sha256) { return; }
        } else if (*confirmed != *view.version()) { return; }
        if (std::ranges::any_of(records_, [](const Json& row) {
            return active(reply(row).state) || reply(row).state == State::recovery_required;
        })) { return; }
        const auto& ports = view.network()->ethernet;
        const auto port = std::ranges::find(ports, config::EthernetRole::wan, &config::EthernetConfig::role);
        if (port == ports.end()) { return; }
        const auto version = *view.version();
        auto grant = authority->begin("boot-baseline", true, root_, true, confirm_factory);
        struct Release { WanAuthority& authority; ~Release() { authority.end(); } } release{*authority};
        Json row{{"key", id_text(grant->auth.session)}, {"account", "boot-baseline"}, {"expected", version_json(version)},
                 {"request", {{"port_id", port->port_id}}}};
        pinned = {};
        (void)apply(row, *grant, version, false, stop);
    }

    void run(std::stop_token stop) noexcept {
        try {
            for (auto& row : records_) {
                if (stop.stop_requested() || !root_live()) { return; }
                if (active(reply(row).state)) { process(row, true, stop); }
            }
            while (!stop.stop_requested() && root_live()) {
                if (root_) { bootstrap_baseline(stop); }
                std::optional<Input> next;
                {
                    std::unique_lock lock(mutex_);
                    const auto ready = [&] { return pending_.has_value(); };
                    if (root_) { queue_ready_.wait_for(lock, stop, 250ms, ready); }
                    else { queue_ready_.wait(lock, stop, ready); }
                    if (stop.stop_requested()) { return; }
                    next = pending_;
                }
                if (!next) { continue; }
                auto& input = *next;
                const auto result = admit(input);
                {
                    std::lock_guard lock(mutex_);
                    pending_.reset();
                    if (result != State::pending) {
                        input.state = result;
                        input.deadline = Clock::now() + 2s;
                        last_rejection_ = input;
                    }
                }
                if (result == State::pending && active(reply(records_.back()).state)) { process(records_.back(), false, stop); }
            }
        } catch (...) { failed_ = true; }
    }
};

WanWorkflow::WanWorkflow(const std::filesystem::path& journal, std::shared_ptr<const OwnerAuthority> fallback,
    std::shared_ptr<const domain::HardwareProfile> profile, AuthContext read_context, AuthContext site_context,
    bool schema2, std::optional<WanWorkflowFence> root)
    : impl_(std::make_unique<Impl>(journal, std::move(fallback), std::move(profile), read_context, site_context, schema2, std::move(root))) {}
WanWorkflow::~WanWorkflow() { stop(); }
std::shared_ptr<const OwnerAuthority> WanWorkflow::authority() const { return impl_->authority; }
void WanWorkflow::start(std::shared_ptr<ConfigOwner> owner, ParticipantSession site) { impl_->start(std::move(owner), site); }
void WanWorkflow::stop() noexcept { impl_->stop(); }
void WanWorkflow::observe(std::shared_ptr<const mc::NetworkObservation> value) noexcept { impl_->observe(std::move(value)); }
bool WanWorkflow::baseline_verified(const OwnerView& value) const { return impl_->baseline_verified(value); }
std::optional<mc::Payload> WanWorkflow::request(const mc::WanOperationRequest& value, Clock::time_point deadline) {
    return impl_->request(value, deadline);
}

}
