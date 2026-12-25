#pragma once
#include "boot_effect_record.hpp"
#include <sbk_edge/platform/linux/elf_notes.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::root_journal_readers {
using Json = nlohmann::json;
inline constexpr std::uint32_t note_type = 0x53424b52;
inline constexpr std::uint32_t install_note_type = 0x53424b47;
inline constexpr std::uint32_t dispatch_capacity_note_type = 0x53424b44;
inline constexpr char dispatch_capacity_text[] = "sbk.edge.qemu.dispatch-capacity:1";
inline constexpr std::uint32_t fixed_health_note_type = 0x53424b48;
inline constexpr char fixed_health_text[] = "sbk.edge.qemu.fixed-health:3";
inline constexpr std::uint32_t lineage_checkpoint_note_type = 0x53424b4c;
inline constexpr char lineage_checkpoint_v1_text[] = "sbk.edge.qemu.lineage-checkpoint:1";
inline constexpr char lineage_checkpoint_text[] = "sbk.edge.qemu.lineage-checkpoint:2";
inline constexpr char lineage_checkpoint_v3_text[] = "sbk.edge.qemu.lineage-checkpoint:3";
inline constexpr std::uint32_t health_window_note_type = 0x53424b57;
inline constexpr char health_window_text[] = "sbk.edge.native-health-window:1;sbk.edge.qemu.health-checkpoint:1";
inline constexpr std::size_t max_declaration_bytes = 4096, max_note_bytes = platform::linux::elf64_max_note_bytes;
inline constexpr std::array<std::string_view, 6> formats{
    "sbk.edge.native-health-admission", "sbk.edge.nor-guard-lab-intent", "sbk.edge.nor-guard-lab-receipt",
    "sbk.edge.native-health-gc", "sbk.edge.nor-guard-lab-no-effect", "uboot_signed_install"};
inline constexpr std::array<std::string_view, 2> install_model_formats{
    "sbk.edge.qemu.install-intent", "sbk.edge.qemu.install-receipt"};
inline constexpr std::array<std::string_view, 4> guarded_install_formats{
    install_model_formats[0], install_model_formats[1], "sbk.edge.qemu.disarm-intent", "sbk.edge.qemu.disarm-receipt"};
inline constexpr std::array<std::string_view, 6> activation_install_formats{
    guarded_install_formats[0], guarded_install_formats[1], guarded_install_formats[2], guarded_install_formats[3],
    "sbk.edge.qemu.activation-intent", "sbk.edge.qemu.activation-receipt"};
inline constexpr std::array<std::string_view, 7> last_good_install_formats{
    activation_install_formats[0], activation_install_formats[1], activation_install_formats[2], activation_install_formats[3],
    activation_install_formats[4], activation_install_formats[5], "sbk.edge.qemu.last-good"};
inline constexpr std::array<std::string_view, 8> health_plan_install_formats{
    last_good_install_formats[0], last_good_install_formats[1], last_good_install_formats[2], last_good_install_formats[3],
    last_good_install_formats[4], last_good_install_formats[5], last_good_install_formats[6], "sbk.edge.qemu.health-plan"};
inline constexpr std::array<std::string_view, 9> install_formats{
    health_plan_install_formats[0], health_plan_install_formats[1], health_plan_install_formats[2], health_plan_install_formats[3],
    health_plan_install_formats[4], health_plan_install_formats[5], health_plan_install_formats[6], health_plan_install_formats[7],
    "sbk.edge.qemu.fallback-observation"};
