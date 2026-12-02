#pragma once
#include "boot_effect_record.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::root_journal_readers {
using Json = nlohmann::json;
inline constexpr std::uint32_t note_type = 0x53424b52;
inline constexpr std::size_t max_declaration_bytes = 4096, max_program_headers = 128, max_note_bytes = 65536;
inline constexpr std::array<std::string_view, 6> formats{
    "sbk.edge.native-health-admission", "sbk.edge.nor-guard-lab-intent", "sbk.edge.nor-guard-lab-receipt",
    "sbk.edge.native-health-gc", "sbk.edge.nor-guard-lab-no-effect", "uboot_signed_install"};
// Private NOR LAB family. A declaration is not signature/native-file proof.
inline constexpr char support_text[] = R"({"format":"sbk.edge.qemu.root-journal-support","version":1,"family":"sbk.edge.qemu.nor-journal","formats":[
{"id":"sbk.edge.native-health-admission","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"sbk.edge.nor-guard-lab-intent","read":{"min":2,"max":4},"write":{"min":2,"max":4}},
{"id":"sbk.edge.nor-guard-lab-receipt","read":{"min":2,"max":4},"write":{"min":2,"max":4}},
)"
#if defined(SBK_EDGE_LAB_LIMITED_ROOT_READERS)
R"({"id":"sbk.edge.native-health-gc","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
)"
#else
R"({"id":"sbk.edge.native-health-gc","read":{"min":1,"max":2},"write":{"min":1,"max":2}},
)"
#endif
R"({"id":"sbk.edge.nor-guard-lab-no-effect","read":{"min":1,"max":1},"write":{"min":1,"max":1}},
{"id":"uboot_signed_install","read":{"min":1,"max":2},"write":{"min":1,"max":2}}]})";
struct Range { std::uint32_t minimum{}, maximum{}; bool operator==(const Range&) const = default; };
struct Format { Range read; std::optional<Range> write; };
struct Support { std::array<Format, formats.size()> values; };
struct Observed { std::string id; std::optional<Range> present; }; // nullopt is known absent, not unknown.
inline bool contains(Range read, Range value) { return read.minimum <= value.minimum && read.maximum >= value.maximum; }
inline bool valid(Range r) { return r.minimum >= 1 && r.minimum <= r.maximum && r.maximum <= 65535; }
enum class FormatId : std::size_t { admission, intent, receipt, gc, no_effect, install_receipt };
struct WriteRequirement { FormatId format; Range versions; };
inline constexpr std::array<WriteRequirement,5> native_health_writes{{
    {FormatId::admission,{1,1}},{FormatId::intent,{4,4}},{FormatId::receipt,{4,4}},
    {FormatId::gc,{1,2}},{FormatId::no_effect,{1,1}}}};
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
inline std::optional<Support> parse(std::string_view bytes) noexcept {
    try {
        namespace r = boot_effect_record;
        r::require(!bytes.empty() && bytes.size() <= max_declaration_bytes && bytes.find('\0') == bytes.npos && !bytes.starts_with("\xef\xbb\xbf"));
        std::vector<std::set<std::string>> keys; unsigned events{};
        const auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& key) {
            r::require(depth <= 4 && ++events <= 256);
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            else if (event == Json::parse_event_t::key) { r::require(!keys.empty() && keys.back().insert(key.get<std::string>()).second); }
            else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
            return true;
        });
        r::exact(value,{"format","version","family","formats"});
        r::require(value.at("format") == "sbk.edge.qemu.root-journal-support" && r::integer(value.at("version"),1) == 1 && value.at("family") == "sbk.edge.qemu.nor-journal");
        const auto& declarations = value.at("formats"); r::require(declarations.is_array() && declarations.size() == formats.size());
        Support result{}; std::set<std::string> seen;
        const auto range = [](const Json& x) {
            r::exact(x,{"min","max"}); Range out{static_cast<std::uint32_t>(r::integer(x.at("min"),65535)),static_cast<std::uint32_t>(r::integer(x.at("max"),65535))};
            r::require(valid(out)); return out;
        };
        for (const auto& item : declarations) {
            r::exact(item,{"id","read","write"}); const auto id = item.at("id").get<std::string>();
            const auto found = std::find(formats.begin(),formats.end(),id); r::require(found != formats.end() && seen.insert(id).second);
            auto& out = result.values[static_cast<std::size_t>(found-formats.begin())]; out.read = range(item.at("read"));
            if (!item.at("write").is_null()) { out.write = range(item.at("write")); r::require(contains(out.read,*out.write)); }
        }
        return result;
    } catch (...) { return {}; }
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
template<class ReadAt>
inline std::optional<std::string> elf_note_read(std::uint64_t file_bytes, ReadAt&& read_at) noexcept {
    try {
        const auto need = [](bool good) { boot_effect_record::require(good); };
        const auto read = [&](std::uint64_t at, std::size_t size) {
            need(at <= file_bytes && size <= file_bytes-at);
            std::vector<unsigned char> bytes(size); need(read_at(at,std::span<unsigned char>(bytes))); return bytes;
        };
        const auto u32 = [&](std::span<const unsigned char> bytes, std::size_t at) {
            need(at <= bytes.size() && bytes.size()-at >= 4); std::uint32_t value{};
            for (unsigned i=0;i<4;++i) { value |= static_cast<std::uint32_t>(bytes[at+i]) << (8U*i); } return value;
        };
        const auto u64 = [&](std::span<const unsigned char> bytes, std::size_t at) { return static_cast<std::uint64_t>(u32(bytes,at)) | (static_cast<std::uint64_t>(u32(bytes,at+4)) << 32U); };
        const auto bytes = read(0,64);
        need(bytes[0]==0x7f && bytes[1]=='E' && bytes[2]=='L' && bytes[3]=='F' && bytes[4]==2 && bytes[5]==1 && bytes[6]==1);
        const auto kind = static_cast<unsigned>(bytes[16]) | (static_cast<unsigned>(bytes[17]) << 8U);
        const auto machine = static_cast<unsigned>(bytes[18]) | (static_cast<unsigned>(bytes[19]) << 8U);
        need((kind==2 || kind==3) && (machine==62 || machine==183) && u32(bytes,20)==1 && bytes[52]==64 && bytes[53]==0 && bytes[54]==56 && bytes[55]==0);
        const std::size_t count = static_cast<std::size_t>(bytes[56]) | (static_cast<std::size_t>(bytes[57]) << 8U);
        const auto offset = u64(bytes,32); need(count >= 1 && count <= max_program_headers && offset >= 64 && offset%8 == 0);
        const auto headers = read(offset,count*56);
        std::optional<std::string> found; std::size_t total{};
        for (std::size_t i=0;i<count;++i) {
            const auto header = i*56; if (u32(headers,header)!=4) { continue; }
            const auto start = u64(headers,header+8), length = u64(headers,header+32);
            need(length <= max_note_bytes-total && start%4 == 0);
            total += static_cast<std::size_t>(length);
            const auto segment = read(start,static_cast<std::size_t>(length));
            std::size_t at{}; const auto end = segment.size();
            while (at < end) {
                need(end-at >= 12); const auto name_bytes = u32(segment,at), body_bytes = u32(segment,at+4), type = u32(segment,at+8);
                const std::uint64_t padded_name = (static_cast<std::uint64_t>(name_bytes)+3)&~UINT64_C(3);
                const std::uint64_t padded_body = (static_cast<std::uint64_t>(body_bytes)+3)&~UINT64_C(3);
                need(padded_name+padded_body <= end-at-12); const auto name = at+12, body = name+static_cast<std::size_t>(padded_name);
                if (name_bytes==8 && type==note_type && std::string_view(reinterpret_cast<const char*>(segment.data()+name),8)==std::string_view("SBKEDGE\0",8)) {
                    need(!found && body_bytes>0 && body_bytes<=max_declaration_bytes);
                    found = std::string(reinterpret_cast<const char*>(segment.data()+body),body_bytes); need(parse(*found).has_value());
                }
                at = body+static_cast<std::size_t>(padded_body);
            }
        }
        return found;
    } catch (...) { return {}; }
}
inline std::optional<std::string> elf_note(std::span<const unsigned char> bytes) noexcept {
    return elf_note_read(bytes.size(),[&](std::uint64_t at,std::span<unsigned char> out) {
        if (at > bytes.size() || out.size() > bytes.size()-static_cast<std::size_t>(at)) { return false; }
        std::copy_n(bytes.data()+static_cast<std::size_t>(at),out.size(),out.data()); return true;
    });
}
} // namespace sbk::edge::root_journal_readers
