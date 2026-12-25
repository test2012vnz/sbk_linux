#include <sbk_edge/ipc/manager_config/codec.hpp>
#include "encode_frame.hpp"
#include "../internal/header_codec.hpp"
#include "../src/wire_budget.hpp"
#include "manager_config/v1/manager_config.pb.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <set>

namespace sbk::edge::ipc::manager_config {
namespace {
namespace wire = v1;
using detail::Invalid;
using detail::need;
using detail::bytes_string;
using detail::bytes_value;
using detail::time_value;
template<class T> T enumeration(int n, int max) { need(n > 0 && n <= max); return static_cast<T>(n); }
template<class T> bool nonzero(const T& x) { return std::any_of(x.begin(), x.end(), [](auto value) { return value != 0; }); }
template<class T> bool present(const std::optional<T>& x) { return x && nonzero(*x); }
void write(const Projection&, wire::Projection&);
Projection read(const wire::Projection&);
void write(const Version& in, wire::Version& out) {
    out.set_store(bytes_string(in.store));
    out.set_binding(in.binding);
    out.set_epoch(bytes_string(in.epoch));
    out.set_revision(in.revision);
    out.set_generation(bytes_string(in.generation));
}
Version read(const wire::Version& in) {
    Version out;
    need(in.has_store()); out.store = bytes_value<16>(in.store());
    need(in.has_binding()); out.binding = in.binding();
    need(in.has_epoch()); out.epoch = bytes_value<16>(in.epoch());
    need(in.has_revision()); out.revision = in.revision();
    need(in.has_generation()); out.generation = bytes_value<16>(in.generation());
    return out;
}
void write(const BranchRequest& in, wire::BranchRequest& out) {
    out.set_action(static_cast<wire::BranchAction>(in.action)); out.set_operation(bytes_string(in.operation));
    if (in.trace) { out.set_trace(bytes_string(*in.trace)); }
    if (in.plan) { out.set_canonical_plan(*in.plan); }
    if (in.plan_sha256) { out.set_plan_sha256(bytes_string(*in.plan_sha256)); }
    if (in.registry_revision) { out.set_registry_revision(in.registry_revision); }
    if (in.active_expected) { write(*in.active_expected,*out.mutable_active_expected()); }
}
BranchRequest read(const wire::BranchRequest& in) {
    need(in.has_action() && in.has_operation());
    BranchRequest out{enumeration<BranchAction>(in.action(),6),bytes_value<16>(in.operation()),{},{},{}};
    if (in.has_trace()) { out.trace=bytes_value<16>(in.trace()); }
    if (in.has_canonical_plan()) { out.plan=in.canonical_plan(); }
    if (in.has_plan_sha256()) { out.plan_sha256=bytes_value<32>(in.plan_sha256()); }
    if (in.has_registry_revision()) { need(in.registry_revision()!=0);out.registry_revision=in.registry_revision(); }
    if (in.has_active_expected()) { out.active_expected=read(in.active_expected()); }
    return out;
}
void write(const BranchStorageLimits& in, wire::BranchStorageLimits& out) {
    out.set_document_bytes(in.document_bytes); out.set_generation_bytes(in.generation_bytes);
    out.set_manifest_bytes(in.manifest_bytes); out.set_record_bytes(in.record_bytes); out.set_journal_bytes(in.journal_bytes);
    out.set_retained_generations(in.retained_generations); out.set_operation_records(in.operation_records);
    out.set_quota_bytes(in.quota_bytes); out.set_free_space_floor_bytes(in.free_space_floor_bytes);
}
BranchStorageLimits read(const wire::BranchStorageLimits& in) {
    need(in.has_document_bytes() && in.has_generation_bytes() && in.has_manifest_bytes() && in.has_record_bytes() &&
        in.has_journal_bytes() && in.has_retained_generations() && in.has_operation_records() &&
        in.has_quota_bytes() && in.has_free_space_floor_bytes());
    return {in.document_bytes(),in.generation_bytes(),in.manifest_bytes(),in.record_bytes(),in.journal_bytes(),
        in.retained_generations(),in.operation_records(),in.quota_bytes(),in.free_space_floor_bytes()};
}
void write(const BranchRecord& in, wire::BranchRecord& out) {
    out.set_job(bytes_string(in.job)); out.set_trace(bytes_string(in.trace));
    out.set_source_branch(bytes_string(in.source_branch)); out.set_target_branch(bytes_string(in.target_branch));
    out.set_reset_epoch(bytes_string(in.reset_epoch)); out.set_reset_generation(in.reset_generation);
    out.set_eligible(in.eligible); out.set_verified(in.verified);
    if (in.prepared) {
        const auto& p=*in.prepared; auto& result=*out.mutable_prepared();
        result.set_inventory_sha256(bytes_string(p.inventory)); result.set_reserved_bytes(p.reserved_bytes);
        write(p.limits,*result.mutable_limits()); result.set_recovered(p.recovered);
        for (const auto& v:p.versions) { write(v,*result.add_versions()); }
    }
}
BranchRecord read(const wire::BranchRecord& in) {
    need(in.has_job() && in.has_trace() && in.has_source_branch() && in.has_target_branch() &&
        in.has_reset_epoch() && in.has_reset_generation() && in.has_eligible() && in.has_verified());
    BranchRecord out{bytes_value<16>(in.job()),bytes_value<16>(in.trace()),bytes_value<16>(in.source_branch()),
        bytes_value<16>(in.target_branch()),bytes_value<16>(in.reset_epoch()),in.reset_generation(),in.eligible(),in.verified(),{}};
    if (in.has_prepared()) {
        const auto& p=in.prepared(); need(p.has_inventory_sha256() && p.has_reserved_bytes() && p.has_limits() && p.has_recovered());
        BranchPrepared value{bytes_value<32>(p.inventory_sha256()),p.reserved_bytes(),read(p.limits()),{},p.recovered()};
        for (const auto& v:p.versions()) { value.versions.push_back(read(v)); }
        out.prepared=std::move(value);
    }
    return out;
}
void write(const BranchMaintenance& in,wire::BranchMaintenance& out) {
    out.set_operation(bytes_string(in.operation));out.set_job(bytes_string(in.job));out.set_source_branch(bytes_string(in.source_branch));
    write(in.expected,*out.mutable_expected());out.set_actor(bytes_string(in.actor));out.set_trace(bytes_string(in.trace));
    out.set_source(static_cast<wire::BranchChangeSource>(in.source));out.set_reset_epoch(bytes_string(in.reset_epoch));
    out.set_reset_generation(in.reset_generation);out.set_active_branch(bytes_string(in.active_branch));write(in.active,*out.mutable_active());
    out.set_source_verified(in.source_verified);
    if(in.release){out.mutable_release()->set_operation(bytes_string(in.release->operation));out.mutable_release()->set_trace(bytes_string(in.release->trace));}
}
BranchMaintenance read(const wire::BranchMaintenance& in) {
    need(in.has_operation()&&in.has_job()&&in.has_source_branch()&&in.has_expected()&&in.has_actor()&&in.has_trace()&&in.has_source()&&
        in.has_reset_epoch()&&in.has_reset_generation()&&in.has_active_branch()&&in.has_active()&&in.has_source_verified());
    BranchMaintenance out{bytes_value<16>(in.operation()),bytes_value<16>(in.job()),bytes_value<16>(in.source_branch()),bytes_value<16>(in.actor()),
        bytes_value<16>(in.trace()),bytes_value<16>(in.reset_epoch()),bytes_value<16>(in.active_branch()),read(in.expected()),read(in.active()),
        enumeration<BranchChangeSource>(in.source(),5),in.reset_generation(),in.source_verified(),{}};
    if(in.has_release()){need(in.release().has_operation()&&in.release().has_trace());out.release=BranchMaintenanceRelease{
        bytes_value<16>(in.release().operation()),bytes_value<16>(in.release().trace())};}
    return out;
}
void write(const BranchReply& in, wire::BranchReply& out) {
    out.set_action(static_cast<wire::BranchAction>(in.action)); out.set_operation(bytes_string(in.operation));
    out.set_producer_instance(bytes_string(in.producer)); out.set_sampled_mono_ns(static_cast<std::uint64_t>(in.sampled_ns));
    out.set_disposition(static_cast<wire::BranchDisposition>(in.disposition));
    if (in.plan_sha256) { out.set_plan_sha256(bytes_string(*in.plan_sha256)); }
    if (in.record) { write(*in.record,*out.mutable_record()); }
    if(in.registry_revision){out.set_registry_revision(in.registry_revision);}
    if(in.maintenance){write(*in.maintenance,*out.mutable_maintenance());}
}
BranchReply read(const wire::BranchReply& in) {
    need(in.has_action() && in.has_operation() && in.has_producer_instance() && in.has_sampled_mono_ns() && in.has_disposition());
    BranchReply out{enumeration<BranchAction>(in.action(),6),bytes_value<16>(in.operation()),bytes_value<16>(in.producer_instance()),
        time_value(in.sampled_mono_ns()),enumeration<BranchDisposition>(in.disposition(),4),{}, {}};
    if (in.has_plan_sha256()) { out.plan_sha256=bytes_value<32>(in.plan_sha256()); }
    if (in.has_record()) { out.record=read(in.record()); }
    if(in.has_registry_revision()){need(in.registry_revision()!=0);out.registry_revision=in.registry_revision();}
    if(in.has_maintenance()){out.maintenance=read(in.maintenance());}
    return out;
}
void write(const ArchiveCatalogData& in, wire::ArchiveCatalogData& out) {
    out.set_producer_instance(bytes_string(in.producer)); out.set_sequence(in.sequence);
    out.set_sampled_mono_ns(static_cast<std::uint64_t>(in.sampled_ns));
    out.set_valid_until_mono_ns(static_cast<std::uint64_t>(in.valid_until_ns));
    out.set_hardware_sha256(bytes_string(in.hardware)); out.set_station_identity(bytes_string(in.station));
    out.set_common_address(in.common_address); out.set_data_schema(in.data_schema);
    if (!in.lineage) { out.mutable_legacy(); }
    else {
        auto& row = *out.mutable_lineage(); row.set_format(in.lineage->format); row.set_branch(bytes_string(in.lineage->branch));
        row.set_origin(static_cast<wire::ArchiveOrigin>(in.lineage->origin));
        if (in.lineage->operation) { row.set_operation(bytes_string(*in.lineage->operation)); }
    }
}
ArchiveCatalogData read(const wire::ArchiveCatalogData& in) {
    need(in.has_producer_instance() && in.has_sequence() && in.has_sampled_mono_ns() && in.has_valid_until_mono_ns() &&
        in.has_hardware_sha256() && in.has_station_identity() && in.has_common_address() && in.has_data_schema());
    ArchiveCatalogData out{bytes_value<16>(in.producer_instance()), in.sequence(), time_value(in.sampled_mono_ns()),
        time_value(in.valid_until_mono_ns()), bytes_value<32>(in.hardware_sha256()), bytes_value<16>(in.station_identity()),
        in.common_address(), in.data_schema(), {}};
    if (in.lineage_state_case() == wire::ArchiveCatalogData::kLineage) {
        const auto& row = in.lineage(); need(row.has_format() && row.has_branch() && row.has_origin());
        out.lineage = ArchiveLineageMetadata{row.format(), bytes_value<16>(row.branch()), enumeration<ArchiveOrigin>(row.origin(), 2), {}};
        if (row.has_operation()) { out.lineage->operation = bytes_value<16>(row.operation()); }
    } else { need(in.lineage_state_case() == wire::ArchiveCatalogData::kLegacy); }
    return out;
}
void write(const ArchiveCatalogQuery& in, wire::ArchiveCatalogQuery& out) {
    if (const auto* data = std::get_if<ArchiveCatalogData>(&in.action)) { write(*data, *out.mutable_publish()); }
    else {
        const auto& read = std::get<GetArchiveCatalog>(in.action); auto& query = *out.mutable_read();
        if (read.expected_producer) { query.set_expected_producer(bytes_string(*read.expected_producer)); }
        if (read.expected_branch) { query.set_expected_branch(bytes_string(*read.expected_branch)); }
    }
}
ArchiveCatalogQuery read(const wire::ArchiveCatalogQuery& in) {
    if (in.action_case() == wire::ArchiveCatalogQuery::kPublish) { return {read(in.publish())}; }
    need(in.action_case() == wire::ArchiveCatalogQuery::kRead);
    GetArchiveCatalog query;
    if (in.read().has_expected_producer()) { query.expected_producer = bytes_value<16>(in.read().expected_producer()); }
    if (in.read().has_expected_branch()) { query.expected_branch = bytes_value<16>(in.read().expected_branch()); }
    return {query};
}
void write(const ArchiveCatalogReply& in, wire::ArchiveCatalogReply& out) {
    if (const auto* ack = std::get_if<ArchiveCatalogAck>(&in.result)) {
        out.mutable_ack()->set_producer_instance(bytes_string(ack->producer)); out.mutable_ack()->set_sequence(ack->sequence);
    } else { write(std::get<ArchiveCatalogData>(in.result), *out.mutable_sample()); }
}
ArchiveCatalogReply read(const wire::ArchiveCatalogReply& in) {
    if (in.result_case() == wire::ArchiveCatalogReply::kSample) { return {read(in.sample())}; }
    need(in.result_case() == wire::ArchiveCatalogReply::kAck && in.ack().has_producer_instance() && in.ack().has_sequence());
    return {ArchiveCatalogAck{bytes_value<16>(in.ack().producer_instance()), in.ack().sequence()}};
}
void write(const GetConfigCatalog& in, wire::GetConfigCatalog& out) {
    out.set_owner(static_cast<wire::CatalogOwner>(in.owner));
    if (in.expected) { write(*in.expected, *out.mutable_expected()); }
    if (in.storage_inventory) { out.set_storage_inventory(true); }
}
GetConfigCatalog read(const wire::GetConfigCatalog& in) {
    need(in.has_owner());
    GetConfigCatalog out{enumeration<CatalogOwner>(in.owner(), 3), {}};
    if (in.has_expected()) { out.expected = read(in.expected()); }
    out.storage_inventory = in.storage_inventory();
    return out;
}
void write(const ConfigStorageInventory& in, wire::ConfigStorageInventory& out) {
    out.set_inventory_sha256(bytes_string(in.digest)); out.set_binding_count(in.binding_count); out.set_generation_count(in.generation_count);
    out.set_began_mono_ns(static_cast<std::uint64_t>(in.began_ns)); out.set_valid_until_mono_ns(static_cast<std::uint64_t>(in.valid_until_ns));
    for (const auto& format : in.formats) {
        auto& row = *out.add_formats(); row.set_id(format.id); row.set_present(format.observed.has_value());
        if (format.observed) { row.set_minimum(format.observed->minimum); row.set_maximum(format.observed->maximum); }
    }
}
ConfigStorageInventory read(const wire::ConfigStorageInventory& in) {
    need(in.has_inventory_sha256() && in.has_binding_count() && in.has_generation_count() && in.has_began_mono_ns() && in.has_valid_until_mono_ns());
    ConfigStorageInventory result{bytes_value<32>(in.inventory_sha256()), in.binding_count(), in.generation_count(),
        time_value(in.began_mono_ns()), time_value(in.valid_until_mono_ns()), {}};
    for (const auto& row : in.formats()) {
        need(row.has_id() && row.has_present());
        ConfigStorageFormat value{row.id(), {}};
        if (row.present()) { need(row.has_minimum() && row.has_maximum()); value.observed = ConfigStorageRange{row.minimum(), row.maximum()}; }
        else { need(!row.has_minimum() && !row.has_maximum()); }
        result.formats.push_back(std::move(value));
    }
    return result;
}
void write(const ConfigCatalog& in, wire::ConfigCatalog& out) {
    out.set_owner(static_cast<wire::CatalogOwner>(in.owner));
    out.set_producer_instance(bytes_string(in.producer)); out.set_sequence(in.sequence);
    out.set_sampled_mono_ns(static_cast<std::uint64_t>(in.sampled_ns));
    write(in.current, *out.mutable_current());
    out.set_hardware_sha256(bytes_string(in.hardware)); out.set_content_sha256(bytes_string(in.content));
    out.set_generation_metadata_format(in.generation_metadata_format); out.set_store_metadata_format(in.store_metadata_format);
    for (const auto& document : in.documents) {
        auto& row = *out.add_documents(); row.set_name(document.name); row.set_schema_id(document.schema_id); row.set_schema_version(document.schema_version);
    }
    if (in.inventory) { write(*in.inventory, *out.mutable_inventory()); }
}
ConfigCatalog read(const wire::ConfigCatalog& in) {
    need(in.has_owner() && in.has_producer_instance() && in.has_sequence() && in.has_sampled_mono_ns() &&
        in.has_current() && in.has_hardware_sha256() && in.has_content_sha256() && in.has_generation_metadata_format() && in.has_store_metadata_format());
    ConfigCatalog out{enumeration<CatalogOwner>(in.owner(), 3), bytes_value<16>(in.producer_instance()), in.sequence(),
        time_value(in.sampled_mono_ns()), read(in.current()), bytes_value<32>(in.hardware_sha256()), bytes_value<32>(in.content_sha256()),
        in.generation_metadata_format(), in.store_metadata_format(), {}};
    out.documents.reserve(static_cast<std::size_t>(in.documents_size()));
    for (const auto& row : in.documents()) {
        need(row.has_name() && row.has_schema_id() && row.has_schema_version());
        out.documents.push_back({row.name(), row.schema_id(), row.schema_version()});
    }
    if (in.has_inventory()) { out.inventory = read(in.inventory()); }
    return out;
}
void write(const ParticipantSession& in, wire::ParticipantSession& out) {
    out.set_owner(bytes_string(in.owner));
    out.set_epoch(bytes_string(in.epoch));
}
ParticipantSession read(const wire::ParticipantSession& in) {
    ParticipantSession out;
    need(in.has_owner()); out.owner = bytes_value<16>(in.owner());
    need(in.has_epoch()); out.epoch = bytes_value<16>(in.epoch());
    return out;
}
void write(const OwnerStatus& in, wire::OwnerStatus& out) {
    out.set_instance(bytes_string(in.instance));
    out.set_status_revision(in.revision);
    out.set_lifecycle(static_cast<wire::Lifecycle>(in.lifecycle));
    out.set_readiness(static_cast<wire::Readiness>(in.readiness));
    if (in.current) { write(*in.current, *out.mutable_current()); }
    out.set_apply_phase(static_cast<wire::ApplyPhase>(in.apply));
    out.set_reset_phase(static_cast<wire::ResetPhase>(in.reset));
}
OwnerStatus read(const wire::OwnerStatus& in) {
    OwnerStatus out;
    need(in.has_instance()); out.instance = bytes_value<16>(in.instance());
    need(in.has_status_revision()); out.revision = in.status_revision();
    need(in.has_lifecycle()); out.lifecycle = enumeration<Lifecycle>(in.lifecycle(), 6);
    need(in.has_readiness()); out.readiness = enumeration<Readiness>(in.readiness(), 8);
    if (in.has_current()) { out.current = read(in.current()); }
    need(in.has_apply_phase()); out.apply = enumeration<ApplyPhase>(in.apply_phase(), 6);
    need(in.has_reset_phase()); out.reset = enumeration<ResetPhase>(in.reset_phase(), 5);
    return out;
}
void write(const Site& in, wire::Site& out) {
    if (in.site_id) { out.set_site_id(*in.site_id); }
    out.set_display_name(in.display_name);
    if (in.description) { out.set_description(*in.description); }
}
Site read(const wire::Site& in) {
    Site out;
    if (in.has_site_id()) { out.site_id = in.site_id(); }
    need(in.has_display_name()); out.display_name = in.display_name();
    if (in.has_description()) { out.description = in.description(); }
    return out;
}
void write(const StaticIpv4& in, wire::StaticIpv4& out) {
    out.set_address(in.address);
    out.set_prefix(in.prefix);
    if (in.gateway) { out.set_gateway(*in.gateway); }
    if (in.dns) {
        auto& dns = *out.mutable_dns();
        for (const auto& address : *in.dns) { dns.add_address(address); }
    }
}
StaticIpv4 read(const wire::StaticIpv4& in) {
    StaticIpv4 out;
    need(in.has_address()); out.address = in.address();
    need(in.has_prefix()); out.prefix = in.prefix();
    if (in.has_gateway()) { out.gateway = in.gateway(); }
    if (in.has_dns()) { out.dns.emplace(in.dns().address().begin(), in.dns().address().end()); }
    return out;
}
void write(const DeliveryKey& in, wire::DeliveryKey& out) {
    write(in.session, *out.mutable_session());
    out.set_apply(bytes_string(in.apply));
    write(in.version, *out.mutable_version());
    out.set_projection_sha256(bytes_string(in.digest));
    out.set_deadline_mono_ns(static_cast<std::uint64_t>(in.deadline_ns));
}
DeliveryKey read(const wire::DeliveryKey& in) {
    DeliveryKey out;
    need(in.has_session()); out.session = read(in.session());
    need(in.has_apply()); out.apply = bytes_value<16>(in.apply());
    need(in.has_version()); out.version = read(in.version());
    need(in.has_projection_sha256()); out.digest = bytes_value<32>(in.projection_sha256());
    need(in.has_deadline_mono_ns()); out.deadline_ns = time_value(in.deadline_mono_ns());
    return out;
}
void write(const Delivery& in, wire::Delivery& out) {
    write(in.key, *out.mutable_key());
    write(in.projection, *out.mutable_projection());
}
Delivery read(const wire::Delivery& in) {
    Delivery out;
    need(in.has_key()); out.key = read(in.key());
    need(in.has_projection()); out.projection = read(in.projection());
    return out;
}
void write(const SubmitReceipt& in, wire::Receipt& out) {
    write(in.key, *out.mutable_key());
    out.set_sequence(in.sequence);
    out.set_outcome(static_cast<wire::Outcome>(in.outcome));
}
SubmitReceipt read(const wire::Receipt& in) {
    SubmitReceipt out;
    need(in.has_key()); out.key = read(in.key());
    need(in.has_sequence()); out.sequence = in.sequence();
    need(in.has_outcome()); out.outcome = enumeration<Outcome>(in.outcome(), 3);
    return out;
}
void write(const GetDesired& in, wire::GetDesired& out) {
    out.set_kind(static_cast<wire::ProjectionKind>(in.kind));
    if (in.expected) { write(*in.expected, *out.mutable_expected()); }
}
GetDesired read(const wire::GetDesired& in) {
    GetDesired out;
    need(in.has_kind()); out.kind = enumeration<ProjectionKind>(in.kind(), 2);
    if (in.has_expected()) { out.expected = read(in.expected()); }
    return out;
}
void write(const Desired& in, wire::Desired& out) {
    write(in.owner, *out.mutable_owner());
    write(in.projection, *out.mutable_projection());
}
Desired read(const wire::Desired& in) {
    Desired out;
    need(in.has_owner()); out.owner = read(in.owner());
    need(in.has_projection()); out.projection = read(in.projection());
    return out;
}
void write(const Unavailable& in, wire::Unavailable& out) {
    out.set_reason(static_cast<wire::UnavailableReason>(in.reason));
    if (in.owner) { write(*in.owner, *out.mutable_owner()); }
}
Unavailable read(const wire::Unavailable& in) {
    Unavailable out;
    need(in.has_reason()); out.reason = enumeration<UnavailableReason>(in.reason(), 2);
    if (in.has_owner()) { out.owner = read(in.owner()); }
    return out;
}
void write(const Ethernet& port, wire::Ethernet& to) {
    to.set_port_id(port.port_id); to.set_role(static_cast<wire::EthernetRole>(port.role));
    if (std::holds_alternative<Dhcp>(port.ipv4)) { to.mutable_dhcp(); }
    if (const auto* ip = std::get_if<StaticIpv4>(&port.ipv4)) { write(*ip, *to.mutable_static_address()); }
}
Ethernet read(const wire::Ethernet& port) {
    need(port.has_port_id() && port.has_role());
    Ethernet value{port.port_id(), enumeration<EthernetRole>(port.role(), 3), {}};
    if (port.has_dhcp()) { value.ipv4 = Dhcp{}; }
    if (port.has_static_address()) { value.ipv4 = read(port.static_address()); }
    return value;
}
void write(const Network& in, wire::Network& out) {
    for (const auto& port : in.ports) { write(port, *out.add_ports()); }
}
Network read(const wire::Network& in) {
    Network out;
    out.ports.reserve(static_cast<std::size_t>(in.ports_size()));
    for (const auto& port : in.ports()) { out.ports.push_back(read(port)); }
    return out;
}
void write(config::Ipv4Cidr in, wire::Cidr& out) {
    out.set_network(in.network);
    out.set_prefix(in.prefix_length);
}
config::Ipv4Cidr read(const wire::Cidr& in) {
    need(in.has_network() && in.has_prefix() && in.prefix() <= 32);
    return {in.network(), static_cast<std::uint8_t>(in.prefix())};
}
template<class WireEnum, class ModelEnum>
WireEnum write_enum(ModelEnum value) { return static_cast<WireEnum>(static_cast<int>(value) + 1); }
template<class ModelEnum>
ModelEnum read_enum(int value, int maximum) {
    need(value > 0 && value <= maximum);
    return static_cast<ModelEnum>(value - 1);
}
std::uint16_t read_port(std::uint32_t value) {
    need(value >= 1 && value <= UINT16_MAX);
    return static_cast<std::uint16_t>(value);
}
void write(const config::IpsecConfig& in, wire::IpsecConfig& out) {
    out.set_enabled(in.enabled);
    out.set_tunnel_id(in.tunnel_id);
    out.set_wan_port_id(in.wan_port_id);
    out.set_lan_port_id(in.lan_port_id);
    out.set_peer_ipv4(in.peer_ipv4);
    out.set_local_identity(in.local_identity);
    out.set_remote_identity(in.remote_identity);
    if (in.credential_ref) { out.set_credential_ref(*in.credential_ref); }
    if (in.trust_ref) { out.set_trust_ref(*in.trust_ref); }
    out.set_proposal_profile(write_enum<wire::IpsecProposalProfile>(in.proposal_profile));
}
config::IpsecConfig read(const wire::IpsecConfig& in) {
    need(in.has_enabled() && in.has_tunnel_id() && in.has_wan_port_id() && in.has_lan_port_id() &&
        in.has_peer_ipv4() && in.has_local_identity() && in.has_remote_identity() && in.has_proposal_profile());
    config::IpsecConfig out{in.enabled(), in.tunnel_id(), in.wan_port_id(), in.lan_port_id(), in.peer_ipv4(),
        in.local_identity(), in.remote_identity(), {}, {}, read_enum<config::IpsecProposalProfile>(in.proposal_profile(), 1)};
    if (in.has_credential_ref()) { out.credential_ref = in.credential_ref(); }
    if (in.has_trust_ref()) { out.trust_ref = in.trust_ref(); }
    return out;
}
void write(const NetworkV2& in, wire::NetworkV2& out) {
    write(in.ethernet, *out.mutable_ethernet());
    for (const auto prefix : in.policy.protected_destinations) { write(prefix, *out.add_protected_destinations()); }
    for (const auto& rule : in.policy.local) {
        auto& target = *out.add_local();
        target.set_port_id(rule.port_id);
        target.set_direction(write_enum<wire::LocalDirection>(rule.direction));
        write(rule.peer, *target.mutable_peer());
        target.set_protocol(write_enum<wire::NetworkProtocol>(rule.protocol));
        target.set_destination_port(rule.destination_port);
    }
    for (const auto& rule : in.policy.forwarding) {
        auto& target = *out.add_forwarding();
        target.set_lan_port_id(rule.lan_port_id);
        target.set_wan_port_id(rule.wan_port_id);
        write(rule.source, *target.mutable_source());
        write(rule.destination, *target.mutable_destination());
        target.set_protocol(write_enum<wire::NetworkProtocol>(rule.protocol));
        target.set_destination_port(rule.destination_port);
        target.set_masquerade(rule.masquerade);
    }
    for (const auto& rule : in.policy.vpn_acl) {
        auto& target = *out.add_vpn_acl();
        target.set_direction(write_enum<wire::VpnDirection>(rule.direction));
        write(rule.source, *target.mutable_source());
        write(rule.destination, *target.mutable_destination());
        target.set_protocol(write_enum<wire::NetworkProtocol>(rule.protocol));
        if (rule.destination_port) { target.set_destination_port(*rule.destination_port); }
    }
    if (in.policy.ipsec) { write(*in.policy.ipsec, *out.mutable_ipsec()); }
}
NetworkV2 read(const wire::NetworkV2& in) {
    need(in.has_ethernet());
    NetworkV2 out{read(in.ethernet()), {}};
    for (const auto& prefix : in.protected_destinations()) { out.policy.protected_destinations.push_back(read(prefix)); }
    for (const auto& rule : in.local()) {
        need(rule.has_port_id() && rule.has_direction() && rule.has_peer() && rule.has_protocol() && rule.has_destination_port());
        out.policy.local.push_back({rule.port_id(), read_enum<config::LocalFirewallDirection>(rule.direction(), 2),
            read(rule.peer()), read_enum<config::NetworkProtocol>(rule.protocol(), 3), read_port(rule.destination_port())});
    }
    for (const auto& rule : in.forwarding()) {
        need(rule.has_lan_port_id() && rule.has_wan_port_id() && rule.has_source() && rule.has_destination() &&
            rule.has_protocol() && rule.has_destination_port() && rule.has_masquerade());
        out.policy.forwarding.push_back({rule.lan_port_id(), rule.wan_port_id(), read(rule.source()), read(rule.destination()),
            read_enum<config::NetworkProtocol>(rule.protocol(), 3), read_port(rule.destination_port()), rule.masquerade()});
    }
    for (const auto& rule : in.vpn_acl()) {
        need(rule.has_direction() && rule.has_source() && rule.has_destination() && rule.has_protocol());
        config::VpnAclRule value{read_enum<config::VpnDirection>(rule.direction(), 4), read(rule.source()),
            read(rule.destination()), read_enum<config::NetworkProtocol>(rule.protocol(), 3), {}};
        if (rule.has_destination_port()) { value.destination_port = read_port(rule.destination_port()); }
        out.policy.vpn_acl.push_back(value);
    }
    if (in.has_ipsec()) { out.policy.ipsec = read(in.ipsec()); }
    return out;
}
void write(const Projection& in, wire::Projection& out) {
    out.set_hardware_sha256(bytes_string(in.hardware));
    out.set_projection_sha256(bytes_string(in.digest));
    if (const auto* network = std::get_if<NetworkV2>(&in.payload)) {
        out.set_schema_version(2);
        out.set_profile("manager.network.v2");
        write(*network, *out.mutable_network_v2());
        return;
    }
    out.set_schema_version(1);
    if (const auto* site = std::get_if<Site>(&in.payload)) {
        out.set_profile("manager.site.v1"); write(*site, *out.mutable_site()); return;
    }
    out.set_profile("manager.network.v1");
    write(std::get<Network>(in.payload), *out.mutable_network());
}
Projection read(const wire::Projection& in) {
    need(in.has_profile() && in.has_schema_version() && in.has_hardware_sha256() && in.has_projection_sha256());
    Projection p{bytes_value<32>(in.hardware_sha256()), bytes_value<32>(in.projection_sha256()), Site{}};
    if (in.schema_version() == 2) {
        need(in.has_network_v2() && in.profile() == "manager.network.v2");
        p.payload = read(in.network_v2());
        return p;
    }
    need(in.schema_version() == 1);
    if (in.has_site()) {
        need(in.profile() == "manager.site.v1"); p.payload = read(in.site());
    } else {
        need(in.has_network() && in.profile() == "manager.network.v1");
        p.payload = read(in.network());
    }
    return p;
}
void write(Limits in, wire::Limits& out) { out.set_request_bytes(in.request); out.set_reply_bytes(in.reply); }
Limits read(const wire::Limits& in) { need(in.has_request_bytes() && in.has_reply_bytes()); return {in.request_bytes(), in.reply_bytes()}; }
void write(const HelloRequest& in, wire::HelloRequest& out) {
    out.set_min_minor(in.min_minor); out.set_max_minor(in.max_minor);
    for (const auto& f : in.supported) { out.add_supported(f); }
    for (const auto& f : in.required) { out.add_required(f); }
    write(in.limits, *out.mutable_limits());
    if (in.branch_request_bytes) { out.set_branch_request_bytes(*in.branch_request_bytes); }
}
HelloRequest read(const wire::HelloRequest& in) {
    need(in.has_min_minor() && in.has_max_minor() && in.has_limits());
    HelloRequest out{in.min_minor(), in.max_minor(), {in.supported().begin(), in.supported().end()},
        {in.required().begin(), in.required().end()}, read(in.limits())};
    if (in.has_branch_request_bytes()) { out.branch_request_bytes=in.branch_request_bytes(); }
    return out;
}
void write(const HelloReply& in, wire::HelloReply& out) {
    out.set_selected_minor(0); out.set_build_id(in.build_id);
    for (const auto& f : in.features) { out.add_features(f); }
    write(in.limits, *out.mutable_limits());
    if (in.owner) { out.set_owner_instance(bytes_string(*in.owner)); }
}
HelloReply read(const wire::HelloReply& in) {
    need(in.has_selected_minor() && in.selected_minor() == 0 && in.has_limits() && in.has_build_id());
    HelloReply out{{in.features().begin(), in.features().end()}, read(in.limits()), in.build_id(), {}};
    if (in.has_owner_instance()) { out.owner = bytes_value<16>(in.owner_instance()); }
    return out;
}
void write(const CredentialBundleRequest& in, wire::CredentialBundleRequest& out) {
    out.set_generation(in.generation);
    out.set_credential_ref(in.credential_ref);
    out.set_trust_ref(in.trust_ref);
}
CredentialBundleRequest read(const wire::CredentialBundleRequest& in) {
    need(in.has_generation() && in.has_credential_ref() && in.has_trust_ref());
    return {in.generation(), in.credential_ref(), in.trust_ref()};
}
void write(const CredentialBundleAckRequest& in, wire::CredentialBundleAckRequest& out) {
    out.set_delivery_id(bytes_string(in.delivery_id));
    out.set_generation(in.generation);
}
CredentialBundleAckRequest read(const wire::CredentialBundleAckRequest& in) {
    need(in.has_delivery_id() && in.has_generation());
    return {bytes_value<16>(in.delivery_id()), in.generation()};
}
void write(const CredentialBundleAckReply& in, wire::CredentialBundleAckReply& out) {
    out.set_delivery_id(bytes_string(in.delivery_id));
    out.set_generation(in.generation);
}
CredentialBundleAckReply read(const wire::CredentialBundleAckReply& in) {
    need(in.has_delivery_id() && in.has_generation());
    return {bytes_value<16>(in.delivery_id()), in.generation()};
}
void write(const ApplyDelivery& in, wire::ApplyDelivery& out) {
    write(in.owner, *out.mutable_owner());
    if (in.delivery) { write(*in.delivery, *out.mutable_delivery()); } else { out.mutable_no_pending(); }
}
ApplyDelivery read(const wire::ApplyDelivery& in) {
    need(in.has_owner() && (in.has_delivery() || in.has_no_pending()));
    return {read(in.owner()), in.has_delivery() ? std::optional{read(in.delivery())} : std::nullopt};
}
void write(const NetworkObservation& in, wire::NetworkObservation& out) {
    write(in.version, *out.mutable_version());
    out.set_hardware_sha256(bytes_string(in.hardware));
    out.set_sequence(in.sequence);
    out.set_sampled_ns(in.sampled_ns);
    for (const auto& port : in.ports) {
        auto& row = *out.add_ports();
        row.set_id(port.id);
        if (port.address) { row.set_address(bytes_string(*port.address)); }
        if (port.prefix) { row.set_prefix(*port.prefix); }
        if (port.gateway) { row.set_gateway(bytes_string(*port.gateway)); }
        if (port.lease_until_boot_ns) { row.set_lease_until_boot_ns(*port.lease_until_boot_ns); }
    }
    if (in.dns) {
        auto& dns = *out.mutable_dns();
        if (in.dns->source_port_id) { dns.set_source_port_id(*in.dns->source_port_id); }
        dns.set_sampled_ns(in.dns->sampled_ns);
        for (const auto& server : in.dns->servers) { dns.add_servers(bytes_string(server)); }
    }
}
NetworkObservation read(const wire::NetworkObservation& in) {
    need(in.has_version() && in.has_hardware_sha256() && in.has_sequence() && in.has_sampled_ns());
    need(in.ports_size() <= static_cast<int>(config::site_config_max_ethernet_ports));
    NetworkObservation result{read(in.version()), bytes_value<32>(in.hardware_sha256()),
        in.sequence(), in.sampled_ns(), {}, {}};
    result.ports.reserve(static_cast<std::size_t>(in.ports_size()));
    for (const auto& row : in.ports()) {
        need(row.has_id() && row.has_address() == row.has_prefix());
        ObservedIpv4Port port{row.id(), {}, {}, {}, {}};
        if (row.has_address()) { port.address = bytes_value<4>(row.address()); port.prefix = row.prefix(); }
        if (row.has_gateway()) { port.gateway = bytes_value<4>(row.gateway()); }
        if (row.has_lease_until_boot_ns()) { port.lease_until_boot_ns = row.lease_until_boot_ns(); }
        result.ports.push_back(std::move(port));
    }
    if (in.has_dns()) {
        const auto& dns = in.dns();
        need(dns.has_sampled_ns() && dns.servers_size() <= 4);
        result.dns.emplace();
        if (dns.has_source_port_id()) { result.dns->source_port_id = dns.source_port_id(); }
        result.dns->sampled_ns = dns.sampled_ns();
        for (const auto& server : dns.servers()) { result.dns->servers.push_back(bytes_value<4>(server)); }
    }
    return result;
}
void write(const ReceiptAck& in, wire::ReceiptAck& out) { write(in.receipt, *out.mutable_receipt()); }
ReceiptAck read(const wire::ReceiptAck& in) { need(in.has_receipt()); return {read(in.receipt())}; }
void write(const CloseAck& in, wire::CloseAck& out) { write(in.session, *out.mutable_session()); }
CloseAck read(const wire::CloseAck& in) { need(in.has_session()); return {read(in.session())}; }
void write_error(const Error& in, common::v1::Error& out) {
    out.set_code(static_cast<common::v1::ErrorCode>(in.code));
    if (in.reason == Reason::receipt_stale) { out.set_reason("receipt_stale"); }
    if (in.reason == Reason::receipt_conflict) { out.set_reason("receipt_conflict"); }
}
Error read_error(const common::v1::Error& in) {
    need(in.has_code());
    Error error{enumeration<ErrorCode>(in.code(), 14)};
    if (in.has_reason()) {
        need(error.code == ErrorCode::bad_request && (in.reason() == "receipt_stale" || in.reason() == "receipt_conflict"));
        error.reason = in.reason() == "receipt_stale" ? Reason::receipt_stale : Reason::receipt_conflict;
    }
    return error;
}
wire::Envelope write(const Message& m) {
    wire::Envelope out;
    detail::write_header(m.header, *out.mutable_header());
    out.set_family_marker(marker);
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, HelloRequest>) { write(value, *out.mutable_hello_request()); }
        else if constexpr (std::is_same_v<T, HelloReply>) { write(value, *out.mutable_hello_reply()); }
        else if constexpr (std::is_same_v<T, GetOwnerStatus>) { out.mutable_get_owner_status(); }
        else if constexpr (std::is_same_v<T, OwnerStatus>) { write(value, *out.mutable_owner_status()); }
        else if constexpr (std::is_same_v<T, GetDesired>) { write(value, *out.mutable_get_desired()); }
        else if constexpr (std::is_same_v<T, Desired>) { write(value, *out.mutable_desired()); }
        else if constexpr (std::is_same_v<T, OpenParticipant>) { out.mutable_open_participant(); }
        else if constexpr (std::is_same_v<T, ParticipantSession>) { write(value, *out.mutable_participant_session()); }
        else if constexpr (std::is_same_v<T, GetApply>) { write(value.session, *out.mutable_get_apply()); }
        else if constexpr (std::is_same_v<T, ApplyDelivery>) { write(value, *out.mutable_apply_delivery()); }
        else if constexpr (std::is_same_v<T, SubmitReceipt>) { write(value, *out.mutable_submit_receipt()); }
        else if constexpr (std::is_same_v<T, ReceiptAck>) { write(value, *out.mutable_receipt_ack()); }
        else if constexpr (std::is_same_v<T, CloseParticipant>) { write(value.session, *out.mutable_close_participant()); }
        else if constexpr (std::is_same_v<T, CloseAck>) { write(value, *out.mutable_close_ack()); }
        else if constexpr (std::is_same_v<T, PublishNetworkObservation>) {
            auto& body = *out.mutable_publish_network_observation();
            write(value.session, *body.mutable_session());
            write(value.snapshot, *body.mutable_snapshot());
        } else if constexpr (std::is_same_v<T, NetworkObservationAck>) {
            out.mutable_network_observation_ack()->set_sequence(value.sequence);
        } else if constexpr (std::is_same_v<T, PublishNetworkPolicyProof>) {
            auto& body = *out.mutable_publish_network_policy_proof();
            write(value.session, *body.mutable_session());
            write(value.snapshot, *body.mutable_snapshot());
            body.set_apply_id(bytes_string(value.snapshot.policy->apply));
            body.set_tunnel_open(value.snapshot.policy->tunnel_open);
        } else if constexpr (std::is_same_v<T, NetworkPolicyProofAck>) {
            out.mutable_network_policy_proof_ack()->set_sequence(value.sequence);
        } else if constexpr (std::is_same_v<T, GetNetworkObservation>) {
            write(value.expected, *out.mutable_get_network_observation()->mutable_expected());
        } else if constexpr (std::is_same_v<T, NetworkObservationView>) {
            auto& body = *out.mutable_network_observation_view();
            if (value.snapshot) { write(*value.snapshot, *body.mutable_snapshot()); }
            if (value.stale_sampled_ns) { body.set_stale_sampled_ns(*value.stale_sampled_ns); }
        } else if constexpr (std::is_same_v<T, WanOperationRequest>) {
            auto& body = *out.mutable_wan_operation_request();
            body.set_operation(bytes_string(value.operation));
            body.set_account(value.account);
            if (value.expected_etag) { body.set_expected_etag(bytes_string(*value.expected_etag)); }
            if (value.change) { write(*value.change, *body.mutable_change()); }
        } else if constexpr (std::is_same_v<T, WanOperationReply>) {
            auto& body = *out.mutable_wan_operation_reply();
            body.set_operation(bytes_string(value.operation));
            body.set_state(static_cast<std::uint32_t>(value.state));
            if (value.candidate_revision) { body.set_candidate_revision(*value.candidate_revision); }
            if (value.restored_revision) { body.set_restored_revision(*value.restored_revision); }
        }
        else if constexpr (std::is_same_v<T, Unavailable>) { write(value, *out.mutable_unavailable()); }
        else if constexpr (std::is_same_v<T, Error>) { write_error(value, *out.mutable_error()); }
        else if constexpr (std::is_same_v<T, CredentialBundleReply>) {
            auto& descriptor = *out.mutable_credential_bundle_reply();
            descriptor.set_version(value.descriptor.version);
            descriptor.set_total_bytes(value.descriptor.total_bytes);
            descriptor.set_sha256(reinterpret_cast<const char*>(value.descriptor.sha256.data()), value.descriptor.sha256.size());
            descriptor.set_generation(value.generation);
            descriptor.set_credential_ref(value.credential_ref);
            descriptor.set_trust_ref(value.trust_ref);
        } else if constexpr (std::is_same_v<T, CredentialBundleRequest>) {
            write(value, *out.mutable_credential_bundle_request());
        } else if constexpr (std::is_same_v<T, CredentialBundleAckRequest>) {
            write(value, *out.mutable_credential_bundle_ack_request());
        } else if constexpr (std::is_same_v<T, CredentialBundleAckReply>) {
            write(value, *out.mutable_credential_bundle_ack_reply());
        } else if constexpr (std::is_same_v<T, GetPollingConfig>) {
            out.mutable_get_polling_config()->set_runtime_instance(bytes_string(value.runtime));
            out.mutable_get_polling_config()->set_confirmed(value.confirmed);
        } else if constexpr (std::is_same_v<T, PollingConfig>) {
            auto& body = *out.mutable_polling_config();
            write(value.key, *body.mutable_key());
            body.set_hardware_sha256(bytes_string(value.hardware));
            body.set_document(value.document);
            body.set_phase(static_cast<wire::ApplyPhase>(value.phase));
            body.set_confirmed(value.confirmed);
        } else if constexpr (std::is_same_v<T, SubmitPollingReceipt>) {
            write(value.receipt, *out.mutable_submit_polling_receipt());
        } else if constexpr (std::is_same_v<T, PollingReceiptAck>) {
            write(value.receipt, *out.mutable_polling_receipt_ack()->mutable_receipt());
        } else if constexpr (std::is_same_v<T, GetTimeStatus>) {
            out.mutable_get_time_status();
        } else if constexpr (std::is_same_v<T, TimeStatus>) {
            out.mutable_time_status()->set_document(time::encode_snapshot(value.snapshot));
        } else if constexpr (std::is_same_v<T, GetConfigCatalog>) {
            write(value, *out.mutable_get_config_catalog());
        } else if constexpr (std::is_same_v<T, ConfigCatalog>) {
            write(value, *out.mutable_config_catalog());
        } else if constexpr (std::is_same_v<T, ArchiveCatalogQuery>) {
            write(value, *out.mutable_archive_catalog_query());
        } else if constexpr (std::is_same_v<T, ArchiveCatalogReply>) {
            write(value, *out.mutable_archive_catalog_reply());
        } else if constexpr (std::is_same_v<T, BranchRequest>) {
            write(value, *out.mutable_branch_request());
        } else if constexpr (std::is_same_v<T, BranchReply>) {
            write(value, *out.mutable_branch_reply());
        } else if constexpr (std::is_same_v<T, GetAlarmView>) {
            out.mutable_get_alarm_view();
        } else if constexpr (std::is_same_v<T, AlarmView>) {
            auto& body = *out.mutable_alarm_view();
            body.set_manager_epoch(bytes_string(value.manager_epoch));
            if (value.active) {
                auto& active = *body.mutable_active();
                active.set_rule_id(value.active->rule_id);
                active.set_rule_revision(value.active->rule_revision);
                active.set_occurrence_id(value.active->occurrence_id);
                active.set_acknowledged(value.active->acknowledged);
            }
            if (value.reading) {
                auto& reading = *body.mutable_reading();
                reading.set_production_kw_bits(std::bit_cast<std::uint32_t>(value.reading->production_kw));
                reading.set_oldest_ns(value.reading->oldest_ns);
                reading.set_valid_until_ns(value.reading->valid_until_ns);
            }
        } else if constexpr (std::is_same_v<T, AlarmAckRequest>) {
            auto& body = *out.mutable_alarm_ack_request();
            body.set_manager_epoch(bytes_string(value.manager_epoch));
            body.set_rule_id(value.rule_id);
            body.set_occurrence_id(value.occurrence_id);
            body.set_account(value.account);
        } else if constexpr (std::is_same_v<T, AlarmAckReply>) {
            out.mutable_alarm_ack_reply()->set_outcome(static_cast<std::uint32_t>(value.outcome));
        }
    }, m.payload);
    return out;
}
Payload read_payload(const wire::Envelope& in) {
    switch (static_cast<int>(in.payload_case())) {
    case 32: return read(in.hello_request());
    case 33: return read(in.hello_reply());
    case 20: {
        const auto& body = in.publish_network_policy_proof();
        need(body.has_session() && body.has_snapshot() && body.has_apply_id() && body.has_tunnel_open());
        auto sample = read(body.snapshot());
        sample.policy = NetworkPolicyProof{bytes_value<16>(body.apply_id()), body.tunnel_open()};
        return PublishNetworkPolicyProof{read(body.session()), std::move(sample)};
    }
    case 21: {
        const auto& body = in.network_policy_proof_ack();
        need(body.has_sequence());
        return NetworkPolicyProofAck{body.sequence()};
    }
    case 26: {
        const auto& body = in.publish_network_observation();
        need(body.has_session() && body.has_snapshot());
        return PublishNetworkObservation{read(body.session()), read(body.snapshot())};
    }
    case 27: {
        const auto& body = in.network_observation_ack();
        need(body.has_sequence());
        return NetworkObservationAck{body.sequence()};
    }
    case 28: {
        const auto& body = in.get_network_observation();
        need(body.has_expected());
        return GetNetworkObservation{read(body.expected())};
    }
    case 29: {
        const auto& body = in.network_observation_view();
        return NetworkObservationView{body.has_snapshot() ? std::optional{read(body.snapshot())} : std::nullopt,
            body.has_stale_sampled_ns() ? std::optional{body.stale_sampled_ns()} : std::nullopt};
    }
    case 30: {
        const auto& body = in.wan_operation_request();
        need(body.has_operation() && body.has_account());
        return WanOperationRequest{bytes_value<16>(body.operation()), body.account(),
            body.has_expected_etag() ? std::optional{bytes_value<32>(body.expected_etag())} : std::nullopt,
            body.has_change() ? std::optional{read(body.change())} : std::nullopt};
    }
    case 31: {
        const auto& body = in.wan_operation_reply();
        need(body.has_operation() && body.has_state());
        return WanOperationReply{bytes_value<16>(body.operation()), enumeration<WanOperationState>(static_cast<int>(body.state()), 14),
            body.has_candidate_revision() ? std::optional{body.candidate_revision()} : std::nullopt,
            body.has_restored_revision() ? std::optional{body.restored_revision()} : std::nullopt};
    }
    case 34: return GetOwnerStatus{};
    case 35: return read(in.owner_status());
    case 36: return read(in.get_desired());
    case 37: return read(in.desired());
    case 38: return OpenParticipant{};
    case 39: return read(in.participant_session());
    case 40: return GetApply{read(in.get_apply())};
    case 41: return read(in.apply_delivery());
    case 42: return read(in.submit_receipt());
    case 43: return read(in.receipt_ack());
    case 44: return CloseParticipant{read(in.close_participant())};
    case 45: return read(in.close_ack());
    case 46: return read(in.unavailable());
    case 47: return read_error(in.error());
    case 48: {
        const auto& descriptor = in.credential_bundle_reply();
        need(descriptor.has_version() && descriptor.has_total_bytes() && descriptor.has_sha256() &&
            descriptor.sha256().size() == credential_bundle_sha256_bytes && descriptor.has_generation() &&
            descriptor.has_credential_ref() && descriptor.has_trust_ref());
        CredentialBundleDescriptor value;
        value.version = descriptor.version();
        value.total_bytes = descriptor.total_bytes();
        std::memcpy(value.sha256.data(), descriptor.sha256().data(), value.sha256.size());
        return CredentialBundleReply{descriptor.generation(), descriptor.credential_ref(), descriptor.trust_ref(), value};
    }
    case 49: return read(in.credential_bundle_request());
    case 50: return read(in.credential_bundle_ack_request());
    case 51: return read(in.credential_bundle_ack_reply());
    case 52: {
        const auto& body = in.get_polling_config();
        need(body.has_runtime_instance() && body.has_confirmed());
        return GetPollingConfig{bytes_value<16>(body.runtime_instance()), body.confirmed()};
    }
    case 53: {
        const auto& body = in.polling_config();
        need(body.has_key() && body.has_hardware_sha256() && body.has_document() && body.has_phase() && body.has_confirmed());
        return PollingConfig{read(body.key()), bytes_value<32>(body.hardware_sha256()), body.document(),
            enumeration<ApplyPhase>(body.phase(), 6), body.confirmed()};
    }
    case 54: return SubmitPollingReceipt{read(in.submit_polling_receipt())};
    case 55:
        need(in.polling_receipt_ack().has_receipt());
        return PollingReceiptAck{read(in.polling_receipt_ack().receipt())};
    case 56: return GetTimeStatus{};
    case 57: {
        need(in.time_status().has_document());
        const auto parsed = time::decode_snapshot(in.time_status().document());
        need(parsed.has_value()); return TimeStatus{*parsed};
    }
    case 58: return read(in.get_config_catalog());
    case 59: return read(in.config_catalog());
    case 60: return read(in.archive_catalog_query());
    case 61: return read(in.archive_catalog_reply());
    case 62: return read(in.branch_request());
    case 63: return read(in.branch_reply());
    case 16: return GetAlarmView{};
    case 17: {
        const auto& body = in.alarm_view();
        need(body.has_manager_epoch());
        AlarmView view{bytes_value<16>(body.manager_epoch()), {}, {}};
        if (body.has_active()) {
            const auto& active = body.active();
            need(active.has_rule_id() && active.has_rule_revision() && active.has_occurrence_id() && active.has_acknowledged());
            view.active = AlarmOccurrence{active.rule_id(), active.rule_revision(), active.occurrence_id(), active.acknowledged()};
        }
        if (body.has_reading()) {
            const auto& reading = body.reading();
            need(reading.has_production_kw_bits() && reading.has_oldest_ns() && reading.has_valid_until_ns());
            view.reading = AlarmReading{std::bit_cast<float>(reading.production_kw_bits()), reading.oldest_ns(), reading.valid_until_ns()};
        }
        return view;
    }
    case 18: {
        const auto& body = in.alarm_ack_request();
        need(body.has_manager_epoch() && body.has_rule_id() && body.has_occurrence_id() && body.has_account());
        return AlarmAckRequest{bytes_value<16>(body.manager_epoch()), body.rule_id(), body.occurrence_id(), body.account()};
    }
    case 19: {
        const auto& body = in.alarm_ack_reply();
        need(body.has_outcome() && body.outcome() > 0 && body.outcome() <= 4);
        return AlarmAckReply{static_cast<AlarmAckOutcome>(body.outcome())};
    }
    default: throw Invalid{};
    }
}
bool ascii(std::string_view s, bool binding = false) {
    if (s.empty() || s.size() > 64) { return false; }
    const auto base = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    if (binding && !base(s.front())) { return false; }
    return std::all_of(s.begin(), s.end(), [&](char c) { return base(c) || c == '_' || c == '-' ||
        (!binding && (c == '.' || (c >= 'A' && c <= 'Z'))); });
}
bool credential_reference(std::string_view value) {
    const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    return !value.empty() && value.size() <= 64 && lower(value.front()) &&
        std::all_of(value.begin(), value.end(), [&](char c) { return lower(c) || digit(c) || c == '_' || c == '-'; });
}
bool schema_token(std::string_view s) {
    return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}