inline constexpr std::string_view install_support_format = "sbk.edge.qemu.install-journal-support";
#if defined(SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2)
inline constexpr unsigned activation_protocol=2;
#else
inline constexpr unsigned activation_protocol=1;
#endif
inline constexpr char install_support_text[] = R"({"format":"sbk.edge.qemu.install-journal-support","version":6,"family":"sbk.edge.qemu.nor-journal","formats":[
{"id":"sbk.edge.qemu.install-intent","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.qemu.install-receipt","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.qemu.disarm-intent","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.qemu.disarm-receipt","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
)"
#if defined(SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2)
R"({"id":"sbk.edge.qemu.activation-intent","read":{"min":1,"max":2},"write":{"min":1,"max":2}},
)"
#else
R"({"id":"sbk.edge.qemu.activation-intent","read":{"min":1,"max":2},"write":{"min":1,"max":1}},
)"
#endif
R"({"id":"sbk.edge.qemu.activation-receipt","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.qemu.last-good","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.qemu.health-plan","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.qemu.fallback-observation","read":{"min":1,"max":1},"write":{"min":1,"max":1}}]})";
// Private NOR LAB family. A declaration is not signature/native-file proof.
inline constexpr char support_text[] = R"({"format":"sbk.edge.qemu.root-journal-support","version":1,"family":"sbk.edge.qemu.nor-journal","formats":[
{"id":"sbk.edge.native-health-admission","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.nor-guard-lab-intent","read":{"min":2,"max":5},"write":{"min":2,"max":5}},
{"id":"sbk.edge.nor-guard-lab-receipt","read":{"min":2,"max":5},"write":{"min":2,"max":5}},
)"
#if defined(SBK_EDGE_LAB_LIMITED_ROOT_READERS)
R"({"id":"sbk.edge.native-health-gc","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
)"
#else
R"({"id":"sbk.edge.native-health-gc","read":{"min":1,"max":2},"write":{"min":1,"max":2}},
)"
#endif
R"({"id":"sbk.edge.nor-guard-lab-no-effect","read":{"min":1,"max":2},"write":{"min":1,"max":2}},
{"id":"uboot_signed_install","read":{"min":1,"max":2},"write":{"min":1,"max":2}}]})";
struct Range { std::uint32_t minimum{}, maximum{}; bool operator==(const Range&) const = default; };
struct Format { Range read; std::optional<Range> write; };
template<std::size_t Size> struct Declaration { std::array<Format, Size> values; };
using Support = Declaration<formats.size()>;
using InstallSupport = Declaration<install_formats.size()>;
struct InstallFacts {
    std::array<std::optional<Range>, install_formats.size()> present{};
    bool guarded{}, pending{}, staging{};
};
struct Observed { std::string id; std::optional<Range> present; }; // nullopt is known absent, not unknown.
inline bool contains(Range read, Range value) { return read.minimum <= value.minimum && read.maximum >= value.maximum; }
inline bool valid(Range r) { return r.minimum >= 1 && r.minimum <= r.maximum && r.maximum <= 65535; }
enum class FormatId : std::size_t { admission, intent, receipt, gc, no_effect, install_receipt };
struct WriteRequirement { FormatId format; Range versions; };
inline constexpr std::array<WriteRequirement,5> native_health_writes{{
    {FormatId::admission,{1,1}},{FormatId::intent,{4,5}},{FormatId::receipt,{4,5}},
    {FormatId::gc,{1,2}},{FormatId::no_effect,{1,2}}}};
inline constexpr std::array<WriteRequirement,2> activation_writes{{{FormatId::intent,{3,3}},{FormatId::receipt,{3,3}}}};
inline bool permits_writes(const Support& support,std::span<const WriteRequirement> requested) {
    for (const auto& requirement:requested) {
        const auto index=static_cast<std::size_t>(requirement.format);
        if (index>=support.values.size() || !valid(requirement.versions)) { return false; }
        const auto& item=support.values[index];
        if (!valid(item.read) || !item.write || !valid(*item.write) || !contains(item.read,*item.write) || !contains(*item.write,requirement.versions)) { return false; }
    }
    return true;
}
template<std::size_t Size>
inline std::optional<Declaration<Size>> parse_declaration(std::string_view bytes, std::string_view format,
                                                         const std::array<std::string_view, Size>& ids,
                                                         unsigned version = 1) noexcept {
    try {
        namespace r = boot_effect_record;
        r::require(!bytes.empty() && bytes.size() <= max_declaration_bytes && bytes.find('\0') == bytes.npos && !bytes.starts_with("\xef\xbb\xbf"));
        std::vector<std::set<std::string>> keys; unsigned events{};
        const Json value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& key) {
            r::require(depth <= 4 && ++events <= 256);
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            else if (event == Json::parse_event_t::key) { r::require(!keys.empty() && keys.back().insert(key.get<std::string>()).second); }
            else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
            return true;
        });
        r::exact(value,{"format","version","family","formats"});
        r::require(value.at("format") == format && r::integer(value.at("version"),version) == version &&
                   value.at("family") == "sbk.edge.qemu.nor-journal");
        const auto& declarations = value.at("formats"); r::require(declarations.is_array() && declarations.size() == ids.size());
        Declaration<Size> result{}; std::set<std::string> seen;
        const auto range = [](const Json& x) {
            r::exact(x,{"min","max"}); Range out{static_cast<std::uint32_t>(r::integer(x.at("min"),65535)),static_cast<std::uint32_t>(r::integer(x.at("max"),65535))};
            r::require(valid(out)); return out;
        };
        for (const auto& item : declarations) {
            r::exact(item,{"id","read","write"}); const auto id = item.at("id").get<std::string>();
            const auto found = std::find(ids.begin(),ids.end(),id); r::require(found != ids.end() && seen.insert(id).second);
            auto& out = result.values[static_cast<std::size_t>(found-ids.begin())]; out.read = range(item.at("read"));
            if (!item.at("write").is_null()) { out.write = range(item.at("write")); r::require(contains(out.read,*out.write)); }
        }
        return result;
    } catch (...) { return {}; }
}
inline std::optional<Support> parse(std::string_view bytes) noexcept {
    return parse_declaration(bytes, "sbk.edge.qemu.root-journal-support", formats);
}
inline std::optional<InstallSupport> parse_install(std::string_view bytes) noexcept {
    return parse_declaration(bytes, install_support_format, install_formats, 6);
}
inline bool recognizes_install(std::string_view bytes) noexcept {
    return parse_install(bytes).has_value() || parse_declaration(bytes, install_support_format, health_plan_install_formats, 5).has_value() ||
           parse_declaration(bytes, install_support_format, last_good_install_formats, 4).has_value() ||
           parse_declaration(bytes, install_support_format, activation_install_formats, 3).has_value() ||
           parse_declaration(bytes, install_support_format, guarded_install_formats, 2).has_value() ||
           parse_declaration(bytes, install_support_format, install_model_formats).has_value();
}

