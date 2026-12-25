#pragma once

#include "boot_effect_support.hpp"
#include "rauc_install_record.hpp"
#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/root_job_records.hpp>
#include <algorithm>
#include <limits>
#include <set>
#include <tuple>

namespace sbk::edge::rauc_lineage_checkpoint {
using namespace boot_effect_lab;
namespace retirement_record = boot_effect_record;
using Node = platform::FileNodeId;

struct RetiredReservation {
    std::uint32_t generation{};
    std::string job, record_id, metadata_id;
    update::RootJobRecordRetentionBinding records;
    update::RootConfigJobRetentionBinding metadata;
    bool operator==(const RetiredReservation&) const = default;
};

struct RetiredArchive {
    std::uint32_t generation{};
    std::string slot, manifest_sha256, job, operation, reference_sha256, bundle_job, bundle_sha256;
    std::uint64_t bundle_bytes{};
    Node references, references_lock, reference, archives, archives_lock, archive, archive_lock, bundle;
    bool operator==(const RetiredArchive&) const = default;
};

struct RetirementPlan {
    std::uint32_t previous_boundary{};
    std::vector<RetiredReservation> reservations;
    std::vector<RetiredArchive> archives;
    bool operator==(const RetirementPlan&) const = default;
};

inline Json encode_node(Node node) { return {{"device", node.device}, {"inode", node.inode}}; }

inline std::uint64_t unsigned_field(const Json& value) {
    need(value.is_number_unsigned(), "lineage retirement unsigned number");
    return value.get<std::uint64_t>();
}

inline std::uint32_t retirement_generation(const Json& value) {
    const auto number = unsigned_field(value);
    need(number < std::numeric_limits<std::uint32_t>::max(), "lineage retirement generation bounds");
    return static_cast<std::uint32_t>(number);
}

inline Node decode_node(const Json& value) {
    retirement_record::exact(value, {"device", "inode"});
    const Node out{unsigned_field(value.at("device")), unsigned_field(value.at("inode"))};
    need(out.inode != 0, "lineage retirement node");
    return out;
}

inline void distinct_nodes(std::initializer_list<Node> nodes) {
    const auto device = nodes.begin()->device;
    std::set<std::uint64_t> ids;
    for (const auto& node : nodes) {
        need(node.device == device && node.inode && ids.insert(node.inode).second, "lineage retirement node aliases");
    }
}

inline std::string retirement_id(const Json& value) {
    auto id = value.get<std::string>();
    need(retirement_record::hex(id, 32), "lineage retirement identity");
    return id;
}

inline std::string retirement_sha(const Json& value) {
    auto sha = value.get<std::string>();
    need(rauc_install_record::sha256(sha), "lineage retirement SHA-256");
    return sha;
}

inline std::array<unsigned char,32> retirement_digest(const Json& value) {
    const auto sha = retirement_sha(value);
    const auto nibble = [](char ch) { return static_cast<unsigned>(ch < 'a' ? ch-'0' : ch-'a'+10); };
    std::array<unsigned char,32> result{};
    for (std::size_t i=0; i<result.size(); ++i) {
        result[i] = static_cast<unsigned char>(nibble(sha[2*i])*16U + nibble(sha[2*i+1]));
    }
    return result;
}

inline Json encode_reservation(const RetiredReservation& row) {
    const auto& records=row.records;
    const auto& metadata=row.metadata;
    return {{"generation",row.generation},{"job",row.job},
        {"records",{{"id",row.record_id},{"container",encode_node(records.container)},
            {"container_lock",encode_node(records.container_lock)},{"reservation",encode_node(records.reservation)},
            {"reservation_lock",encode_node(records.reservation_lock)},{"manifest",encode_node(records.manifest)},
            {"manifest_sha256",hs(records.manifest_sha256)},{"records_sha256",hs(records.records_sha256)}}},
        {"metadata",{{"id",row.metadata_id},{"container",encode_node(metadata.container)},
            {"container_lock",encode_node(metadata.container_lock)},{"reservation",encode_node(metadata.reservation)},
            {"manifest",encode_node(metadata.manifest)},{"manifest_sha256",metadata.manifest_sha256}}}};
}

inline RetiredReservation decode_reservation(const Json& value) {
    retirement_record::exact(value,{"generation","job","records","metadata"});
    const auto& r=value.at("records");
    const auto& m=value.at("metadata");
    retirement_record::exact(r,{"id","container","container_lock","reservation","reservation_lock","manifest","manifest_sha256","records_sha256"});
    retirement_record::exact(m,{"id","container","container_lock","reservation","manifest","manifest_sha256"});
    RetiredReservation out{retirement_generation(value.at("generation")),retirement_id(value.at("job")),
        retirement_id(r.at("id")),retirement_id(m.at("id")),
        {decode_node(r.at("container")),decode_node(r.at("container_lock")),decode_node(r.at("reservation")),
         decode_node(r.at("reservation_lock")),decode_node(r.at("manifest")),retirement_digest(r.at("manifest_sha256")),
         retirement_digest(r.at("records_sha256"))},
        {decode_node(m.at("container")),decode_node(m.at("container_lock")),decode_node(m.at("reservation")),
         decode_node(m.at("manifest")),retirement_sha(m.at("manifest_sha256"))}};
    const auto& a=out.records;
    const auto& b=out.metadata;
    distinct_nodes({a.container,a.container_lock,a.reservation,a.reservation_lock,a.manifest});
    distinct_nodes({b.container,b.container_lock,b.reservation,b.manifest});
    need(out.record_id!=out.job && out.metadata_id!=out.job && a.container!=b.container,"lineage retirement reservation scope");
    return out;
}

inline Json encode_archive(const RetiredArchive& value) {
    return {{"generation",value.generation},{"slot",value.slot},{"manifest_sha256",value.manifest_sha256},
        {"job",value.job},{"operation",value.operation},{"reference_sha256",value.reference_sha256},
        {"bundle_job",value.bundle_job},{"bundle_sha256",value.bundle_sha256},{"bundle_bytes",value.bundle_bytes},
        {"references",encode_node(value.references)},{"references_lock",encode_node(value.references_lock)},
        {"reference",encode_node(value.reference)},{"archives",encode_node(value.archives)},
        {"archives_lock",encode_node(value.archives_lock)},{"archive",encode_node(value.archive)},
        {"archive_lock",encode_node(value.archive_lock)},{"bundle",encode_node(value.bundle)}};
}

inline RetiredArchive decode_archive(const Json& value) {
    retirement_record::exact(value,{"generation","slot","manifest_sha256","job","operation","reference_sha256",
        "bundle_job","bundle_sha256","bundle_bytes","references","references_lock","reference","archives",
        "archives_lock","archive","archive_lock","bundle"});
    RetiredArchive out{retirement_generation(value.at("generation")),value.at("slot").get<std::string>(),
        retirement_sha(value.at("manifest_sha256")),value.at("job").get<std::string>(),value.at("operation").get<std::string>(),
        retirement_sha(value.at("reference_sha256")),retirement_id(value.at("bundle_job")),retirement_sha(value.at("bundle_sha256")),
        unsigned_field(value.at("bundle_bytes")),decode_node(value.at("references")),decode_node(value.at("references_lock")),
        decode_node(value.at("reference")),decode_node(value.at("archives")),decode_node(value.at("archives_lock")),
        decode_node(value.at("archive")),decode_node(value.at("archive_lock")),decode_node(value.at("bundle"))};
    need(!out.slot.empty() && out.slot.size()<=64 && out.slot.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_")==out.slot.npos &&
        out.bundle_bytes && (out.generation ? retirement_record::hex(out.job,32)&&retirement_record::hex(out.operation,32) :
        out.job.empty()&&out.operation.empty()),"lineage retirement archive scope");
    distinct_nodes({out.references,out.references_lock,out.reference});
    distinct_nodes({out.archives,out.archives_lock,out.archive,out.archive_lock,out.bundle});
    return out;
}

inline Json encode_retirement(const RetirementPlan& plan) {
    auto reservations=Json::array(),archives=Json::array();
    for(const auto& reservation:plan.reservations){reservations.push_back(encode_reservation(reservation));}
    for(const auto& archive:plan.archives){archives.push_back(encode_archive(archive));}
    return {{"previous_boundary",plan.previous_boundary},{"reservations",std::move(reservations)},{"archives",std::move(archives)}};
}

inline RetirementPlan decode_retirement(const Json& value, std::uint32_t generation) {
    retirement_record::exact(value,{"previous_boundary","reservations","archives"});
    RetirementPlan plan{retirement_generation(value.at("previous_boundary")),{}, {}};
    const auto& reservations=value.at("reservations");
    const auto& archives=value.at("archives");
    need(plan.previous_boundary<=generation && reservations.is_array() && archives.is_array() &&
        reservations.size()<=32 && archives.size()<=4 && reservations.size()==generation-plan.previous_boundary &&
        (!reservations.empty()||!archives.empty()),"lineage retirement plan bounds");
    std::set<std::string> record_ids,metadata_ids,job_ids;
    auto expected=plan.previous_boundary;
    for (const auto& row:reservations) {
        auto decoded=decode_reservation(row);
        need(decoded.generation==++expected && record_ids.insert(decoded.record_id).second &&
            metadata_ids.insert(decoded.metadata_id).second && job_ids.insert(decoded.job).second,"lineage retirement reservation order");
        plan.reservations.push_back(std::move(decoded));
    }
    std::set<std::uint32_t> archived_generations;
    for (const auto& row:archives) {
        auto archive=decode_archive(row);
        need(archive.generation<=generation,"lineage retirement archive generation");
        if (!plan.archives.empty()) {
            const auto& previous=plan.archives.back();
            need(std::tie(previous.slot,previous.generation,previous.manifest_sha256)<
                std::tie(archive.slot,archive.generation,archive.manifest_sha256),"lineage retirement archive order");
        }
        if (archive.generation) {
            const auto job=std::ranges::find(plan.reservations,archive.generation,&RetiredReservation::generation);
            need(job!=plan.reservations.end() && job->job==archive.job && archived_generations.insert(archive.generation).second,
                "lineage retirement archive reservation binding");
        }
        plan.archives.push_back(std::move(archive));
    }
    return plan;
}
} // namespace sbk::edge::rauc_lineage_checkpoint