bool document_name(std::string_view s) {
    return ascii(s) && s.ends_with(".json") && s.size() > 5 && s.front() != '.' && s.find("..") == s.npos;
}
bool catalog_payload(const Payload& payload) {
    return std::holds_alternative<GetConfigCatalog>(payload) || std::holds_alternative<ConfigCatalog>(payload);
}
bool archive_payload(const Payload& payload) {
    return std::holds_alternative<ArchiveCatalogQuery>(payload) || std::holds_alternative<ArchiveCatalogReply>(payload);
}
bool valid(Limits x) { return x.request >= 512 && x.request <= branch_request_cap && x.reply >= 512 && x.reply <= reply_cap; }
void validate(const Version& v) { need(nonzero(v.store) && nonzero(v.epoch) && nonzero(v.generation) && v.revision && ascii(v.binding, true)); }
template<class E> bool known(E e, int max) { return static_cast<int>(e) >= 1 && static_cast<int>(e) <= max; }
void validate(const ArchiveCatalogData& x, const Header& h) {
    need(nonzero(x.producer) && x.sequence && x.sampled_ns >= 0 && x.sampled_ns <= h.sampled_ns &&
        x.valid_until_ns > h.sampled_ns && x.valid_until_ns - x.sampled_ns <= 500'000'000 && nonzero(x.hardware) &&
        nonzero(x.station) && x.common_address > 0 && x.common_address < 65535 && x.data_schema == 1);
    if (x.lineage) {
        const auto& row = *x.lineage;
        need(row.format == 1 && nonzero(row.branch) && known(row.origin, 2));
        need(row.origin == ArchiveOrigin::created ? !row.operation : present(row.operation));
    }
}
void validate(const OwnerStatus& s) {
    need(nonzero(s.instance) && s.revision && known(s.lifecycle, 6) && known(s.readiness, 8) && known(s.apply, 6) && known(s.reset, 5));
    if (s.current) { need(s.lifecycle == Lifecycle::running && s.readiness == Readiness::ready); validate(*s.current); }
}
void validate(const ParticipantSession& s) { need(nonzero(s.owner) && nonzero(s.epoch)); }
void validate(const Projection& p) {
    const auto d = projection_digest(p);
    need(d.successful() && *d.value == p.digest);
}
void validate(const DeliveryKey& d) {
    validate(d.session); validate(d.version);
    need(nonzero(d.apply) && nonzero(d.digest) && d.deadline_ns > 0);
}
void validate(const SubmitReceipt& r) { validate(r.key); need(r.sequence && known(r.outcome, 3)); }
bool feature_list(const std::vector<std::string>& list) {
    if (list.size() > limits::features) { return false; }
    std::set<std::string_view> unique;
    return std::all_of(list.begin(), list.end(), [&](const auto& s) { return ascii(s) && unique.insert(s).second; });
}
bool valid_branch_offer(const HelloRequest& h) {
    return !h.branch_request_bytes || (*h.branch_request_bytes==branch_request_cap &&
        std::find(h.supported.begin(),h.supported.end(),config_branches_v1)!=h.supported.end());
}
void validate(const BranchRecord& r) {
    need(nonzero(r.job) && nonzero(r.trace) && nonzero(r.source_branch) && nonzero(r.target_branch) &&
        r.source_branch!=r.target_branch && nonzero(r.reset_epoch) && r.reset_generation &&
        (!r.verified || (r.eligible && r.prepared)));
    if (!r.prepared) { return; }
    const auto& p=*r.prepared; const auto& l=p.limits;
    need(nonzero(p.inventory) && p.reserved_bytes && p.reserved_bytes<=l.quota_bytes &&
        l.document_bytes && l.generation_bytes>=l.document_bytes && l.manifest_bytes && l.record_bytes &&
        l.journal_bytes && l.retained_generations && l.retained_generations<=16 && l.operation_records &&
        l.quota_bytes>=l.generation_bytes && l.free_space_floor_bytes && !p.versions.empty() && p.versions.size()<=8);
    std::set<std::string_view> bindings; std::set<Uuid> generations;
    for (const auto& v:p.versions) {
        validate(v); need(v.revision==1 && v.store==p.versions.front().store && v.epoch==p.versions.front().epoch &&
            bindings.insert(v.binding).second && generations.insert(v.generation).second);
    }
}
void validate(const BranchMaintenance& r) {
    need(nonzero(r.operation)&&nonzero(r.job)&&nonzero(r.source_branch)&&nonzero(r.actor)&&nonzero(r.trace)&&nonzero(r.reset_epoch)&&
        nonzero(r.active_branch)&&r.reset_generation&&known(r.source,5));
    validate(r.expected);validate(r.active);
    if(r.release){need(nonzero(r.release->operation)&&nonzero(r.release->trace)&&r.release->operation!=r.operation&&!r.source_verified);}
    if(r.source_verified){need(!r.release&&r.source_branch==r.active_branch&&r.expected==r.active);}
}
void validate(const NetworkObservation& sample, std::int64_t sent_ns) {
    validate(sample.version);
    need(nonzero(sample.hardware) && sample.sequence && sample.sampled_ns >= 0 && sample.sampled_ns <= sent_ns &&
        sample.ports.size() <= config::site_config_max_ethernet_ports);
    std::set<std::string_view> ports;
    const auto valid_ip = [](const ObservedIpv4Address& ip) { return nonzero(ip) && ip.front() < 224; };
    for (const auto& port : sample.ports) {
        need(ascii(port.id) && ports.insert(port.id).second && port.address.has_value() == port.prefix.has_value());
        if (port.address) { need(valid_ip(*port.address) && *port.prefix >= 1 && *port.prefix <= 32); }
        if (port.gateway) { need(port.address && valid_ip(*port.gateway)); }
        if (port.lease_until_boot_ns) { need(port.address && *port.lease_until_boot_ns > 0); }
    }
    if (sample.dns) {
        const auto& dns = *sample.dns;
        need(dns.sampled_ns >= sample.sampled_ns && dns.sampled_ns <= sent_ns && dns.servers.size() <= 4 &&
            (!dns.source_port_id || ports.contains(*dns.source_port_id)) &&
            std::all_of(dns.servers.begin(), dns.servers.end(), valid_ip));
    }
}
void validate(const Message& m, MessageKind channel) {
    const auto& h = m.header;
    need(h.kind == channel && (channel == MessageKind::request || channel == MessageKind::reply));
    if (h.major != 1 || h.minor != 0) { throw Invalid{CodecError::unsupported_version}; }
    need(present(h.request_id) && present(h.client_instance) && nonzero(h.host_boot) && h.clock.mode == ClockMode::time_namespace &&
         h.clock.namespace_device && h.clock.namespace_inode && *h.clock.namespace_inode && h.sampled_ns >= 0 && h.deadline_ns && !h.sequence);
    need(*h.deadline_ns > h.sampled_ns && *h.deadline_ns - h.sampled_ns <= limits::max_ttl_ns);
    const auto index = m.payload.index();
    const bool request = channel == MessageKind::request;
    if (request) {
        need(((index < 14 && index % 2 == 0) || index == 17 || index == 18 || index == 20 || index == 22 || index == 24 || index == 26 || index == 28 || index == 30 ||
            std::holds_alternative<GetAlarmView>(m.payload) || std::holds_alternative<AlarmAckRequest>(m.payload) ||
            std::holds_alternative<PublishNetworkObservation>(m.payload) ||
            std::holds_alternative<PublishNetworkPolicyProof>(m.payload) ||
            std::holds_alternative<GetNetworkObservation>(m.payload) ||
            std::holds_alternative<WanOperationRequest>(m.payload)) && !h.server_instance);
        need(index == 0 ? !h.expected_server : present(h.expected_server));
    } else { need((index % 2 == 1 || index == 14 || index == 16 || index == 19) &&
                  !h.expected_server && present(h.server_instance)); }
    std::visit([&h](const auto& x) {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, WanOperationRequest>) {
            need(nonzero(x.operation) && valid_alarm_account(x.account) && x.expected_etag.has_value() == x.change.has_value());
            if (x.change) {
                need(nonzero(*x.expected_etag) && x.change->role == EthernetRole::wan && ascii(x.change->port_id) &&
                    !std::holds_alternative<std::monostate>(x.change->ipv4));
                if (const auto* ip = std::get_if<StaticIpv4>(&x.change->ipv4)) {
                    need(ip->prefix >= 1 && ip->prefix <= 32 && ip->address.size() <= 15 &&
                        (!ip->gateway || ip->gateway->size() <= 15) &&
                        (!ip->dns || (ip->dns->size() <= 4 && std::all_of(ip->dns->begin(), ip->dns->end(),
                            [](const auto& address) { return address.size() <= 15; }))));
                }
            }
        } else if constexpr (std::is_same_v<T, WanOperationReply>) {
            need(nonzero(x.operation) && known(x.state, 14) && (!x.candidate_revision || *x.candidate_revision) &&
                (!x.restored_revision || *x.restored_revision) && (x.state != WanOperationState::rolled_back || x.restored_revision));
        } else if constexpr (std::is_same_v<T, PublishNetworkObservation> || std::is_same_v<T, PublishNetworkPolicyProof>) {
            validate(x.session);
            validate(x.snapshot, h.sampled_ns);
            if constexpr (std::is_same_v<T, PublishNetworkPolicyProof>) {
                need(x.snapshot.policy && nonzero(x.snapshot.policy->apply));
            } else { need(!x.snapshot.policy); }
        } else if constexpr (std::is_same_v<T, NetworkObservationAck> || std::is_same_v<T, NetworkPolicyProofAck>) {
            need(x.sequence != 0);
        } else if constexpr (std::is_same_v<T, GetNetworkObservation>) {
            validate(x.expected);
        } else if constexpr (std::is_same_v<T, NetworkObservationView>) {
            if (x.snapshot) { need(!x.stale_sampled_ns && !x.snapshot->policy); validate(*x.snapshot, h.sampled_ns); }
            if (x.stale_sampled_ns) { need(*x.stale_sampled_ns >= 0 && *x.stale_sampled_ns <= h.sampled_ns); }
        } else if constexpr (std::is_same_v<T, AlarmView>) {
            need(nonzero(x.manager_epoch));
            if (x.active) { need(x.active->rule_id && x.active->rule_revision && x.active->occurrence_id); }
            if (x.reading) {
                const auto& r = *x.reading;
                need(std::isfinite(r.production_kw) && r.oldest_ns >= 0 && r.oldest_ns <= h.sampled_ns &&
                    r.valid_until_ns > r.oldest_ns && r.valid_until_ns - r.oldest_ns <= 600'000'000);
            }
        } else if constexpr (std::is_same_v<T, AlarmAckRequest>) {
            need(nonzero(x.manager_epoch) && x.rule_id && x.occurrence_id && valid_alarm_account(x.account));
        } else if constexpr (std::is_same_v<T, AlarmAckReply>) {
            need(known(x.outcome, 4));
        } else if constexpr (std::is_same_v<T, BranchRequest>) {
            need(known(x.action,6) && nonzero(x.operation) && (!x.plan_sha256 || nonzero(*x.plan_sha256)));
            if (x.action==BranchAction::query||x.action==BranchAction::query_maintenance) { need(!x.trace && !x.plan&&!x.registry_revision&&!x.active_expected); }
            else { need(present(x.trace) && present(x.plan_sha256) && x.plan && !x.plan->empty() &&
                x.plan->size()<=branch_plan_cap && x.plan->find('\0')==std::string::npos); }
            if(x.action==BranchAction::hold_source||x.action==BranchAction::release_source){need(x.active_expected.has_value());validate(*x.active_expected);
                need(x.action==BranchAction::hold_source?x.registry_revision!=0:x.registry_revision==0);}
            else{need(!x.registry_revision&&!x.active_expected);}
        } else if constexpr (std::is_same_v<T, BranchReply>) {
            need(known(x.action,6) && nonzero(x.operation) && nonzero(x.producer) && known(x.disposition,4) &&
                x.sampled_ns>=0 && x.sampled_ns<=h.sampled_ns && (!x.plan_sha256 || nonzero(*x.plan_sha256)));
            if(source_maintenance_action(x.action)) {
                need(!x.record);
                if(x.disposition==BranchDisposition::admitted){need(x.action!=BranchAction::query_maintenance&&present(x.plan_sha256)&&!x.maintenance&&!x.registry_revision);}
                else {
                    need(x.action==BranchAction::query_maintenance&&x.maintenance.has_value()==x.plan_sha256.has_value());
                    if(x.disposition==BranchDisposition::observed){need(x.maintenance&&x.registry_revision);}
                    if(x.disposition==BranchDisposition::unknown){need(!x.maintenance);}
                    if(x.maintenance){need(x.registry_revision!=0);validate(*x.maintenance);need(x.disposition==BranchDisposition::observed||!x.maintenance->source_verified);}
                }
                return;
            }
            need(!x.registry_revision&&!x.maintenance);
            if (x.disposition==BranchDisposition::admitted) { need(x.action!=BranchAction::query && present(x.plan_sha256) && !x.record); }
            else {
                need(x.action==BranchAction::query && x.record.has_value()==x.plan_sha256.has_value());
                if (x.disposition==BranchDisposition::observed) { need(x.record.has_value()); }
                if (x.disposition==BranchDisposition::unknown) { need(!x.record); }
            }
            if (x.record) { validate(*x.record); need(x.disposition==BranchDisposition::observed || !x.record->verified); }
        } else if constexpr (std::is_same_v<T, ArchiveCatalogQuery>) {
            if (const auto* data = std::get_if<ArchiveCatalogData>(&x.action)) { validate(*data, h); }
            else {
                const auto& query = std::get<GetArchiveCatalog>(x.action);
                need((!query.expected_producer || present(query.expected_producer)) && (!query.expected_branch || present(query.expected_branch)));
            }
        } else if constexpr (std::is_same_v<T, ArchiveCatalogReply>) {
            if (const auto* data = std::get_if<ArchiveCatalogData>(&x.result)) { validate(*data, h); }
            else { const auto& ack = std::get<ArchiveCatalogAck>(x.result); need(nonzero(ack.producer) && ack.sequence); }
        } else if constexpr (std::is_same_v<T, GetConfigCatalog>) {
            need(known(x.owner, 3));
            if (x.expected) { validate(*x.expected); need(x.owner != CatalogOwner::time_policy || x.expected->binding == "time-policy-v1"); }
        } else if constexpr (std::is_same_v<T, ConfigCatalog>) {
            need(known(x.owner, 3) && nonzero(x.producer) && x.sequence && x.sampled_ns >= 0 && x.sampled_ns <= h.sampled_ns &&
                nonzero(x.hardware) && nonzero(x.content) && x.generation_metadata_format >= 1 && x.generation_metadata_format <= 2 &&
                x.store_metadata_format >= x.generation_metadata_format && x.store_metadata_format <= 3 && !x.documents.empty() && x.documents.size() <= 8);
            validate(x.current);
            std::string_view previous;
            for (const auto& row : x.documents) {
                need(document_name(row.name) && schema_token(row.schema_id) && schema_token(row.schema_version) && (previous.empty() || previous < row.name));
                previous = row.name;
            }
            if (x.owner == CatalogOwner::time_policy) {
                need(x.current.binding == "time-policy-v1" && x.generation_metadata_format == 2 && x.store_metadata_format >= 2 &&
                    x.documents.size() == 1 && x.documents[0] == CatalogDocumentSchema{"time.json", "sbk.config.time", "1"});
            }
            if (x.inventory) {
                const auto& inventory = *x.inventory;
                need(nonzero(inventory.digest) && inventory.binding_count >= 1 && inventory.binding_count <= 8 &&
                    inventory.generation_count >= 1 && inventory.generation_count <= 8 && inventory.began_ns >= 0 &&
                    inventory.began_ns <= x.sampled_ns && inventory.valid_until_ns > h.sampled_ns &&
                    inventory.valid_until_ns - inventory.began_ns <= 500'000'000 && inventory.valid_until_ns <= *h.deadline_ns &&
                    inventory.formats.size() >= 6 && inventory.formats.size() <= 16);
                std::string_view prior;
                for (const auto& format : inventory.formats) {
                    need(schema_token(format.id) && format.id.size() <= 64 && (prior.empty() || prior < format.id)); prior = format.id;
                    if (format.observed) { need(format.observed->minimum > 0 && format.observed->minimum <= format.observed->maximum && format.observed->maximum <= 65535); }
                }
            }
        } else if constexpr (std::is_same_v<T, TimeStatus>) {
            need(time::decode_snapshot(time::encode_snapshot(x.snapshot)).has_value());
        } else if constexpr (std::is_same_v<T, GetPollingConfig>) {
            need(nonzero(x.runtime));
        } else if constexpr (std::is_same_v<T, PollingConfig>) {
            validate(x.key);
            const auto digest = polling_document_digest(x.document);
            need(nonzero(x.hardware) && digest.successful() && *digest.value == x.key.digest && known(x.phase, 6));
        } else if constexpr (std::is_same_v<T, SubmitPollingReceipt> || std::is_same_v<T, PollingReceiptAck>) {
            validate(x.receipt);
        } else if constexpr (std::is_same_v<T, HelloRequest>) {
            need(x.min_minor <= x.max_minor && valid(x.limits) && x.limits.request<=request_cap &&
                valid_branch_offer(x) && feature_list(x.supported) && feature_list(x.required));
            for (const auto& f : x.required) { need(std::find(x.supported.begin(), x.supported.end(), f) != x.supported.end()); }
        } else if constexpr (std::is_same_v<T, HelloReply>) {
            need(valid(x.limits) && ascii(x.build_id) && feature_list(x.features) && (!x.owner || present(x.owner)));
            const bool branch=std::find(x.features.begin(),x.features.end(),config_branches_v1)!=x.features.end();
            need(branch?x.limits.request==branch_request_cap:x.limits.request<=request_cap);
            need(branch||std::find(x.features.begin(),x.features.end(),source_maintenance_v1)==x.features.end());
        } else if constexpr (std::is_same_v<T, OwnerStatus> || std::is_same_v<T, ParticipantSession> || std::is_same_v<T, SubmitReceipt>) {
            validate(x);
        } else if constexpr (std::is_same_v<T, GetDesired>) {
            need(known(x.kind, 2)); if (x.expected) { validate(*x.expected); }
        } else if constexpr (std::is_same_v<T, Desired>) {
            validate(x.owner); need(x.owner.current.has_value()); validate(x.projection);
        } else if constexpr (std::is_same_v<T, ApplyDelivery>) {
            validate(x.owner);
            if (x.delivery) {
                const auto& d = *x.delivery;
                validate(d.key); validate(d.projection);
                need(x.owner.apply == ApplyPhase::applying && x.owner.current == d.key.version && x.owner.instance == d.key.session.owner &&
                     d.key.digest == d.projection.digest && kind(d.projection) == ProjectionKind::network);
            }
        } else if constexpr (std::is_same_v<T, GetApply> || std::is_same_v<T, CloseAck> || std::is_same_v<T, CloseParticipant>) {
            validate(x.session);
        } else if constexpr (std::is_same_v<T, ReceiptAck>) {
            validate(x.receipt);
        } else if constexpr (std::is_same_v<T, Unavailable>) {
            need(known(x.reason, 2) && ((x.reason == UnavailableReason::owner_not_ready) == x.owner.has_value()));
            if (x.owner) { validate(*x.owner); }
        } else if constexpr (std::is_same_v<T, Error>) {
            need(known(x.code, 14) && (x.reason == Reason::none ||
                (x.code == ErrorCode::bad_request && (x.reason == Reason::receipt_stale || x.reason == Reason::receipt_conflict))));
        } else if constexpr (std::is_same_v<T, CredentialBundleReply>) {
            need(x.descriptor.version == credential_bundle_version &&
                x.descriptor.total_bytes >= credential_bundle_header_bytes +
                    credential_bundle_min_entries * (credential_bundle_entry_header_bytes + 1U) &&
                x.descriptor.total_bytes <= credential_bundle_max_bytes && x.generation != 0 &&
                credential_reference(x.credential_ref) && credential_reference(x.trust_ref));
        } else if constexpr (std::is_same_v<T, CredentialBundleRequest>) {
            need(x.generation != 0 && credential_reference(x.credential_ref) && credential_reference(x.trust_ref));
        } else if constexpr (std::is_same_v<T, CredentialBundleAckRequest> ||
                             std::is_same_v<T, CredentialBundleAckReply>) {
            need(x.generation != 0 && nonzero(x.delivery_id));
        }
    }, m.payload);
}
std::size_t cap(MessageKind channel, Limits l) {
    return channel == MessageKind::request ? std::min(l.request, branch_request_cap) : std::min(l.reply, reply_cap);
}
std::size_t payload_cap(const Payload& payload, MessageKind channel, Limits l) {
    const auto maximum=cap(channel,l);
    if (std::holds_alternative<PublishNetworkObservation>(payload) ||
        std::holds_alternative<PublishNetworkPolicyProof>(payload) ||
        std::holds_alternative<NetworkObservationView>(payload)) {
        return std::min<std::size_t>(maximum, network_observation_message_cap);
    }
    if (channel==MessageKind::request && !std::holds_alternative<BranchRequest>(payload)) { return std::min<std::size_t>(maximum,request_cap); }
    return std::holds_alternative<BranchReply>(payload)?std::min<std::size_t>(maximum,branch_reply_cap):maximum;
}
template<class T, class F> Result<T> checked(F&& call) noexcept {
    try { return {call(), {}}; }
    catch (const Invalid& error) { return {{}, error.error}; }
    catch (const std::bad_alloc&) { return {{}, CodecError::allocation_failed}; }
    catch (...) { return {{}, CodecError::malformed_wire}; }
}
}
Result<Message> decode(std::string_view bytes, MessageKind channel, Limits limits) noexcept {
    return checked<Message>([&] {
        if (bytes.empty() || bytes.size() > cap(channel, limits)) { throw Invalid{CodecError::resource_limit}; }
        detail::WireBudget budget;
        if (const auto error = detail::scan_wire(bytes, *wire::Envelope::descriptor(), 0, budget)) { throw Invalid{*error}; }
        if (budget.manager_config_catalog && bytes.size() > config_catalog_message_cap) { throw Invalid{CodecError::resource_limit}; }
        if (budget.manager_archive_catalog && bytes.size() > archive_catalog_message_cap) { throw Invalid{CodecError::resource_limit}; }
        if ((budget.manager_network_observation && bytes.size() > network_observation_message_cap) ||
            (channel==MessageKind::request && !budget.manager_config_branch && !budget.manager_network_observation && bytes.size()>request_cap) ||
            (channel==MessageKind::reply && budget.manager_config_branch && bytes.size()>branch_reply_cap)) { throw Invalid{CodecError::resource_limit}; }
        wire::Envelope in;
        need(in.ParseFromArray(bytes.data(), static_cast<int>(bytes.size())) && in.has_header() && in.has_family_marker() && in.family_marker() == marker);
        Message out{detail::read_header(in.header()), read_payload(in)};
        validate(out, channel);
        return out;
    });
}
Result<std::size_t> encoded_size(const Message& m, MessageKind channel, Limits limits) noexcept {
    return checked<std::size_t>([&] {
        validate(m, channel);
        const auto size = write(m).ByteSizeLong();
        if (size > payload_cap(m.payload, channel, limits) || (catalog_payload(m.payload) && size > config_catalog_message_cap) ||
            (archive_payload(m.payload) && size > archive_catalog_message_cap)) { throw Invalid{CodecError::resource_limit}; }
        return size;
    });
}
Result<std::size_t> encode_into(const Message& m, MessageKind channel, std::span<char> buffer, Limits limits) noexcept {
    return encoding::encode_frame(m, channel, limits, &buffer, [](void* context, std::size_t) {
        return *static_cast<std::span<char>*>(context);
    });
}
Result<std::size_t> encoding::encode_frame(const Message& m, MessageKind channel, Limits limits,
                                       void* context, AllocateFrame allocate) noexcept {
    return checked<std::size_t>([&] {
        validate(m, channel);
        const auto wire = write(m);
        const auto size = wire.ByteSizeLong();
        if (size > payload_cap(m.payload, channel, limits) || (catalog_payload(m.payload) && size > config_catalog_message_cap) ||
            (archive_payload(m.payload) && size > archive_catalog_message_cap)) { throw Invalid{CodecError::resource_limit}; }
        const auto buffer = allocate(context, size);
        if (size > buffer.size()) { throw Invalid{CodecError::resource_limit}; }
        need(wire.SerializeToArray(buffer.data(), static_cast<int>(size)));
        return size;
    });
}
std::optional<HelloReply> negotiate(const HelloRequest& in, std::string_view build, std::optional<Uuid> owner,
                                   bool credential_consumer, bool polling, bool time_read, bool config_catalog_read, bool archive_catalog, bool time_policy_catalog, bool storage_inventory, bool config_branches, bool source_maintenance, bool polling_lab_v2, bool mx05_alarms, bool network_observation, bool wan_operation, bool network_policy_proof) {
    if (in.min_minor != 0 || !valid(in.limits) || in.limits.request>request_cap || !valid_branch_offer(in) ||
        !ascii(build) || !feature_list(in.supported) || !feature_list(in.required)) { return {}; }
    HelloReply out{{}, in.limits, std::string(build), owner};
    out.limits.request = std::min(in.limits.request,request_cap);
    out.limits.reply = std::min(in.limits.reply, legacy_reply_cap);
    for (const auto f : features) {
        if (std::find(in.supported.begin(), in.supported.end(), f) != in.supported.end()) { out.features.emplace_back(f); }
    }
    for (const auto f : {desired_network_v2, apply_network_v2}) {
        if (std::find(in.supported.begin(), in.supported.end(), f) != in.supported.end()) { out.features.emplace_back(f); }
    }
    if (credential_consumer && in.limits.reply >= credential_reply_cap &&
        std::find(in.supported.begin(), in.supported.end(), credential_delivery_v1) != in.supported.end()) {
        out.features.emplace_back(credential_delivery_v1);
        out.limits.reply = credential_reply_cap;
    }
    if (polling && std::find(in.supported.begin(), in.supported.end(), polling_v1) != in.supported.end()) {
        out.features.emplace_back(polling_v1);
        if (polling_lab_v2 && std::find(in.supported.begin(), in.supported.end(), polling_v2) != in.supported.end()) {
            out.features.emplace_back(polling_v2);
        }
    }
    if (time_read && std::find(in.supported.begin(), in.supported.end(), time_read_v1) != in.supported.end()) {
        out.features.emplace_back(time_read_v1);
    }
    if (config_catalog_read && std::find(in.supported.begin(), in.supported.end(), config_catalog_read_v1) != in.supported.end()) {
        out.features.emplace_back(config_catalog_read_v1);
    }
    if (archive_catalog && std::find(in.supported.begin(), in.supported.end(), archive_catalog_v1) != in.supported.end()) {
        out.features.emplace_back(archive_catalog_v1);
    }
    if (time_policy_catalog && config_catalog_read && std::find(in.supported.begin(), in.supported.end(), time_policy_catalog_v1) != in.supported.end()) {
        out.features.emplace_back(time_policy_catalog_v1);
    }
    if (storage_inventory && config_catalog_read && std::find(in.supported.begin(), in.supported.end(), storage_inventory_v1) != in.supported.end()) {
        out.features.emplace_back(storage_inventory_v1);
    }
    if (config_branches && in.branch_request_bytes==branch_request_cap &&
        std::find(in.supported.begin(),in.supported.end(),config_branches_v1)!=in.supported.end()) {
        out.features.emplace_back(config_branches_v1); out.limits.request=branch_request_cap;
        if(source_maintenance&&std::find(in.supported.begin(),in.supported.end(),source_maintenance_v1)!=in.supported.end()) {
            out.features.emplace_back(source_maintenance_v1);
        }
    }
    if (mx05_alarms && std::find(in.supported.begin(), in.supported.end(), mx05_alarms_v1) != in.supported.end()) {
        out.features.emplace_back(mx05_alarms_v1);
    }
    if (network_observation && std::find(in.supported.begin(), in.supported.end(), network_observed_v1) != in.supported.end()) {
        out.features.emplace_back(network_observed_v1);
    }
    if (wan_operation && std::find(in.supported.begin(), in.supported.end(), wan_operation_v1) != in.supported.end()) {
        out.features.emplace_back(wan_operation_v1);
    }
    if (network_observation && network_policy_proof &&
        std::ranges::find(out.features, network_observed_v1) != out.features.end() &&
        std::ranges::find(out.features, apply_network_v2) != out.features.end() &&
        std::ranges::find(in.supported, network_policy_proof_v1) != in.supported.end()) {
        out.features.emplace_back(network_policy_proof_v1);
    }
    for (const auto& f : in.required) { if (std::find(out.features.begin(), out.features.end(), f) == out.features.end()) { return {}; } }
    return out;
}
bool correlates(const Message& request, const Message& reply) noexcept {
    const auto& a = request.header;
    const auto& b = reply.header;
    if (!(a.client_instance == b.client_instance && a.request_id == b.request_id && a.deadline_ns == b.deadline_ns &&
          a.host_boot == b.host_boot && a.clock == b.clock && b.sampled_ns >= a.sampled_ns)) { return false; }
    if (const auto* error = std::get_if<Error>(&reply.payload); error && error->code == ErrorCode::server_changed) { return true; }
    if (a.expected_server && a.expected_server != b.server_instance) { return false; }
    if (std::holds_alternative<Error>(reply.payload) || std::holds_alternative<Unavailable>(reply.payload)) { return true; }
    if (const auto* credential = std::get_if<CredentialBundleRequest>(&request.payload)) {
        const auto* response = std::get_if<CredentialBundleReply>(&reply.payload);
        return response && credential->generation == response->generation &&
            credential->credential_ref == response->credential_ref && credential->trust_ref == response->trust_ref;
    }
    if (const auto* ack = std::get_if<CredentialBundleAckRequest>(&request.payload)) {
        const auto* response = std::get_if<CredentialBundleAckReply>(&reply.payload);
        return response && ack->delivery_id == response->delivery_id && ack->generation == response->generation;
    }
    if (reply.payload.index() != request.payload.index() + 1) { return false; }
    if (const auto* operation = std::get_if<WanOperationRequest>(&request.payload)) {
        return operation->operation == std::get<WanOperationReply>(reply.payload).operation;
    }
    if (const auto* publish = std::get_if<PublishNetworkObservation>(&request.payload)) {
        return publish->snapshot.sequence == std::get<NetworkObservationAck>(reply.payload).sequence;
    }
    if (const auto* publish = std::get_if<PublishNetworkPolicyProof>(&request.payload)) {
        return publish->snapshot.sequence == std::get<NetworkPolicyProofAck>(reply.payload).sequence;
    }
    if (const auto* read = std::get_if<GetNetworkObservation>(&request.payload)) {
        const auto& view = std::get<NetworkObservationView>(reply.payload);
        return !view.snapshot || view.snapshot->version == read->expected;
    }
    if (const auto* query=std::get_if<BranchRequest>(&request.payload)) {
        const auto& response=std::get<BranchReply>(reply.payload);
        return query->action==response.action && query->operation==response.operation &&
            (response.disposition==BranchDisposition::unknown || !query->plan_sha256 || query->plan_sha256==response.plan_sha256) &&
            response.sampled_ns>=a.sampled_ns && response.sampled_ns<=b.sampled_ns;
    }
    if (const auto* query = std::get_if<ArchiveCatalogQuery>(&request.payload)) {
        const auto& response = std::get<ArchiveCatalogReply>(reply.payload);
        if (const auto* published = std::get_if<ArchiveCatalogData>(&query->action)) {
            const auto* ack = std::get_if<ArchiveCatalogAck>(&response.result);
            return ack && ack->producer == published->producer && ack->sequence == published->sequence;
        }
        const auto* data = std::get_if<ArchiveCatalogData>(&response.result);
        const auto& read = std::get<GetArchiveCatalog>(query->action);
        return data && (!read.expected_producer || *read.expected_producer == data->producer) &&
            (!read.expected_branch || (data->lineage && *read.expected_branch == data->lineage->branch)) &&
            data->sampled_ns <= b.sampled_ns && data->valid_until_ns > b.sampled_ns;
    }
    if (const auto* catalog = std::get_if<GetConfigCatalog>(&request.payload)) {
        const auto& response = std::get<ConfigCatalog>(reply.payload);
        return catalog->owner == response.owner && (!catalog->expected || catalog->expected == response.current) &&
            response.sampled_ns >= a.sampled_ns && response.sampled_ns <= b.sampled_ns &&
            catalog->storage_inventory == response.inventory.has_value() && (!response.inventory ||
            (a.deadline_ns && response.inventory->began_ns >= a.sampled_ns && response.inventory->valid_until_ns > b.sampled_ns &&
             response.inventory->valid_until_ns <= *a.deadline_ns));
    }
    if (const auto* polling = std::get_if<GetPollingConfig>(&request.payload)) {
        const auto& response = std::get<PollingConfig>(reply.payload);
        return response.key.session.epoch == polling->runtime && response.confirmed == polling->confirmed;
    }
    if (const auto* receipt = std::get_if<SubmitPollingReceipt>(&request.payload)) {
        return receipt->receipt == std::get<PollingReceiptAck>(reply.payload).receipt;
    }
    if (const auto* desired = std::get_if<GetDesired>(&request.payload)) {
        const auto& observed = std::get<Desired>(reply.payload);
        return desired->kind == kind(observed.projection) && (!desired->expected || desired->expected == observed.owner.current);
    }
    if (const auto* apply = std::get_if<GetApply>(&request.payload)) {
        const auto& observed = std::get<ApplyDelivery>(reply.payload);
        return observed.owner.instance == apply->session.owner &&
            (!observed.delivery || (observed.delivery->key.session == apply->session &&
                observed.delivery->key.deadline_ns - b.sampled_ns > limits::age_guard_ns));
    }
    if (const auto* receipt = std::get_if<SubmitReceipt>(&request.payload)) {
        return *receipt == std::get<ReceiptAck>(reply.payload).receipt;
    }
    if (const auto* close = std::get_if<CloseParticipant>(&request.payload)) {
        return close->session == std::get<CloseAck>(reply.payload).session;
    }
    return true;
}
bool valid_archive_catalog(const ArchiveCatalogData& data, std::int64_t observed_ns) noexcept {
    const auto checked_value = checked<bool>([&] { Header h; h.sampled_ns = observed_ns; validate(data, h); return true; });
    return checked_value.value.value_or(false);
}
}