// The active slot is retained as the rollback reader. The signed candidate
// replaces the other slot. Both must read every active or declared version.
// The native owner still has to bind this to the actual images and lease.
inline bool generation_readers_compatible(const std::optional<InstallSupport>& current,
                                          const std::optional<InstallSupport>& candidate,
                                          const std::optional<InstallFacts>& facts) {
    if (!current || !candidate || !facts || !facts->guarded) { return false; }
    const bool records_exist = facts->present.front().has_value();
    if (std::any_of(facts->present.begin(), facts->present.begin()+4, [&](const auto& present) {
            return present.has_value() != records_exist;
        }) || facts->present[4].has_value()!=facts->present[5].has_value() ||
        (facts->present[4] && !records_exist) || ((facts->present[6] || facts->present[7] || facts->present[8]) && !facts->present[5]) ||
        (facts->present[8] && !facts->present[6])) { return false; }
    constexpr Range writing{1, 1};
    for (std::size_t index = 0; index < install_formats.size(); ++index) {
        const auto& active = current->values[index];
        const auto& next = candidate->values[index];
        if (!valid(active.read) || !valid(next.read) || !active.write || !valid(*active.write) ||
            !contains(*active.write, writing) || !contains(active.read, *active.write) ||
            !contains(next.read, *active.write)) { return false; }
        if (next.write && (!valid(*next.write) || !contains(next.read, *next.write) ||
                           !contains(active.read, *next.write))) { return false; }
        const auto& present = facts->present[index];
        if (present && (!valid(*present) || !contains(active.read, *present) || !contains(next.read, *present))) { return false; }
    }
    return true;
}
inline bool declares_generation_writer(const std::optional<InstallSupport>& support) {
    if (!support) { return false; }
    return std::all_of(support->values.begin(),support->values.end(),[](const Format& format) {
        return valid(format.read) && format.write && valid(*format.write) && contains(format.read,*format.write) &&
               contains(*format.write,{1,1});
    });
}
inline bool permits_install_generation(const std::optional<InstallSupport>& current,
                                       const std::optional<InstallSupport>& candidate,
                                       const std::optional<InstallFacts>& facts) {
    return facts && !facts->pending && !facts->staging && declares_generation_writer(candidate) &&
           generation_readers_compatible(current, candidate, facts);
}
enum class Decision { unknown, compatible, incompatible };
enum class Reason { inventory, declaration, stored_version, writer_floor };
struct Issue { std::size_t side{}, format{}; Reason reason{}; };
struct Assessment { Decision decision{Decision::unknown}; std::vector<Issue> issues; };
// candidate/current/fallback metadata only. No filesystem/bundle authentication,
// migration, completeness of other owners, Root execution or install authority.
inline Assessment assess(const std::array<std::optional<Support>,3>& readers, std::span<const Observed> observed) noexcept {
    Assessment result;
    try {
        if (observed.size() != formats.size()) { return result; }
        std::array<std::optional<Range>,formats.size()> actual{}; std::set<std::string> seen;
        for (const auto& fact : observed) {
            const auto found = std::find(formats.begin(),formats.end(),fact.id);
            if (found == formats.end() || !seen.insert(fact.id).second || (fact.present && !valid(*fact.present))) { return result; }
            actual[static_cast<std::size_t>(found-formats.begin())] = fact.present;
        }
        result.decision = Decision::compatible;
        const auto issue = [&](std::size_t side,std::size_t index,Reason reason,Decision decision) {
            if (decision == Decision::incompatible || result.decision == Decision::compatible) { result.decision = decision; }
            if (result.issues.size() < 16) { result.issues.push_back({side,index,reason}); }
        };
        for (std::size_t side=0;side<readers.size();++side) {
            if (!readers[side]) { issue(side,0,Reason::declaration,Decision::unknown); continue; }
            for (std::size_t index=0;index<formats.size();++index) {
                const auto& support = readers[side]->values[index];
                if (!valid(support.read) || (support.write && (!valid(*support.write) || !contains(support.read,*support.write)))) { return {}; }
                if (actual[index] && !contains(support.read,*actual[index])) { issue(side,index,Reason::stored_version,Decision::incompatible); }
            }
        }
        for (std::size_t writer=0;writer<readers.size();++writer) {
            if (!readers[writer]) { continue; }
            for (std::size_t index=0;index<formats.size();++index) {
                const auto& version = readers[writer]->values[index].write;
                if (!version) { continue; }
                for (std::size_t side=0;side<readers.size();++side) {
                    if (readers[side] && !contains(readers[side]->values[index].read,*version)) { issue(side,index,Reason::writer_floor,Decision::incompatible); }
                }
            }
        }
        return result;
    } catch (...) { return {}; }
}

