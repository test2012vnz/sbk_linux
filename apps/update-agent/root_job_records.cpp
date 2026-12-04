#include <sbk_edge/update/root_job_records.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update {
namespace {
using Json = nlohmann::json;
using platform::FileError;
using Error = RootJobRecordError;
using Digest = std::array<unsigned char, 32>;
constexpr std::size_t manifest_limit = 64U * 1024U, allocation_batch = 16;
constexpr std::string_view magic = "SBKJR001";
struct Failure { Error error; FileError file{FileError::none}; };
void need(bool value, Error error = Error::recovery_required) { if (!value) { throw Failure{error}; } }
void io(platform::FileResult result) {
    if (result.ok()) { return; }
    const auto error = result.error == FileError::cancelled ? Error::cancelled : result.error == FileError::locked ? Error::busy :
        result.error == FileError::exists ? Error::conflict :
        result.error == FileError::no_space || result.error == FileError::limit ? Error::capacity :
        result.error == FileError::unsupported ? Error::unsupported :
        result.error == FileError::unsafe || result.error == FileError::missing ? Error::recovery_required : Error::io_failed;
    throw Failure{error, result.error};
}
bool live(const storage::FileOperation& op) noexcept {
    return !op.stop.stop_requested() && std::chrono::steady_clock::now() < op.deadline &&
        (!op.admitted || op.admitted(op.admission_context));
}
bool admitted(const void* raw) noexcept { return live(*static_cast<const storage::FileOperation*>(raw)); }
void alive(const storage::FileOperation& op) { need(live(op), Error::cancelled); }
platform::FileWork work(const storage::FileOperation& op) { return {admitted, &op}; }
bool hex(std::string_view s, std::size_t length) {
    return s.size() == length && s.find_first_not_of("0123456789abcdef") == s.npos && s.find_first_not_of('0') != s.npos;
}
bool name(std::string_view s) {
    return !s.empty() && s.size() <= 64 && s.front() >= 'a' && s.front() <= 'z' &&
        s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") == s.npos && s != "." && s != "..";
}
bool slot(std::string_view s) {
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    return !s.empty() && s.size() <= 64 && alpha(s.front()) &&
        std::all_of(s.begin(), s.end(), [&](char c) { return alpha(c) || c == '_' || c == '-' || c == '.'; });
}
RootJobRecordRequest canonical(const RootJobRecordRequest& input) {
    const auto& s = input.scope;
    need(hex(s.reservation_id, 32) && hex(s.job_id, 32) && hex(s.installation_operation, 32) && hex(s.reset_epoch, 32) &&
        hex(s.release_sha256, 64) && slot(s.source_slot) && slot(s.target_slot) && s.source_slot != s.target_slot &&
        s.generation && s.reset_generation && s.reservation_id != s.job_id && s.reservation_id != s.installation_operation, Error::invalid_request);
    need(!input.records.empty() && input.records.size() <= root_job_record_limit, Error::invalid_request);
    for (const auto& row : input.records) {
        need(name(row.key) && row.maximum_payload_bytes && row.maximum_payload_bytes <= platform::reserved_record_bytes_limit - root_job_record_header_bytes, Error::invalid_request);
    }
    auto request = input;
    std::sort(request.records.begin(), request.records.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    for (std::size_t i = 0; i < request.records.size(); ++i) {
        const auto& row = request.records[i];
        need(name(row.key) && row.maximum_payload_bytes && row.maximum_payload_bytes <= platform::reserved_record_bytes_limit - root_job_record_header_bytes &&
            (!i || request.records[i - 1].key != row.key), Error::invalid_request);
    }
    return request;
}
Digest digest(std::string_view bytes) {
    Digest result{}; unsigned length{};
    need(EVP_Digest(bytes.data(), bytes.size(), result.data(), &length, EVP_sha256(), nullptr) == 1 && length == result.size(), Error::io_failed);
    return result;
}
std::string physical(std::size_t index) {
    need(index < root_job_record_limit, Error::invalid_request);
    return "r" + std::string(1, static_cast<char>('0' + index / 100)) +
        static_cast<char>('0' + index / 10 % 10) + static_cast<char>('0' + index % 10) + ".bin";
}
Json node(platform::FileNodeId id) { return Json::array({id.device, id.inode}); }
void exact(const Json& value, std::initializer_list<const char*> keys) {
    need(value.is_object() && value.size() == keys.size()); for (const auto key : keys) { need(value.contains(key)); }
}
std::uint64_t number(const Json& value) { need(value.is_number_unsigned()); return value.get<std::uint64_t>(); }
platform::FileNodeId node(const Json& value) {
    need(value.is_array() && value.size() == 2); return {number(value[0]), number(value[1])};
}
struct Manifest {
    RootJobRecordRequest request;
    platform::FileNodeId container;
    platform::RecordReservationInventory inventory;
};
void validate(const Manifest& m) {
    need(canonical(m.request) == m.request);
    const auto& inv = m.inventory;
    need(m.container.inode && inv.root.inode && inv.owner_lock.inode && m.container != inv.root && inv.root != inv.owner_lock &&
        inv.root.device == inv.owner_lock.device && inv.records.size() == m.request.records.size() + 1);
    std::set<std::pair<std::uint64_t, std::uint64_t>> ids{{inv.root.device, inv.root.inode}, {inv.owner_lock.device, inv.owner_lock.inode}};
    for (std::size_t i = 0; i < inv.records.size(); ++i) {
        const auto& row = inv.records[i];
        need(row.path == (i ? physical(i - 1) : "manifest.json") && row.parent == inv.root && row.file.inode &&
            row.file.device == inv.root.device && ids.emplace(row.file.device, row.file.inode).second &&
            row.capacity_bytes == (i ? m.request.records[i - 1].maximum_payload_bytes + root_job_record_header_bytes : manifest_limit));
    }
}
std::string encode(const Manifest& m) {
    validate(m); const auto& s = m.request.scope;
    Json specs = Json::array(), rows = Json::array();
    for (const auto& row : m.request.records) { specs.push_back(Json{{"key", row.key}, {"max_payload", row.maximum_payload_bytes}}); }
    for (const auto& row : m.inventory.records) { rows.push_back(Json{{"path", row.path}, {"capacity", row.capacity_bytes}, {"parent", node(row.parent)}, {"file", node(row.file)}}); }
    auto out = Json{{"format", "sbk.edge.root-job-records"}, {"version", 1}, {"scope", {
        {"reservation", s.reservation_id}, {"job", s.job_id}, {"installation", s.installation_operation},
        {"source", s.source_slot}, {"target", s.target_slot}, {"release_sha256", s.release_sha256},
        {"generation", s.generation}, {"reset_epoch", s.reset_epoch}, {"reset_generation", s.reset_generation}}},
        {"specs", std::move(specs)}, {"container", node(m.container)}, {"root", node(m.inventory.root)},
        {"owner_lock", node(m.inventory.owner_lock)}, {"records", std::move(rows)}}.dump() + '\n';
    need(out.size() <= manifest_limit, Error::capacity); return out;
}
Manifest decode(std::string_view raw) {
    need(!raw.empty() && raw.size() <= manifest_limit);
    std::vector<std::set<std::string>> keys;
    const auto j = Json::parse(raw, [&](int depth, Json::parse_event_t event, Json& parsed) {
        need(depth <= 12);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        else if (event == Json::parse_event_t::key) { need(!keys.empty() && keys.back().size() < 32 && keys.back().insert(parsed.get<std::string>()).second); }
        else if (event == Json::parse_event_t::object_end) { need(!keys.empty()); keys.pop_back(); }
        return true;
    });
    exact(j, {"format", "version", "scope", "specs", "container", "root", "owner_lock", "records"});
    need(j.at("format") == "sbk.edge.root-job-records" && number(j.at("version")) == 1);
    const auto& s = j.at("scope"); exact(s, {"reservation", "job", "installation", "source", "target", "release_sha256", "generation", "reset_epoch", "reset_generation"});
    Manifest m; m.request.scope = {s.at("reservation").get<std::string>(), s.at("job").get<std::string>(), s.at("installation").get<std::string>(),
        s.at("source").get<std::string>(), s.at("target").get<std::string>(), s.at("release_sha256").get<std::string>(),
        s.at("reset_epoch").get<std::string>(), number(s.at("generation")), number(s.at("reset_generation"))};
    need(j.at("specs").is_array() && !j.at("specs").empty() && j.at("specs").size() <= root_job_record_limit);
    for (const auto& row : j.at("specs")) { exact(row, {"key", "max_payload"}); m.request.records.push_back({row.at("key").get<std::string>(), number(row.at("max_payload"))}); }
    m.container = node(j.at("container")); m.inventory.root = node(j.at("root")); m.inventory.owner_lock = node(j.at("owner_lock"));
    need(j.at("records").is_array() && j.at("records").size() == m.request.records.size() + 1);
    for (const auto& row : j.at("records")) { exact(row, {"path", "capacity", "parent", "file"}); m.inventory.records.push_back({row.at("path").get<std::string>(), number(row.at("capacity")), node(row.at("parent")), node(row.at("file"))}); }
    try { validate(m); } catch (Failure f) { if (f.error == Error::invalid_request) { f.error = Error::recovery_required; } throw f; }
    need(encode(m) == raw); return m;
}
std::set<std::string> layout(platform::DurableFiles& files, std::size_t maximum) {
    const auto entries = files.list("", maximum + 1); io(entries);
    need(!entries.entries.empty() && entries.entries.size() <= maximum + 1);
    std::set<std::string> names;
    for (const auto& row : entries.entries) {
        need(names.insert(row.name).second);
        need(row.name == "owner.lock" ? !row.directory && row.bytes == 0 :
            row.directory && row.name.starts_with("job-") && hex(std::string_view(row.name).substr(4), 32));
    }
    need(names.contains("owner.lock")); return names;
}
void append32(std::string& out, std::uint32_t n) { for (unsigned shift : {24U, 16U, 8U, 0U}) { out.push_back(static_cast<char>((n >> shift) & 255U)); } }
std::uint32_t read32(std::string_view raw, std::size_t offset) {
    std::uint32_t out{}; for (std::size_t i = offset; i < offset + 4; ++i) { out = (out << 8U) | static_cast<unsigned char>(raw[i]); } return out;
}
void append_digest(std::string& out, const Digest& d) { out.append(reinterpret_cast<const char*>(d.data()), d.size()); }
std::string envelope(std::size_t index, std::string_view payload, const Digest& manifest) {
    std::string out(magic); append32(out, static_cast<std::uint32_t>(index)); append32(out, static_cast<std::uint32_t>(payload.size()));
    append_digest(out, manifest); append_digest(out, digest(payload)); out.append(payload); return out;
}
void check_envelope(std::string_view bytes, std::size_t index, std::uint64_t maximum, const Digest& manifest) {
    need(bytes.size() >= root_job_record_header_bytes && bytes.substr(0, magic.size()) == magic && read32(bytes, 8) == index);
    const auto size = read32(bytes, 12); need(size && size <= maximum && bytes.size() == root_job_record_header_bytes + size);
    need(bytes.substr(16, 32) == std::string_view(reinterpret_cast<const char*>(manifest.data()), manifest.size()));
    const auto hash = digest(bytes.substr(root_job_record_header_bytes));
    need(bytes.substr(48, 32) == std::string_view(reinterpret_cast<const char*>(hash.data()), hash.size()));
}
RootJobRecordResult failure(Failure f) { return {f.error, f.file}; }
}
namespace detail {
struct RootRecordContainer { std::unique_ptr<platform::DurableFiles> files; };
struct RootRecordState {
    const Manifest manifest;
    const std::string manifest_raw;
    const Digest manifest_sha;
    const std::uint64_t floor;
    const std::size_t maximum_jobs;
    const std::set<std::string> parent_names;
    std::weak_ptr<RootRecordContainer> container;
    std::unique_ptr<platform::DurableFiles> files;
    std::vector<std::optional<Digest>> hashes;
    std::atomic_bool valid{true};
    RootRecordState(Manifest m, std::string raw, std::uint64_t minimum, std::size_t maximum, std::set<std::string> names,
        std::shared_ptr<RootRecordContainer> parent, std::unique_ptr<platform::DurableFiles> child)
        : manifest(std::move(m)), manifest_raw(std::move(raw)), manifest_sha(digest(manifest_raw)), floor(minimum),
          maximum_jobs(maximum), parent_names(std::move(names)), container(parent),
          files(std::move(child)), hashes(manifest.request.records.size()) {}
    void close() noexcept { valid.store(false); files.reset(); }
    void header(const storage::FileOperation& op) {
        need(valid.load(), Error::closed); const auto parent = container.lock(); need(parent && parent->files, Error::closed);
        alive(op); io(parent->files->check_root()); const auto id = parent->files->root_identity(); io(id); need(id.identity == manifest.container);
        need(layout(*parent->files, maximum_jobs) == parent_names);
        io(files->check_root()); io(files->verify_reserved_record(manifest.inventory, "manifest.json", "manifest.json", {manifest_raw.data(), manifest_raw.size()}, work(op)));
        const auto space = files->space(); io(space); need(space.available_bytes >= floor, Error::capacity);
        const auto entries = files->list("", manifest.request.records.size() + 2); io(entries);
        need(entries.entries.size() == manifest.request.records.size() + 2);
        std::set<std::string> names;
        for (const auto& row : entries.entries) {
            need(!row.directory && names.insert(row.name).second);
            if (row.name == "owner.lock") { need(row.bytes == 0); }
            else if (row.name == "manifest.json") { need(row.bytes == manifest_raw.size()); }
            else {
                const auto found = std::find_if(manifest.inventory.records.begin() + 1, manifest.inventory.records.end(), [&](const auto& r) { return r.path == row.name; });
                need(found != manifest.inventory.records.end() && row.bytes <= found->capacity_bytes);
            }
        }
        need(names.contains("owner.lock") && names.contains("manifest.json")); alive(op);
    }
    std::size_t index(std::string_view key) const {
        const auto& rows = manifest.request.records;
        const auto found = std::lower_bound(rows.begin(), rows.end(), key, [](const auto& row, auto value) { return row.key < value; });
        need(found != rows.end() && found->key == key, Error::invalid_request); return static_cast<std::size_t>(found - rows.begin());
    }
    RootJobRecordRead record(std::size_t i, const storage::FileOperation& op, bool probe_unused = true) {
        const auto& row = manifest.inventory.records[i + 1];
        const auto raw = files->read(row.path, static_cast<std::size_t>(row.capacity_bytes));
        if (raw.error == FileError::limit) { throw Failure{Error::recovery_required, raw.error}; }
        io(raw); need(!raw.bytes.empty());
        io(files->verify_reserved_record(manifest.inventory, row.path, row.path, {raw.bytes.data(), raw.bytes.size()}, work(op)));
        const bool zero = raw.bytes.size() == row.capacity_bytes && std::all_of(raw.bytes.begin(), raw.bytes.end(), [](char c) { return c == '\0'; });
        if (zero) {
            need(!hashes[i]);
            if (probe_unused) {
                const platform::RecordReservationInventory subset{manifest.inventory.root, manifest.inventory.owner_lock, {row}};
                io(files->verify_unused_records(subset, work(op)));
            }
            return {{}, RootJobRecordState::unused_bytes, {}};
        }
        check_envelope(raw.bytes, i, manifest.request.records[i].maximum_payload_bytes, manifest_sha);
        const auto hash = digest(raw.bytes); need(!hashes[i] || *hashes[i] == hash); hashes[i] = hash;
        alive(op); return {{}, RootJobRecordState::complete_bytes, raw.bytes.substr(root_job_record_header_bytes)};
    }
};
struct RootRecordOwner {
    std::shared_ptr<RootRecordContainer> container;
    std::weak_ptr<RootRecordState> active;
    std::size_t maximum;
    std::uint64_t floor;
    RootRecordOwner(std::unique_ptr<platform::DurableFiles> fs, std::size_t count, std::uint64_t bytes)
        : container(std::make_shared<RootRecordContainer>(RootRecordContainer{std::move(fs)})), maximum(count), floor(bytes) {
        if (!container->files || !maximum || maximum > 32) { throw std::invalid_argument("root_job_record_policy"); }
    }
    void stop() noexcept { if (auto state = active.lock()) { state->close(); } container->files.reset(); }
    RootJobRecordOpen run(const RootJobRecordRequest& input, bool create, const storage::FileOperation& op) {
        try {
            const auto request = canonical(input); need(bool(container->files), Error::closed);
            if (auto prior = active.lock()) { if (prior->valid.load()) { throw Failure{Error::busy}; } prior->close(); }
            alive(op); io(container->files->check_root()); const auto parent = container->files->root_identity(); io(parent);
            const auto directory = "job-" + request.scope.reservation_id;
            auto names = layout(*container->files, maximum);
            need(create ? !names.contains(directory) : names.contains(directory), create ? Error::conflict : Error::recovery_required);
            if (create) { need(names.size() < maximum + 1, Error::capacity); }
            alive(op);
            auto opened = container->files->open_root(directory, create ? platform::FileRootMode::create : platform::FileRootMode::existing); io(opened);
            need(bool(opened.files), Error::unsupported); alive(op); auto child = std::move(opened.files); Manifest manifest; std::string raw;
            if (create) {
                manifest.request = request; manifest.container = parent.identity;
                const std::array first{platform::FileAllocation{"manifest.json", manifest_limit}};
                auto reserved = child->reserve_records(first, floor, work(op)); io(reserved); need(bool(reserved.files), Error::unsupported);
                manifest.inventory = reserved.files->inventory(); need(manifest.inventory.records.size() == 1);
                for (std::size_t begin = 0; begin < request.records.size(); begin += allocation_batch) {
                    std::vector<platform::FileAllocation> group;
                    for (std::size_t i = begin; i < std::min(begin + allocation_batch, request.records.size()); ++i) {
                        group.push_back({physical(i), request.records[i].maximum_payload_bytes + root_job_record_header_bytes});
                    }
                    auto allocation = child->reserve_records(group, floor, work(op)); io(allocation); need(bool(allocation.files), Error::unsupported);
                    const auto& inventory = allocation.files->inventory(); need(inventory.root == manifest.inventory.root && inventory.owner_lock == manifest.inventory.owner_lock);
                    manifest.inventory.records.insert(manifest.inventory.records.end(), inventory.records.begin(), inventory.records.end());
                }
                raw = encode(manifest); io(reserved.files->write_record("manifest.json", {raw.data(), raw.size()}, work(op)));
            } else {
                const auto loaded = child->read("manifest.json", manifest_limit); io(loaded); raw = loaded.bytes; manifest = decode(raw);
                need(manifest.request == request && manifest.container == parent.identity, Error::conflict);
            }
            names.insert(directory);
            auto state = std::make_shared<RootRecordState>(std::move(manifest), std::move(raw), floor, maximum, std::move(names), container, std::move(child));
            state->header(op); for (std::size_t i = 0; i < request.records.size(); ++i) { (void)state->record(i, op); }
            state->header(op); alive(op); active = state;
            return {{}, std::shared_ptr<RootJobRecordSession>(new RootJobRecordSession(std::move(state)))};
        } catch (Failure f) { return {failure(f), {}}; }
        catch (...) { return {{Error::recovery_required, FileError::io}, {}}; }
    }
};
}
RootJobRecordSession::RootJobRecordSession(std::shared_ptr<detail::RootRecordState> state) : state_(std::move(state)) {}
bool RootJobRecordSession::valid() const noexcept { return state_->valid.load(); }
const RootJobRecordRequest& RootJobRecordSession::request() const noexcept { return state_->manifest.request; }
const platform::RecordReservationInventory& RootJobRecordSession::inventory() const noexcept { return state_->manifest.inventory; }
RootJobRecordResult RootJobRecordSession::check(storage::FileOperation op) {
    try { state_->header(op); for (std::size_t i = 0; i < request().records.size(); ++i) { (void)state_->record(i, op); } state_->header(op); return {}; }
    catch (Failure f) { state_->valid.store(false); return failure(f); }
    catch (...) { state_->valid.store(false); return {Error::recovery_required, FileError::io}; }
}
RootJobRecordRead RootJobRecordSession::read(std::string_view key, storage::FileOperation op) {
    try { const auto i = state_->index(key); state_->header(op); auto out = state_->record(i, op, false); state_->header(op); return out; }
    catch (Failure f) { if (f.error != Error::invalid_request) { state_->valid.store(false); } return {failure(f), RootJobRecordState::unused_bytes, {}}; }
    catch (...) { state_->valid.store(false); return {{Error::recovery_required, FileError::io}, RootJobRecordState::unused_bytes, {}}; }
}
RootJobRecordSnapshot RootJobRecordSession::capture(std::size_t maximum, storage::FileOperation op) {
    try {
        need(maximum && maximum <= 1024U * 1024U, Error::invalid_request);
        std::uint64_t total{};
        for (const auto& row : request().records) {
            need(row.maximum_payload_bytes <= maximum - total, Error::invalid_request);
            total += row.maximum_payload_bytes;
        }
        state_->header(op); RootJobRecordSnapshot out; out.records.reserve(request().records.size());
        for (std::size_t i = 0; i < request().records.size(); ++i) { out.records.push_back(state_->record(i, op, false)); }
        state_->header(op); alive(op); return out;
    } catch (Failure f) {
        if (f.error != Error::invalid_request) { state_->valid.store(false); }
        return {failure(f), {}};
    } catch (...) { state_->valid.store(false); return {{Error::recovery_required, FileError::io}, {}}; }
}
RootJobRecordResult RootJobRecordSession::put(std::string_view key, std::string_view payload, storage::FileOperation op) {
    try {
        const auto i = state_->index(key); need(!payload.empty() && payload.size() <= request().records[i].maximum_payload_bytes, Error::invalid_request);
        state_->header(op); const auto current = state_->record(i, op, false);
        const auto bytes = envelope(i, payload, state_->manifest_sha); const auto& row = inventory().records[i + 1];
        if (current.state == RootJobRecordState::complete_bytes) {
            need(current.payload == payload, Error::conflict);
            const std::array allocation{platform::FileAllocation{row.path, bytes.size()}};
            auto confirmation = state_->files->confirm_existing_files(allocation, state_->floor, work(op)); io(confirmation); need(bool(confirmation.files), Error::unsupported);
            io(confirmation.files->finish(work(op))); io(state_->files->sync_directory(""));
        } else {
            const platform::RecordReservationInventory subset{inventory().root, inventory().owner_lock, {row}};
            auto resumed = state_->files->open_unused_records(subset, state_->floor, work(op)); io(resumed); need(bool(resumed.files), Error::unsupported);
            io(resumed.files->write_record(row.path, {bytes.data(), bytes.size()}, work(op)));
        }
        io(state_->files->verify_reserved_record(inventory(), row.path, row.path, {bytes.data(), bytes.size()}, work(op)));
        state_->hashes[i] = digest(bytes); state_->header(op); alive(op); return {};
    } catch (Failure f) { if (f.error != Error::invalid_request) { state_->valid.store(false); } return failure(f); }
    catch (...) { state_->valid.store(false); return {Error::recovery_required, FileError::io}; }
}
RootJobRecordStore::RootJobRecordStore(std::unique_ptr<platform::DurableFiles> fs, std::size_t count, std::uint64_t floor)
    : owner_(std::make_unique<detail::RootRecordOwner>(std::move(fs), count, floor)) {}
RootJobRecordStore::~RootJobRecordStore() { stop(); }
RootJobRecordOpen RootJobRecordStore::create(const RootJobRecordRequest& request, storage::FileOperation op) { return owner_->run(request, true, op); }
RootJobRecordOpen RootJobRecordStore::open(const RootJobRecordRequest& request, storage::FileOperation op) { return owner_->run(request, false, op); }
void RootJobRecordStore::stop() noexcept { owner_->stop(); }
}
