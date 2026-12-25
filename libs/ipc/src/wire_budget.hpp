#pragma once
#include <sbk_edge/ipc/types.hpp>

#include <google/protobuf/descriptor.h>
#include <array>
#include <limits>
#include <string_view>

namespace sbk::edge::ipc::detail {
// Allocation-free scan before the generated parser. Limits apply to the whole
// envelope, including unknown fields; singular/oneof merge ambiguity is denied.
class WireReader {
public:
    explicit WireReader(std::string_view bytes) : bytes_(bytes) {}
    bool empty() const { return bytes_.empty(); }
    bool varint(std::uint64_t& value) {
        value = 0;
        for (unsigned i = 0; i < 10; ++i) {
            if (bytes_.empty()) { return false; }
            const auto byte = static_cast<unsigned char>(bytes_.front()); bytes_.remove_prefix(1);
            if (i == 9 && byte > 1) { return false; }
            value |= static_cast<std::uint64_t>(byte & 0x7fU) << (7U * i);
            if ((byte & 0x80U) == 0) { return true; }
        }
        return false;
    }
    bool block(std::size_t length, std::string_view& out) {
        if (length > bytes_.size()) { return false; }
        out = bytes_.substr(0, length); bytes_.remove_prefix(length); return true;
    }
    bool sized_block(std::string_view& out) {
        std::uint64_t length{};
        return varint(length) && length <= bytes_.size() && block(static_cast<std::size_t>(length), out);
    }
private:
    std::string_view bytes_;
};
struct WireBudget {
    std::size_t fields{}, unknown{};
    bool manager_config_catalog{}, manager_archive_catalog{}, manager_config_branch{}, manager_network_observation{};
};
inline std::optional<CodecError> scan_wire(std::string_view bytes, const google::protobuf::Descriptor& descriptor,
                                         int depth, WireBudget& budget, bool strict = false) {
    using Field = google::protobuf::FieldDescriptor;
    const bool catalog = descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.GetConfigCatalog" ||
        descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.ConfigCatalog";
    budget.manager_config_catalog = budget.manager_config_catalog || catalog;
    const bool archive = descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.ArchiveCatalogQuery" ||
        descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.ArchiveCatalogReply";
    budget.manager_archive_catalog = budget.manager_archive_catalog || archive;
    const bool branch = descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.BranchRequest" ||
        descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.BranchReply";
    budget.manager_config_branch = budget.manager_config_branch || branch;
    const auto& name = descriptor.full_name();
    const bool observation_frame = name == "sbk.edge.ipc.manager_config.v1.PublishNetworkObservation" ||
        name == "sbk.edge.ipc.manager_config.v1.PublishNetworkPolicyProof" ||
        name == "sbk.edge.ipc.manager_config.v1.NetworkObservationView";
    budget.manager_network_observation = budget.manager_network_observation || observation_frame;
    strict = strict || catalog || archive || branch || name == "sbk.edge.ipc.manager_config.v1.NetworkV2" ||
        observation_frame || name == "sbk.edge.ipc.manager_config.v1.GetNetworkObservation" ||
        name == "sbk.edge.ipc.manager_config.v1.NetworkObservationAck" ||
        name == "sbk.edge.ipc.manager_config.v1.WanOperationRequest" || name == "sbk.edge.ipc.manager_config.v1.WanOperationReply";
    if (depth > limits::recursion || descriptor.field_count() > 64 || descriptor.oneof_decl_count() > 64) {
        return CodecError::resource_limit;
    }
    std::array<std::size_t, 64> counts{};
    std::array<bool, 64> oneofs{};
    WireReader reader(bytes);
    while (!reader.empty()) {
        if (++budget.fields > limits::fields) { return CodecError::resource_limit; }
        std::uint64_t tag{};
        if (!reader.varint(tag) || tag >> 3 == 0 || tag >> 3 > 536870911U) { return CodecError::malformed_wire; }
        const auto type = tag & 7U;
        if (type != 0 && type != 1 && type != 2 && type != 5) { return CodecError::malformed_wire; }
        const auto* field = descriptor.FindFieldByNumber(static_cast<int>(tag >> 3));
        if (field) {
            auto& count = counts[static_cast<std::size_t>(field->index())]; ++count;
            if (!field->is_repeated() && count > 1) { return CodecError::malformed_wire; }
            if (field->containing_oneof()) {
                auto& seen = oneofs[static_cast<std::size_t>(field->containing_oneof()->index())];
                if (seen) { return CodecError::malformed_wire; } seen = true;
            }
            if (field->is_repeated()) {
                const auto cap = field->full_name() == "sbk.edge.ipc.runtime_read.v1.Snapshot.resources" ? limits::resources :
                    field->full_name() == "sbk.edge.ipc.runtime_read.v1.TelemetrySnapshot.fields" ? northbound::evn_metric_count :
                    (field->full_name() == "sbk.edge.ipc.manager_config.v1.Network.ports" ||
                     field->full_name() == "sbk.edge.ipc.manager_config.v1.NetworkObservation.ports") ? 64U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.ConfigCatalog.documents" ? 8U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.ConfigStorageInventory.formats" ? 16U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.BranchPrepared.versions" ? 8U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.NetworkV2.protected_destinations" ? 16U :
                    (field->full_name() == "sbk.edge.ipc.manager_config.v1.Dns.address" ||
                     field->full_name() == "sbk.edge.ipc.manager_config.v1.ObservedNetworkDns.servers") ? 4U : limits::features;
                if (count > cap) { return CodecError::resource_limit; }
            }
            const bool length_delimited = field->type() == Field::TYPE_MESSAGE || field->type() == Field::TYPE_STRING || field->type() == Field::TYPE_BYTES;
            if (type != (length_delimited ? 2U : 0U)) { return CodecError::malformed_wire; }
        } else {
            // Future payload tags occupy 16..63. An unknown oneof member must
            // not leave an older, known body looking like the selected payload.
            if (strict || (descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.Projection" &&
                           (tag >> 3) >= 5 && (tag >> 3) <= 15) ||
                ((descriptor.full_name() == "sbk.edge.ipc.runtime_read.v1.Envelope" ||
                  descriptor.full_name() == "sbk.edge.ipc.manager_config.v1.Envelope") && (tag >> 3) >= 16 && (tag >> 3) <= 63)) {
                return CodecError::invalid_message;
            }
            if (++budget.unknown > limits::unknown_fields) { return CodecError::resource_limit; }
        }
        if (type == 0) {
            std::uint64_t value{};
            if (!reader.varint(value)) { return CodecError::malformed_wire; }
            if (field && ((field->type() == Field::TYPE_BOOL && value > 1) ||
                (field->type() == Field::TYPE_UINT32 && value > std::numeric_limits<std::uint32_t>::max()) ||
                (field->type() == Field::TYPE_ENUM && value > 2147483647U))) { return CodecError::malformed_wire; }
        } else if (type == 2) {
            std::string_view block;
            if (!reader.sized_block(block)) { return CodecError::malformed_wire; }
            if (field && field->type() == Field::TYPE_MESSAGE) {
                if (const auto error = scan_wire(block, *field->message_type(), depth + 1, budget, strict)) { return error; }
            } else if (field) {
                const bool archive_id = field->type() == Field::TYPE_BYTES && field->full_name().starts_with("sbk.edge.ipc.manager_config.v1.Archive");
                const bool archive_expected = field->type() == Field::TYPE_BYTES && field->full_name().starts_with("sbk.edge.ipc.manager_config.v1.GetArchiveCatalog.");
                const auto cap = field->full_name() == "sbk.edge.ipc.manager_config.v1.BranchRequest.canonical_plan" ? 16U * 1024U :
                    (field->full_name().starts_with("sbk.edge.ipc.manager_config.v1.Branch") && field->name().ends_with("sha256")) ? 32U :
                    (field->full_name() == "sbk.edge.ipc.manager_config.v1.ArchiveCatalogData.hardware_sha256" ||
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.ConfigStorageInventory.inventory_sha256") ? 32U :
                    (archive_id || archive_expected) ? 16U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.TimeStatus.document" ? 2048U :
                    (field->full_name() == "sbk.edge.ipc.manager_config.v1.CatalogDocumentSchema.schema_id" ||
                     field->full_name() == "sbk.edge.ipc.manager_config.v1.CatalogDocumentSchema.schema_version") ? 128U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.PollingConfig.document" ? 16U * 1024U :
                    field->full_name() == "sbk.edge.ipc.manager_config.v1.Site.description" ? 512U :
                    (field->full_name() == "sbk.edge.ipc.manager_config.v1.IpsecConfig.local_identity" ||
                     field->full_name() == "sbk.edge.ipc.manager_config.v1.IpsecConfig.remote_identity") ? 253U :
                    field->name() == "reason" || field->full_name() == "sbk.edge.ipc.manager_config.v1.Site.display_name" ? 128U : limits::text_id;
                if (block.size() > cap) { return CodecError::resource_limit; }
            }
        } else {
            std::string_view skipped;
            if (!reader.block(type == 1 ? 8 : 4, skipped)) { return CodecError::malformed_wire; }
        }
    }
    return std::nullopt;
}
}  // namespace sbk::edge::ipc::detail