// Bounded ELF64 little-endian PT_NOTE parser. This inspects bytes, never executes
// a candidate. File/image/hash/ABI provenance must be supplied by its assembler.
struct ElfNotes {
    std::optional<std::string> base, install, dispatch_capacity, fixed_health, lineage_checkpoint, health_window;
};

template<class ReadAt>
inline std::optional<ElfNotes> elf_notes_read(std::uint64_t file_bytes, ReadAt&& read_at, bool include_install = true) noexcept {
    try {
        ElfNotes found;
        const bool valid = platform::linux::visit_elf64_notes(file_bytes, std::forward<ReadAt>(read_at),
            [&](std::uint32_t type, std::string_view name, std::string_view body) {
                const bool relevant = type == note_type || (include_install &&
                    (type == install_note_type || type == dispatch_capacity_note_type || type == fixed_health_note_type ||
                        type == lineage_checkpoint_note_type || type == health_window_note_type));
                if (!relevant || name != std::string_view("SBKEDGE\0", 8)) { return true; }
                auto& destination = type == note_type ? found.base : type == install_note_type ? found.install :
                    type == dispatch_capacity_note_type ? found.dispatch_capacity : type == fixed_health_note_type ?
                        found.fixed_health : type == lineage_checkpoint_note_type ? found.lineage_checkpoint : found.health_window;
                if (destination || body.empty() || body.size() > max_declaration_bytes) { return false; }
                destination = body;
                if (type == note_type) { return parse(*destination).has_value(); }
                if (type == install_note_type) { return recognizes_install(*destination); }
                return true;
            });
        if (!valid || !found.base) {
            return {};
        }
        return found;
    } catch (...) { return {}; }
}
template<class ReadAt>
inline std::optional<std::string> elf_note_read(std::uint64_t file_bytes, ReadAt&& read_at) noexcept {
    auto notes = elf_notes_read(file_bytes, std::forward<ReadAt>(read_at), false);
    return notes ? std::move(notes->base) : std::nullopt;
}
inline std::optional<std::string> elf_note(std::span<const unsigned char> bytes) noexcept {
    return elf_note_read(bytes.size(),[&](std::uint64_t at,std::span<unsigned char> out) {
        if (at > bytes.size() || out.size() > bytes.size()-static_cast<std::size_t>(at)) { return false; }
        std::copy_n(bytes.data()+static_cast<std::size_t>(at),out.size(),out.data()); return true;
    });
}
} // namespace sbk::edge::root_journal_readers
