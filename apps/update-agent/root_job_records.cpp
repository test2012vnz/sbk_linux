#include <sbk_edge/update/root_job_records.hpp>
#include <sbk_edge/storage/config_branch_abandonment.hpp>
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
constexpr std::string_view retiring_suffix = ".retiring";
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
std::set<std::string> layout(platform::DurableFiles& files, std::size_t maximum, platform::FileEntries* pinned=nullptr) {
    auto entries = files.list("", maximum + 1); io(entries);
    need(!entries.entries.empty() && entries.entries.size() <= maximum + 1);
    std::set<std::string> names, ids;
    for (const auto& row : entries.entries) {
        need(names.insert(row.name).second);
        auto base = std::string_view(row.name);
        if (base.ends_with(retiring_suffix)) { base.remove_suffix(retiring_suffix.size()); }
        need(row.name == "owner.lock" ? !row.directory && row.bytes == 0 :
            row.directory && base.starts_with("job-") && hex(base.substr(4), 32) && ids.emplace(base).second);
    }
    need(names.contains("owner.lock"));
    if (pinned) { *pinned=std::move(entries); }
    return names;
}
bool retirement_in_progress(const std::set<std::string>& names) {
    return std::ranges::any_of(names, [](const auto& entry) { return entry.ends_with(retiring_suffix); });
}
void verify_retirement_root(const platform::FileEntries& entries, platform::FileNodeId parent,
        const RootJobRecordRetentionBinding& expected) {
    const auto lock = std::ranges::find(entries.entries, "owner.lock", &platform::FileEntry::name);
    need(expected.container == parent && lock != entries.entries.end() && lock->identity == expected.container_lock);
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
    const bool read_only;
    std::weak_ptr<RootRecordContainer> container;
    std::unique_ptr<platform::DurableFiles> files;
    std::vector<std::optional<Digest>> hashes;
    std::atomic_bool valid{true};
    RootRecordState(Manifest m, std::string raw, std::uint64_t minimum, std::size_t maximum, std::set<std::string> names,
        std::shared_ptr<RootRecordContainer> parent, std::unique_ptr<platform::DurableFiles> child,bool retained=false)
        : manifest(std::move(m)), manifest_raw(std::move(raw)), manifest_sha(digest(manifest_raw)), floor(minimum),
          maximum_jobs(maximum), parent_names(std::move(names)), read_only(retained), container(parent),
          files(std::move(child)), hashes(manifest.request.records.size()) {}
    void close() noexcept { valid.store(false); files.reset(); }
    void header(const storage::FileOperation& op, RootJobRecordSpace policy = RootJobRecordSpace::preserve_floor) {
        need(valid.load(), Error::closed); const auto parent = container.lock(); need(parent && parent->files, Error::closed);
        alive(op); io(parent->files->check_root()); const auto id = parent->files->root_identity(); io(id); need(id.identity == manifest.container);
        need(layout(*parent->files, maximum_jobs) == parent_names);
        io(files->check_root()); io(files->verify_reserved_record(manifest.inventory, "manifest.json", "manifest.json", {manifest_raw.data(), manifest_raw.size()}, work(op)));
        if (!read_only && policy == RootJobRecordSpace::preserve_floor) {
            const auto space = files->space(); io(space); need(space.available_bytes >= floor, Error::capacity);
        }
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
    RootJobRecordRead record(std::size_t i, const storage::FileOperation& op, bool probe_unused = true,
        std::vector<platform::ReservedRecordIdentity>* pending_unused = nullptr, std::string* envelope_bytes = nullptr) {
        const auto& row = manifest.inventory.records[i + 1];
        auto raw = files->read(row.path, static_cast<std::size_t>(row.capacity_bytes));
        if (raw.error == FileError::limit) { throw Failure{Error::recovery_required, raw.error}; }
        io(raw); need(!raw.bytes.empty());
        const bool zero = raw.bytes.size() == row.capacity_bytes && std::all_of(raw.bytes.begin(), raw.bytes.end(), [](char c) { return c == '\0'; });
        if (zero) {
            need(!hashes[i]);
            if (probe_unused) {
                if (pending_unused) { pending_unused->push_back(row); }
                else {
                    const platform::RecordReservationInventory subset{manifest.inventory.root, manifest.inventory.owner_lock, {row}};
                    io(files->verify_unused_records(subset, work(op)));
                }
            } else { io(files->verify_reserved_record(manifest.inventory, row.path, row.path, {raw.bytes.data(), raw.bytes.size()}, work(op))); }
            return {{}, RootJobRecordState::unused_bytes, {}};
        }
        io(files->verify_reserved_record(manifest.inventory, row.path, row.path, {raw.bytes.data(), raw.bytes.size()}, work(op)));
        check_envelope(raw.bytes, i, manifest.request.records[i].maximum_payload_bytes, manifest_sha);
        const auto hash = digest(raw.bytes); need(!hashes[i] || *hashes[i] == hash); hashes[i] = hash;
        alive(op);
        auto payload = raw.bytes.substr(root_job_record_header_bytes);
        if (envelope_bytes) { *envelope_bytes = std::move(raw.bytes); }
        return {{}, RootJobRecordState::complete_bytes, std::move(payload)};
    }
    RootJobRecordRetentionBinding retention_binding(const platform::FileEntries& entries, const storage::FileOperation& op) {
        const auto lock=std::ranges::find(entries.entries,"owner.lock",&platform::FileEntry::name);
        const auto child=std::ranges::find(entries.entries,"job-"+manifest.request.scope.reservation_id,&platform::FileEntry::name);
        const auto& reserved=manifest.inventory;
        need(lock!=entries.entries.end() && lock->identity.inode && lock->identity.device==manifest.container.device &&
             child!=entries.entries.end() && child->identity==reserved.root);
        header(op,RootJobRecordSpace::reserved_only);
        platform::RecordReservationInventory unused{reserved.root, reserved.owner_lock, {}};
        for (std::size_t i = 0; i < manifest.request.records.size(); ++i) {
            (void)record(i, op, true, &unused.records);
        }
        if (!unused.records.empty()) { io(files->verify_unused_records(unused, work(op))); }
        header(op,RootJobRecordSpace::reserved_only);
        std::string records("sbk.edge.root-job-records-retention.v1\n");
        append_digest(records,manifest_sha);
        for (const auto& hash:hashes) {
            records.push_back(hash ? '\1' : '\0');
            if (hash) { append_digest(records,*hash); }
        }
        return {manifest.container,lock->identity,reserved.root,reserved.owner_lock,reserved.records.front().file,
            manifest_sha,digest(records)};
    }
};
struct RootRecordOwner {
    std::shared_ptr<RootRecordContainer> container;
    std::weak_ptr<RootRecordState> active;
    std::vector<std::weak_ptr<RootRecordState>> readers;
    std::size_t maximum;
    std::uint64_t floor;
    RootRecordOwner(std::unique_ptr<platform::DurableFiles> fs, std::size_t count, std::uint64_t bytes)
        : container(std::make_shared<RootRecordContainer>(RootRecordContainer{std::move(fs)})), maximum(count), floor(bytes) {
        if (!container->files || !maximum || maximum > 32) { throw std::invalid_argument("root_job_record_policy"); }
    }
    void stop() noexcept {
        if (auto state = active.lock()) { state->close(); }
        for (const auto& reader : readers) { if (auto state = reader.lock()) { state->close(); } }
        readers.clear();
        container->files.reset();
    }
    std::shared_ptr<RootRecordState> open_reader(const std::string& directory,const std::set<std::string>& names,
            const platform::FileNodeId& parent,const storage::FileOperation& op){
        alive(op);
        auto opened=container->files->open_root(directory,platform::FileRootMode::existing);io(opened);
        need(bool(opened.files),Error::unsupported);
        auto raw=opened.files->read("manifest.json",manifest_limit);io(raw);
        auto manifest=decode(raw.bytes);
        need(manifest.container==parent&&manifest.request.scope.reservation_id==std::string_view(directory).substr(4));
        auto state=std::make_shared<RootRecordState>(std::move(manifest),std::move(raw.bytes),floor,maximum,
            names,container,std::move(opened.files),true);
        state->header(op);
        return state;
    }
    RootJobRecordHistory retained(std::string_view current,const storage::FileOperation& op,
            std::span<const RootJobRecordRetirement> committed_retirements){
        try {
            need(current.empty()||hex(current,32),Error::invalid_request);
            need(bool(container->files),Error::closed);
            std::erase_if(readers,[](const auto& reader){return reader.expired();});
            need(readers.empty(),Error::busy);
            if(const auto writer=active.lock();writer&&writer->valid.load()){
                need(writer->manifest.request.scope.reservation_id==current,Error::busy);
            }
            alive(op);io(container->files->check_root());
            const auto parent=container->files->root_identity();io(parent);
            platform::FileEntries entries;
            const auto names=layout(*container->files,maximum,&entries);
            const auto omitted="job-"+std::string(current);
            RootJobRecordHistory result;
            for(const auto& entry:entries.entries){
                const auto& directory=entry.name;
                if(directory=="owner.lock"||directory==omitted){continue;}
                if (directory.ends_with(retiring_suffix)) {
                    const auto id=std::string_view(directory).substr(4,32);
                    const auto approved=std::ranges::find(committed_retirements,id,&RootJobRecordRetirement::reservation_id);
                    need(approved!=committed_retirements.end() && entry.identity==approved->binding.reservation);
                    verify_retirement_root(entries,parent.identity,approved->binding);
                    continue;
                }
                auto state=open_reader(directory,names,parent.identity,op);
                readers.emplace_back(state);
                result.sessions.emplace_back(new RootJobRecordSession(std::move(state)));
            }
            platform::FileEntries latest;
            need(layout(*container->files,maximum,&latest)==names &&
                std::ranges::is_permutation(entries.entries,latest.entries));
            alive(op);
            return result;
        }catch(Failure f){return {failure(f),{}};}
        catch(...){return {{Error::recovery_required,FileError::io},{}};}
    }
    RootJobRecordInventory inventory(const storage::FileOperation& op){
        try {
            need(bool(container->files),Error::closed);
            std::erase_if(readers,[](const auto& reader){return reader.expired();});
            need(active.expired()&&readers.empty(),Error::busy);
            alive(op);io(container->files->check_root());
            const auto parent=container->files->root_identity();io(parent);
            platform::FileEntries entries;
            const auto names=layout(*container->files,maximum,&entries);
            RootJobRecordInventory result{{},maximum,{}};
            for(const auto& directory:names){
                if(directory=="owner.lock"){continue;}
                RootJobRecordInventoryRow row{directory.substr(4,32),{},0};
                if (directory.ends_with(retiring_suffix)) {
                    row.retiring=true;
                    result.jobs.push_back(std::move(row));
                    continue;
                }
                try {
                    const auto state=open_reader(directory,names,parent.identity,op);
                    row.retention_binding=state->retention_binding(entries,op);
                    for(const auto& item:state->manifest.inventory.records){row.reserved_bytes+=item.capacity_bytes;}
                    row.scope=state->manifest.request.scope;
                }catch(Failure f){if(f.error==Error::cancelled){throw;}}
                 catch(const nlohmann::json::exception&){} // An interrupted manifest is still charged.
                result.jobs.push_back(std::move(row));
            }
            const auto current=container->files->root_identity();io(current);
            platform::FileEntries rechecked;
            need(current.identity==parent.identity&&layout(*container->files,maximum,&rechecked)==names &&
                std::ranges::is_permutation(entries.entries,rechecked.entries));alive(op);
            return result;
        }catch(Failure f){return {failure(f),maximum,{}};}
         catch(...){return {{Error::recovery_required,FileError::io},maximum,{}};}
    }
    RootJobRecordResult reclaim(const RootJobRecordRetirement& retirement, const storage::FileOperation& op) {
        try {
            need(hex(retirement.reservation_id,32),Error::invalid_request);
            need(bool(container->files),Error::closed);
            std::erase_if(readers,[](const auto& reader){return reader.expired();});
            need(active.expired() && readers.empty(),Error::busy);
            auto& fs=*container->files;
            const auto& expected=retirement.binding;
            const std::array identities{expected.container,expected.container_lock,expected.reservation,
                expected.reservation_lock,expected.manifest};
            std::set<std::uint64_t> inodes;
            for (const auto& identity:identities) {
                need(identity.device==expected.container.device && identity.inode && inodes.insert(identity.inode).second,
                    Error::invalid_request);
            }
            const auto original="job-"+retirement.reservation_id;
            const auto detached=original+std::string(retiring_suffix);
            const auto listing=[&](platform::FileEntries& entries) {
                alive(op);
                const auto parent=fs.root_identity();io(parent);
                const auto names=layout(fs,maximum,&entries);
                verify_retirement_root(entries,parent.identity,expected);
                return names;
            };
            platform::FileEntries entries;
            auto names=listing(entries);
            if (names.contains(original)) {
                const auto state=open_reader(original,names,expected.container,op);
                need(state->retention_binding(entries,op)==expected);
                alive(op);
                io(fs.publish_directory(original,detached));
                names=listing(entries);
                need(!names.contains(original) && names.contains(detached));
            }
            const auto moved=std::ranges::find(entries.entries,detached,&platform::FileEntry::name);
            if (moved==entries.entries.end()) {
                io(fs.sync_directory(""));
                return {};
            }
            need(moved->identity==expected.reservation);
            // Make the rename durable before removing any of the old files,
            // including when resuming immediately after the rename.
            io(fs.sync_directory(""));
            constexpr auto entry_limit=root_job_record_limit+2;
            auto remaining=fs.list(detached,entry_limit);io(remaining);
            const auto lock=std::ranges::find(remaining.entries,"owner.lock",&platform::FileEntry::name);
            const auto manifest_file=std::ranges::find(remaining.entries,"manifest.json",&platform::FileEntry::name);
            if (lock==remaining.entries.end()) {
                need(remaining.entries.empty());
            } else {
                need(!lock->directory && lock->bytes==0 && lock->identity==expected.reservation_lock);
                auto child=fs.open_root(detached,platform::FileRootMode::existing);io(child);
                need(bool(child.files),Error::unsupported);
                const auto root=child.files->root_identity();io(root);need(root.identity==expected.reservation);
                const auto locked=child.files->list("",entry_limit);io(locked);
                need(std::ranges::is_permutation(remaining.entries,locked.entries));
                if (manifest_file!=remaining.entries.end()) {
                    need(!manifest_file->directory && manifest_file->identity==expected.manifest);
                    const auto raw=child.files->read("manifest.json",manifest_limit);io(raw);
                    need(digest(raw.bytes)==expected.manifest_sha256);
                    const auto decoded=decode(raw.bytes);
                    need(decoded.container==expected.container && decoded.inventory.root==expected.reservation &&
                        decoded.inventory.owner_lock==expected.reservation_lock &&
                        decoded.inventory.records.front().file==expected.manifest &&
                        decoded.request.scope.reservation_id==retirement.reservation_id);
                    for (const auto& entry:remaining.entries) {
                        if (entry.name=="owner.lock") { continue; }
                        const auto record=std::ranges::find(decoded.inventory.records,entry.name,&platform::ReservedRecordIdentity::path);
                        need(!entry.directory && record!=decoded.inventory.records.end() && entry.identity==record->file);
                    }
                    for (const auto& entry:remaining.entries) {
                        if (entry.name=="owner.lock" || entry.name=="manifest.json") { continue; }
                        alive(op);
                        io(child.files->remove_file(entry.name));
                    }
                    io(child.files->sync_directory(""));
                    alive(op);
                    io(child.files->remove_file("manifest.json"));
                } else { need(remaining.entries.size()==1); }
                io(child.files->sync_directory(""));
                alive(op);
                io(fs.remove_file(detached+"/owner.lock"));
            }
            // The child lock has gone. Recheck the original directory identity
            // and sync it through the locked parent before removing the name.
            const auto latest=listing(entries);
            const auto final=std::ranges::find(entries.entries,detached,&platform::FileEntry::name);
            need(!latest.contains(original) && final!=entries.entries.end() && final->identity==expected.reservation);
            io(fs.sync_directory(detached));
            alive(op);
            io(fs.remove_directory(detached));
            io(fs.sync_directory(""));
            const auto finished=listing(entries);
            need(!finished.contains(original) && !finished.contains(detached));
            return {};
        } catch (Failure f) { return failure(f); }
        catch (...) { return {Error::recovery_required,FileError::io}; }
    }
    RootJobRecordResult probe(std::string_view id,const storage::FileOperation& op){
        try {
            need(hex(id,32),Error::invalid_request);
            need(bool(container->files),Error::closed);
            alive(op);io(container->files->check_root());
            const auto names=layout(*container->files,maximum);
            alive(op);
            need(!retirement_in_progress(names));
            if(names.contains("job-"+std::string(id))){return {Error::conflict};}
            return names.size()-1>=maximum?RootJobRecordResult{Error::capacity}:RootJobRecordResult{};
        }catch(Failure f){return failure(f);}
         catch(...){return {Error::recovery_required,FileError::io};}
    }
    RootJobRecordOpen run(const RootJobRecordRequest& input, bool create, const storage::FileOperation& op, RootJobRecordSpace policy) {
        try {
            const auto request = canonical(input); need(bool(container->files), Error::closed);
            if (auto prior = active.lock()) { if (prior->valid.load()) { throw Failure{Error::busy}; } prior->close(); }
            std::erase_if(readers,[](const auto& reader){return reader.expired();});
            need(!create||readers.empty(),Error::busy);
            alive(op); io(container->files->check_root()); const auto parent = container->files->root_identity(); io(parent);
            const auto directory = "job-" + request.scope.reservation_id;
            auto names = layout(*container->files, maximum);
            need(create ? !names.contains(directory) : names.contains(directory), create ? Error::conflict : Error::recovery_required);
            if (create) {
                need(!retirement_in_progress(names));
                need(names.size() < maximum + 1, Error::capacity);
            }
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
            state->header(op, policy); for (std::size_t i = 0; i < request.records.size(); ++i) { (void)state->record(i, op); }
            state->header(op, policy); alive(op); active = state;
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
    try {
        state_->header(op);
        platform::RecordReservationInventory unused{inventory().root, inventory().owner_lock, {}};
        for (std::size_t i = 0; i < request().records.size(); ++i) { (void)state_->record(i, op, true, &unused.records); }
        if (!unused.records.empty()) { io(state_->files->verify_unused_records(unused, work(op))); }
        state_->header(op); return {};
    }
    catch (Failure f) { state_->valid.store(false); return failure(f); }
    catch (...) { state_->valid.store(false); return {Error::recovery_required, FileError::io}; }
}
RootJobRecordRead RootJobRecordSession::read(std::string_view key, storage::FileOperation op) {
    try { const auto i = state_->index(key); state_->header(op); auto out = state_->record(i, op, false); state_->header(op); return out; }
    catch (Failure f) { if (f.error != Error::invalid_request) { state_->valid.store(false); } return {failure(f), RootJobRecordState::unused_bytes, {}}; }
    catch (...) { state_->valid.store(false); return {{Error::recovery_required, FileError::io}, RootJobRecordState::unused_bytes, {}}; }
}
RootJobRecordSnapshot RootJobRecordSession::capture(std::size_t maximum, storage::FileOperation op, RootJobRecordCapture mode,
    RootJobRecordSpace policy) {
    return capture_impl(maximum, op, mode, policy, nullptr);
}
RootJobRecordSnapshot RootJobRecordSession::capture_impl(std::size_t maximum, storage::FileOperation op,
    RootJobRecordCapture mode, RootJobRecordSpace policy, std::vector<std::string>* envelopes) {
    try {
        need(maximum && maximum <= 1024U * 1024U, Error::invalid_request);
        std::uint64_t total{};
        for (const auto& row : request().records) {
            need(row.maximum_payload_bytes <= maximum - total, Error::invalid_request);
            total += row.maximum_payload_bytes;
        }
        state_->header(op, policy); RootJobRecordSnapshot out; out.records.reserve(request().records.size());
        if (envelopes) { envelopes->resize(request().records.size()); }
        platform::RecordReservationInventory unused{inventory().root, inventory().owner_lock, {}};
        for (std::size_t i = 0; i < request().records.size(); ++i) {
            out.records.push_back(state_->record(i, op, mode == RootJobRecordCapture::verify_unused_extents,
                &unused.records, envelopes ? &(*envelopes)[i] : nullptr));
        }
        // The pending zero rows are private until every original inode, byte
        // and extent has passed the strict read-only verifier as one batch.
        if (!unused.records.empty()) { io(state_->files->verify_unused_records(unused, work(op))); }
        state_->header(op, policy); alive(op); return out;
    } catch (Failure f) {
        if (f.error != Error::invalid_request) { state_->valid.store(false); }
        return {failure(f), {}};
    } catch (...) { state_->valid.store(false); return {{Error::recovery_required, FileError::io}, {}}; }
}
RootJobRecordCapturePin::RootJobRecordCapturePin(std::weak_ptr<detail::RootRecordState> owner,
    RootJobRecordSpace space, RootJobRecordSnapshot snapshot, std::vector<std::string> envelopes)
    : owner_(std::move(owner)), space_(space), snapshot_(std::move(snapshot)), envelopes_(std::move(envelopes)) {}

RootJobRecordPinnedCapture RootJobRecordSession::pin_capture(std::size_t maximum, storage::FileOperation op,
    RootJobRecordSpace policy) {
    std::vector<std::string> envelopes;
    auto snapshot = capture_impl(maximum, op, RootJobRecordCapture::verify_unused_extents, policy, &envelopes);
    if (!snapshot.ok()) { return {{snapshot.error, snapshot.file_error}, {}}; }
    try {
        return {{}, std::shared_ptr<const RootJobRecordCapturePin>(
            new RootJobRecordCapturePin(state_, policy, std::move(snapshot), std::move(envelopes)))};
    } catch (...) { state_->valid.store(false); return {{Error::recovery_required, FileError::io}, {}}; }
}

RootJobRecordResult RootJobRecordSession::verify_capture(const RootJobRecordCapturePin& pin, storage::FileOperation op) {
    if (pin.owner_.lock() != state_) { return {Error::invalid_request}; }
    try {
        state_->header(op, pin.space_);
        platform::RecordReservationInventory unused{inventory().root, inventory().owner_lock, {}};
        for (std::size_t i = 0; i < pin.envelopes_.size(); ++i) {
            const auto& row = inventory().records[i + 1];
            const auto& bytes = pin.envelopes_[i];
            need(state_->hashes[i].has_value() == !bytes.empty());
            if (bytes.empty()) { unused.records.push_back(row); }
            else { io(state_->files->verify_reserved_record(inventory(), row.path, row.path, bytes, work(op))); }
        }
        if (!unused.records.empty()) { io(state_->files->verify_unused_records(unused, work(op))); }
        state_->header(op, pin.space_);
        alive(op);
        return {};
    } catch (Failure f) { state_->valid.store(false); return failure(f); }
    catch (...) { state_->valid.store(false); return {Error::recovery_required, FileError::io}; }
}
RootJobRecordRetentionResult RootJobRecordSession::inspect_retention_binding(storage::FileOperation op) {
    try {
        state_->header(op,RootJobRecordSpace::reserved_only);
        const auto parent=state_->container.lock();
        need(parent && parent->files,Error::closed);
        platform::FileEntries before,after;
        need(layout(*parent->files,state_->maximum_jobs,&before)==state_->parent_names);
        auto binding=state_->retention_binding(before,op);
        need(layout(*parent->files,state_->maximum_jobs,&after)==state_->parent_names &&
            std::ranges::is_permutation(before.entries,after.entries));
        alive(op);return {{},std::move(binding)};
    }catch(Failure f){return {failure(f),{}};}
    catch(...){return {{Error::recovery_required,FileError::io},{}};}
}
RootJobRecordResult RootJobRecordSession::put(std::string_view key, std::string_view payload, storage::FileOperation op,
    RootJobRecordSpace policy) {
    try {
        need(!state_->read_only,Error::invalid_request);
        const auto i = state_->index(key); need(!payload.empty() && payload.size() <= request().records[i].maximum_payload_bytes, Error::invalid_request);
        state_->header(op, policy); const auto current = state_->record(i, op, false);
        const auto floor = policy == RootJobRecordSpace::preserve_floor ? state_->floor : 0U;
        const auto bytes = envelope(i, payload, state_->manifest_sha); const auto& row = inventory().records[i + 1];
        if (current.state == RootJobRecordState::complete_bytes) {
            need(current.payload == payload, Error::conflict);
            const std::array allocation{platform::FileAllocation{row.path, bytes.size()}};
            auto confirmation = state_->files->confirm_existing_files(allocation, floor, work(op)); io(confirmation); need(bool(confirmation.files), Error::unsupported);
            io(confirmation.files->finish(work(op))); io(state_->files->sync_directory(""));
        } else {
            const platform::RecordReservationInventory subset{inventory().root, inventory().owner_lock, {row}};
            auto resumed = state_->files->open_unused_records(subset, floor, work(op)); io(resumed); need(bool(resumed.files), Error::unsupported);
            io(resumed.files->write_record(row.path, {bytes.data(), bytes.size()}, work(op)));
        }
        io(state_->files->verify_reserved_record(inventory(), row.path, row.path, {bytes.data(), bytes.size()}, work(op)));
        state_->hashes[i] = digest(bytes); state_->header(op, policy); alive(op); return {};
    } catch (Failure f) { if (f.error != Error::invalid_request) { state_->valid.store(false); } return failure(f); }
    catch (...) { state_->valid.store(false); return {Error::recovery_required, FileError::io}; }
}
RootJobRecordStore::RootJobRecordStore(std::unique_ptr<platform::DurableFiles> fs, std::size_t count, std::uint64_t floor,
    std::shared_ptr<storage::BranchAbandonmentIndex> abandonment)
    : abandonment_(std::move(abandonment)),owner_(std::make_unique<detail::RootRecordOwner>(std::move(fs), count, floor)) {}
RootJobRecordStore::~RootJobRecordStore() { stop(); }
RootJobRecordOpen RootJobRecordStore::create(const RootJobRecordRequest& request, storage::FileOperation op) {
    if(abandonment_&&abandonment_->admit(request.scope.installation_operation,request.scope.job_id,{},op)!=storage::StoreOutcome::loaded){
        return {{RootJobRecordError::conflict},{}};
    }
    return owner_->run(request, true, op, RootJobRecordSpace::preserve_floor);
}
RootJobRecordOpen RootJobRecordStore::open(const RootJobRecordRequest& request, storage::FileOperation op, RootJobRecordSpace policy) {
    if(abandonment_&&abandonment_->admit(request.scope.installation_operation,request.scope.job_id,{},op)!=storage::StoreOutcome::loaded){
        return {{RootJobRecordError::conflict},{}};
    }
    return owner_->run(request, false, op, policy);
}
RootJobRecordHistory RootJobRecordStore::open_retained(std::string_view current,storage::FileOperation op,
        std::span<const RootJobRecordRetirement> committed_retirements) {
    return owner_->retained(current,op,committed_retirements);
}
RootJobRecordInventory RootJobRecordStore::inspect_inventory(storage::FileOperation op) {
    return owner_->inventory(op);
}
RootJobRecordResult RootJobRecordStore::probe_reservation(std::string_view id,storage::FileOperation op) {
    return owner_->probe(id,op);
}
RootJobRecordResult RootJobRecordStore::reclaim_retired(const RootJobRecordRetirement& retirement,storage::FileOperation op) {
    return owner_->reclaim(retirement,op);
}
void RootJobRecordStore::stop() noexcept { owner_->stop(); }
}
