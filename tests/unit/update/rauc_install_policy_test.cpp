#include "rauc_install_policy.hpp"
#include "rauc_image_manifest.hpp"
#include <gtest/gtest.h>

namespace {
using sbk::edge::rauc_install_lab::policy;
using Json = nlohmann::json;
Json fixture() { return {{"format", "sbk.edge.qemu.signed-install-policy"}, {"version", 1}, {"compatible", "sbk.edge.qemu.signed-install-lab"}, {"image_bytes", 64 * 1024 * 1024}, {"image_sha256", std::string(64, 'a')}, {"production_admission", false}}; }
TEST(RaucInstallPolicy, LabMetadataDoesNotGrantProductionAuthority) {
    auto value = fixture(); ASSERT_TRUE(policy(value.dump())); value["production_admission"] = true; EXPECT_FALSE(policy(value.dump())); value["production_admission"] = 0; EXPECT_FALSE(policy(value.dump()));
}
TEST(RaucInstallPolicy, RejectsUnknownDuplicateMissingAndOversize) {
    auto value = fixture(); value["admitted"] = true; EXPECT_FALSE(policy(value.dump())); value = fixture(); value.erase("image_sha256"); EXPECT_FALSE(policy(value.dump()));
    auto text = fixture().dump(); text.insert(1, "\"version\":1,"); EXPECT_FALSE(policy(text)); EXPECT_FALSE(policy(std::string(4097, ' ')));
}
TEST(RaucInstallPolicy, RejectsWrongLayoutVersionAndDigest) {
    for (const auto& replacement : {Json(0), Json(-1), Json(64 * 1024 * 1024 - 1), Json("67108864"), Json(std::numeric_limits<std::uint64_t>::max())}) { auto value = fixture(); value["image_bytes"] = replacement; EXPECT_FALSE(policy(value.dump())); }
    auto value = fixture(); value["version"] = 2; EXPECT_FALSE(policy(value.dump())); value = fixture(); value["image_sha256"] = std::string(64, '0'); EXPECT_FALSE(policy(value.dump())); value = fixture(); value["compatible"] = "board-unknown"; EXPECT_FALSE(policy(value.dump()));
}
Json installed() { return {{"event", "uboot_signed_install"}, {"version", 1}, {"operation", std::string(32, '1')}, {"boot", "11111111-1111-4111-8111-111111111111"}, {"candidate_sha256", std::string(64, 'a')}, {"active_sha256", std::string(64, 'b')}, {"image_bytes", 64 * 1024 * 1024},
    {"wrong_ca_denied", true}, {"tamper_denied", true}, {"inactive_written", true}, {"readback_verified", true}, {"readback_mode", "direct"}, {"child_quiesced", true}, {"boot_activation", false}, {"production_admission", false}, {"max_sampled_rauc_pss_kib", 8192}, {"min_sampled_mem_available_kib", 150000}}; }
TEST(RaucInstallReceipt, StrictHistoricalEvidenceDoesNotGrantProductionAuthority) {
    using sbk::edge::rauc_install_lab::receipt; EXPECT_TRUE(receipt(installed().dump()));
    for (const auto* field : {"wrong_ca_denied", "tamper_denied", "inactive_written", "readback_verified", "child_quiesced"}) { auto value = installed(); value[field] = false; EXPECT_FALSE(receipt(value.dump())); }
    for (const auto* field : {"boot_activation", "production_admission"}) { auto value = installed(); value[field] = true; EXPECT_FALSE(receipt(value.dump())); }
}
TEST(RaucInstallReceipt, RejectsDuplicateUnknownMalformedAndUnboundedRecords) {
    using sbk::edge::rauc_install_lab::receipt; auto text = installed().dump(); text.insert(1, "\"version\":1,"); EXPECT_FALSE(receipt(text)); EXPECT_FALSE(receipt(std::string(4097, ' ')));
    auto value = installed(); value["admitted"] = true; EXPECT_FALSE(receipt(value.dump())); value = installed(); value["boot"] = "foreign"; EXPECT_FALSE(receipt(value.dump())); value = installed(); value["readback_mode"] = "cached"; EXPECT_FALSE(receipt(value.dump())); value = installed(); value["max_sampled_rauc_pss_kib"] = std::numeric_limits<std::uint64_t>::max(); EXPECT_FALSE(receipt(value.dump()));
}
Json paired_policy() { auto value = fixture(); value.update(Json{{"version", 2}, {"image_bytes", 256 * 1024 * 1024}, {"compatible", "sbk.edge.qemu.paired-gateway-lab"}, {"layout", "qemu-slot-kernel-v1"}, {"kernel_sha256", std::string(64, 'c')}, {"kernel_release", "6.8.0-151-generic"}}); return value; }
TEST(RaucPairedPolicy, NewLayoutRequiresExplicitVersionAndKernelBinding) {
    EXPECT_TRUE(policy(paired_policy().dump()));
    for (const auto* field : {"layout", "kernel_sha256", "kernel_release"}) { auto value = paired_policy(); value.erase(field); EXPECT_FALSE(policy(value.dump())); }
    auto value = paired_policy(); value["version"] = 1; EXPECT_FALSE(policy(value.dump())); value = paired_policy(); value["image_bytes"] = 64 * 1024 * 1024; EXPECT_FALSE(policy(value.dump())); value = paired_policy(); value["kernel_release"] = "../bad"; EXPECT_FALSE(policy(value.dump()));
}
TEST(RaucPairedPolicy, ReceiptCannotSilentlyChangeLayoutOrKernelFields) {
    using sbk::edge::rauc_install_lab::receipt; auto value = installed(); value["version"] = 2; value["image_bytes"] = 256 * 1024 * 1024;
    for (const auto* field : {"layout", "kernel_sha256", "kernel_release"}) { value[field] = paired_policy().at(field); }
    EXPECT_TRUE(receipt(value.dump())); auto wrong = value; wrong["version"] = 1; EXPECT_FALSE(receipt(wrong.dump())); wrong = value; wrong.erase("kernel_sha256"); EXPECT_FALSE(receipt(wrong.dump())); wrong = value; wrong["image_bytes"] = 64 * 1024 * 1024; EXPECT_FALSE(receipt(wrong.dump()));
}
Json image_manifest() {
    Json result{{"format", "sbk.edge.qemu.slot-image"}, {"version", 1}, {"layout", "qemu-slot-kernel-v1"}, {"kernel", {{"path", "boot/Image"}, {"bytes", 1024}, {"sha256", std::string(64, 'c')}, {"release", "6.8.0-151-generic"}}}, {"applications", Json::array()}};
    for (const auto& [id, path] : sbk::edge::rauc_image_lab::applications) { result["applications"].push_back(Json{{"id", id}, {"path", path}, {"bytes", 1024}, {"sha256", std::string(64, 'd')}}); }
    return result;
}
Json gated_policy() {
    auto value=paired_policy(); value["version"]=3; value["reader_gate"]=true;
    value["reader_denials"]={{"missing",std::string(64,'1')},{"binding",std::string(64,'2')},{"unsupported",std::string(64,'3')},{"legacy",std::string(64,'4')}};
    value["reader_bundles"]={{"valid",std::string(64,'5')},{"badca",std::string(64,'6')},{"tampered",std::string(64,'7')},
        {"missing",std::string(64,'8')},{"binding",std::string(64,'9')},{"unsupported",std::string(64,'b')},{"legacy",std::string(64,'c')}};
    return value;
}
TEST(RaucCandidatePolicy, RequiresClosedImageAndWholeBundleBindingsWithoutBumpingReceipt) {
    ASSERT_TRUE(policy(gated_policy().dump()));
    EXPECT_EQ(sbk::edge::rauc_install_lab::receipt_version(gated_policy()),2U);
    EXPECT_EQ(sbk::edge::rauc_install_lab::receipt_version(fixture()),1U);
    for (const auto* field:{"reader_gate","reader_denials","reader_bundles"}) {
        auto value=gated_policy(); value.erase(field); EXPECT_FALSE(policy(value.dump()));
    }
    auto value=gated_policy(); value["reader_gate"]=false; EXPECT_FALSE(policy(value.dump()));
    value=gated_policy(); value["reader_denials"]["binding"]=value["reader_denials"]["missing"]; EXPECT_FALSE(policy(value.dump()));
    value=gated_policy(); value["reader_bundles"].erase("valid"); EXPECT_FALSE(policy(value.dump()));
    value=gated_policy(); value["reader_bundles"]["unknown"]=std::string(64,'f'); EXPECT_FALSE(policy(value.dump()));
    value=gated_policy(); value["reader_bundles"]["valid"]=true; EXPECT_FALSE(policy(value.dump()));
}
TEST(RaucCandidatePolicy, GenerationPolicyPinsJobManifestAndSingleBundle) {
    auto generation=paired_policy();
    generation.update(Json{{"version",4},{"reader_gate",true},{"job",std::string(32,'d')},
                           {"bundle_sha256",std::string(64,'e')},{"release_sha256",std::string(64,'f')}});
    ASSERT_TRUE(policy(generation.dump()));
    EXPECT_EQ(sbk::edge::rauc_install_lab::expected_bundle(generation,"valid"),generation.at("bundle_sha256"));
    EXPECT_ANY_THROW(sbk::edge::rauc_install_lab::expected_bundle(generation,"badca"));
    EXPECT_ANY_THROW(sbk::edge::rauc_install_lab::receipt_version(generation));
    for (const auto* key:{"job","bundle_sha256","release_sha256","reader_gate"}) {
        auto changed=generation; changed.erase(key); EXPECT_FALSE(policy(changed.dump()));
    }
    auto changed=generation; changed["reader_bundles"]=Json::object(); EXPECT_FALSE(policy(changed.dump()));
    changed=generation; changed["reader_gate"]=1; EXPECT_FALSE(policy(changed.dump()));
    changed=generation; changed["version"]=3; EXPECT_FALSE(policy(changed.dump()));
}
TEST(RaucPairedPolicy, RequiresAllActualApplicationFilesWithoutTraversalOrDuplicates) {
    using sbk::edge::rauc_image_lab::manifest; EXPECT_TRUE(manifest(image_manifest().dump())); auto value = image_manifest(); value["applications"].erase(0); EXPECT_FALSE(manifest(value.dump()));
    value = image_manifest(); value["applications"][1] = value["applications"][0]; EXPECT_FALSE(manifest(value.dump())); value = image_manifest(); value["applications"][0]["path"] = "../file"; EXPECT_FALSE(manifest(value.dump())); value = image_manifest(); value["kernel"]["sha256"] = std::string(64, '0'); EXPECT_FALSE(manifest(value.dump()));
}
TEST(RaucPairedPolicy, RejectsDuplicateManifestKeysAndOversizedData) {
    using sbk::edge::rauc_image_lab::manifest; auto text = image_manifest().dump(); text.insert(1, "\"version\":1,"); EXPECT_FALSE(manifest(text)); EXPECT_FALSE(manifest(std::string(8193, ' ')));
}
TEST(RaucPairedPolicy, MapsUpdaterApplicationToSignedReleaseComponent) {
    using sbk::edge::rauc_image_lab::release_component_id_for_application;
    EXPECT_EQ(release_component_id_for_application("updater"), "update-agent");
    EXPECT_EQ(release_component_id_for_application("runtime"), "runtime");
    EXPECT_EQ(release_component_id_for_application("manager"), "manager");
    EXPECT_EQ(release_component_id_for_application("connector"), "connector");
}
}
