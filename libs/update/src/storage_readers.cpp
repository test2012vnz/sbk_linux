#include <sbk_edge/update/storage_readers.hpp>
#include <algorithm>
#include <cstddef>
#include <set>
#include <string_view>
#include <utility>

namespace sbk::edge::update {
namespace {
bool id(std::string_view value) {
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !value.empty() && value.size() <= 64 && alpha(value.front()) && std::all_of(value.begin(), value.end(),
        [&](char c) { return alpha(c) || c == '.' || c == '_' || c == '-'; });
}
bool version(std::uint32_t value) { return value > 0 && value <= 65535; }
bool contains(SchemaRange range, std::uint32_t value) { return range.minimum <= value && value <= range.maximum; }
bool valid(std::span<const std::string> required, std::span<const OwnerStorageRequirement> observed,
    std::span<const StartupConfigRequirement> startup) {
    if (required.empty() || required.size() > 16 || observed.size() != required.size() || startup.empty() || startup.size() > 32) { return false; }
    std::set<std::string_view> expected, seen;
    for (const auto& owner : required) { if (!id(owner) || !expected.insert(owner).second) { return false; } }
    for (const auto& owner : observed) {
        if (!expected.contains(owner.owner) || !seen.insert(owner.owner).second || !id(owner.component) || !id(owner.schema_id) || !version(owner.schema) || owner.formats.empty() || owner.formats.size() > 16) { return false; }
        std::set<std::string_view> formats;
        for (const auto& format : owner.formats) {
            if (!id(format.id) || !formats.insert(format.id).second) { return false; }
            if (format.known_absent) { if (format.version || format.observed_range) { return false; } }
            else if (format.observed_range) {
                if (format.version || !version(format.observed_range->minimum) || !version(format.observed_range->maximum) ||
                    format.observed_range->minimum > format.observed_range->maximum) { return false; }
            } else if (!version(format.version)) { return false; }
        }
    }
    std::set<std::pair<std::string_view, std::string_view>> configurations;
    for (const auto& item : startup) {
        if (!id(item.component) || !id(item.schema_id) || !version(item.version) || !configurations.emplace(item.component, item.schema_id).second) { return false; }
    }
    return true;
}
const StorageFormatSupport* find_format(const OwnerStorageSupport& owner, std::string_view name) {
    const auto found = std::find_if(owner.formats.begin(), owner.formats.end(), [&](const auto& f) { return f.id == name; });
    return found == owner.formats.end() ? nullptr : &*found;
}
}
StorageReaderReport assess_storage_readers(const ReleaseDocument& candidate, const ReleaseDocument& current,
    const ReleaseDocument& fallback, std::span<const std::string> required, std::span<const OwnerStorageRequirement> observed,
    std::span<const StartupConfigRequirement> startup) noexcept {
    using Decision = StorageReaderDecision; using Reason = StorageReaderReason;
    StorageReaderReport report; report.manifests = {candidate.sha256(), current.sha256(), fallback.sha256()};
    try {
        const auto issue = [&](std::size_t side, Decision decision, Reason reason, std::string_view owner = {}, std::string_view format = {}) {
            if (decision == Decision::incompatible || report.decision != Decision::incompatible) { report.decision = decision; }
            if (report.issues.size() < 16) { report.issues.push_back({static_cast<StorageReaderSide>(side), reason, std::string(owner), std::string(format)}); }
        };
        if (!valid(required, observed, startup)) { issue(0, Decision::unknown, Reason::invalid_requirements); return report; }
        report.decision = Decision::shared_compatible;
        const std::array<const ReleaseManifest*, 3> manifests{&candidate.manifest(), &current.manifest(), &fallback.manifest()};
        for (std::size_t side = 0; side < manifests.size(); ++side) {
            const auto& m = *manifests[side];
            if (m.minimum_reader_minor > release_manifest_reader_minor) { issue(side, Decision::unknown, Reason::reader_version); }
            if (!m.required_extensions.empty()) { issue(side, Decision::unknown, Reason::unsupported_extension); }
            if (!m.storage_support) { issue(side, Decision::unknown, Reason::missing_declaration); continue; }
            if (m.owners.size() != required.size() || std::any_of(m.owners.begin(), m.owners.end(), [&](const auto& o) {
                return std::find(required.begin(), required.end(), o.id) == required.end(); })) { issue(side, Decision::unknown, Reason::missing_owner); }
        }
        for (const auto& fact : observed) {
            std::array<const OwnerStorageSupport*, 3> declarations{};
            std::array<const ReleaseDataOwner*, 3> data_owners{};
            bool branch_unknown{};
            for (std::size_t side = 0; side < manifests.size(); ++side) {
                const auto& m = *manifests[side]; if (!m.storage_support) { continue; }
                const auto found = std::find_if(m.storage_support->owners.begin(), m.storage_support->owners.end(), [&](const auto& o) { return o.owner == fact.owner; });
                if (found == m.storage_support->owners.end()) { issue(side, Decision::unknown, Reason::missing_owner, fact.owner); continue; }
                if (found->component != fact.component) { issue(side, Decision::incompatible, Reason::owner_component, fact.owner); continue; }
                declarations[side] = &*found;
                const auto data = std::find_if(m.owners.begin(), m.owners.end(), [&](const auto& o) { return o.id == fact.owner; });
                if (data != m.owners.end() && data->schema_id != fact.schema_id) { issue(side, Decision::incompatible, Reason::owner_schema, fact.owner); }
                if (data == m.owners.end() || data->rollback != DataRollbackMode::shared_compatible) {
                    issue(side, Decision::unknown, Reason::branch_proof_required, fact.owner); branch_unknown = true;
                }
                if (data != m.owners.end()) { data_owners[side] = &*data; }
            }
            // A COW declaration does not prove which physical branch each side
            // will read. Do not apply shared-branch range comparisons to it.
            if (branch_unknown) { continue; }
            for (std::size_t side = 0; side < declarations.size(); ++side) {
                const auto* owner = declarations[side]; if (!owner) { continue; }
                if (data_owners[side] && !contains(data_owners[side]->read, fact.schema)) {
                    issue(side, Decision::incompatible, Reason::stored_format, fact.owner, fact.schema_id);
                }
                for (const auto& format : fact.formats) {
                    const auto* support = find_format(*owner, format.id);
                    if (!support) { issue(side, Decision::unknown, Reason::missing_format, fact.owner, format.id); }
                    else if (!format.known_absent && (format.observed_range ?
                        (!contains(support->read, format.observed_range->minimum) || !contains(support->read, format.observed_range->maximum)) :
                        !contains(support->read, format.version))) { issue(side, Decision::incompatible, Reason::stored_format, fact.owner, format.id); }
                }
            }
            for (std::size_t writer_side = 0; writer_side < declarations.size(); ++writer_side) {
                const auto* writer = declarations[writer_side];
                if (!writer) { continue; }
                for (std::size_t side = 0; side < data_owners.size(); ++side) {
                    if (data_owners[writer_side] && data_owners[side] && !contains(data_owners[side]->read, data_owners[writer_side]->write_schema)) {
                        issue(side, Decision::incompatible, Reason::writer_floor, fact.owner, fact.schema_id);
                    }
                }
                for (const auto& format : writer->formats) {
                    if (std::none_of(fact.formats.begin(), fact.formats.end(), [&](const auto& f) { return f.id == format.id; })) {
                        issue(writer_side, Decision::unknown, Reason::missing_format, fact.owner, format.id);
                    }
                    for (std::size_t side = 0; side < declarations.size(); ++side) {
                        if (!declarations[side]) { continue; }
                        const auto* reader = find_format(*declarations[side], format.id);
                        if (!reader) { issue(side, Decision::unknown, Reason::missing_format, fact.owner, format.id); }
                        else if (!contains(reader->read, format.write.minimum) || !contains(reader->read, format.write.maximum)) {
                            issue(side, Decision::incompatible, Reason::writer_floor, fact.owner, format.id);
                        }
                    }
                }
            }
        }
        for (const auto& fact : startup) {
            for (std::size_t side = 0; side < manifests.size(); ++side) {
                const auto& m = *manifests[side]; if (!m.storage_support) { continue; }
                const auto found = std::find_if(m.storage_support->startup.begin(), m.storage_support->startup.end(), [&](const auto& s) {
                    return s.component == fact.component && s.schema_id == fact.schema_id;
                });
                if (found == m.storage_support->startup.end()) { issue(side, Decision::unknown, Reason::missing_declaration, fact.component, fact.schema_id); }
                else if (!contains(found->read, fact.version)) { issue(side, Decision::incompatible, Reason::startup_format, fact.component, fact.schema_id); }
            }
        }
        return report;
    } catch (...) {
        report.decision = Decision::unknown; report.issues.clear(); return report;
    }
}
}
