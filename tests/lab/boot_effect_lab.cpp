#include "boot_effect_recovery.hpp"
#include "boot_commit_cases.hpp"
using namespace sbk::edge::boot_effect_lab;
int main(int argc, char**) {
    try {
        need(argc == 1, "usage: boot-effect-lab (QEMU only)");
        need(::geteuid() == 0 && read_file("/etc/sbk-nor-guard-lab", 128) == "nor-guard-v1\n", "QEMU NOR LAB marker");
        need(read_file("/proc/device-tree/compatible", 128).find(std::string("linux,dummy-virt\0", 17)) != std::string::npos, "QEMU only");
        const auto policy = load_policy("/etc/sbk-boot-source.json"); Clock clock; const auto source = sbk::edge::platform::linux::capture_linux_nor_boot(policy, window(clock)); need(source.boot != nullptr, "native source");
        const auto slot = source.boot->facts().current_bootname; const auto boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
        need(!::mkdir("/state/nor-guard", 0700) || errno == EEXIST, "journal directory");
        Fd journal(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)); struct stat stamp{}; struct statfs fs{};
        need(journal.get() >= 0 && !::fstat(journal.get(), &stamp) && stamp.st_uid == 0 && !(stamp.st_mode & 077) && !::fstatfs(journal.get(), &fs) && fs.f_type == EXT4_SUPER_MAGIC, "persistent LAB journal");
        Json commits = Json::array();
        if (slot == "B") { commits = commit_cases::run(clock, boot, policy); owner_crash_cases(journal.get(), clock, policy, boot); }
        auto lease = owner_lease(journal.get());
        std::string operation; unsigned denied{};
        if (slot == "B") {
            for (const auto* scenario : {"missing", "expired", "revoked", "stale", "wrong-boot", "outside-scope", "requester-exited"}) { (void)exercise(journal.get(), lease.get(), clock, policy, boot, scenario); ++denied; }
            operation = exercise(journal.get(), lease.get(), clock, policy, boot, "lost-ack");
        }
        const auto receipt = load_record(journal.get(), "receipt.json", sbk::edge::boot_effect_record::Kind::receipt);
        const auto intent = load_record(journal.get(), "intent.json", sbk::edge::boot_effect_record::Kind::intent);
        const auto actual = variables(environment());
        need(sbk::edge::boot_effect_record::same_operation(intent, receipt) &&
            receipt.at("resolved_by_readback") == true && receipt.at("child_quiesced") == true && receipt.at("completion_ack_used") == false && receipt.at("effect_dispatches") == 1 && receipt.at("install_authority") == false &&
            actual.at("BOOT_ORDER") == "A B" && actual.at("SBK_GUARD_OP") == receipt.at("operation").get_ref<const std::string&>() && actual.at("SBK_GUARD_BOOT") == receipt.at("boot").get_ref<const std::string&>(), "durable receipt/context");
        need(slot == "B" ? receipt.at("boot") == boot : receipt.at("boot") != boot, "receipt boot identity");
        operation = receipt.at("operation").get<std::string>();
        const auto recovery_op = actual.at("SBK_RECOVERY_OP"); need(sbk::edge::boot_effect_record::hex(recovery_op, 32), "recovery marker");
        const auto recovery_prefix = "recovery-" + recovery_op + '-';
        const auto recovered = load_record(journal.get(), recovery_prefix + "receipt.json", sbk::edge::boot_effect_record::Kind::receipt);
        const auto recovery_intent = load_record(journal.get(), recovery_prefix + "intent.json", sbk::edge::boot_effect_record::Kind::intent);
        need(sbk::edge::boot_effect_record::same_operation(recovery_intent, recovered) && recovered.at("reconciled") == true && recovered.at("boot") == actual.at("SBK_RECOVERY_BOOT"), "historical recovery receipt");
        const auto final_source = sbk::edge::platform::linux::capture_linux_nor_boot(policy, window(clock)); need(final_source.boot != nullptr, "post-effect source");
        std::cout << Json{{"event", "uboot_nor_guard"}, {"commit_cases", commits}, {"commit_barrier_version", SBK_LAB_COMMIT_VERSION}, {"wire_version", SBK_LAB_GUARD_VERSION}, {"slot", slot}, {"operation", operation}, {"origin_boot", receipt.at("boot")}, {"negative_cases", denied},
            {"wrote", slot == "B"}, {"crash_cases", slot == "B" ? 2 : 0}, {"recovery_operation", recovery_op}, {"recovery_origin_boot", recovered.at("boot")}, {"recovery_receipt_verified", true}, {"journal_version", 2}, {"durable_receipt", true}, {"readback_resolved", true}, {"child_quiesced", true}, {"effect_dispatches", slot == "B" ? 1 : 0}, {"install_authority", false}, {"production_grant_verified", false}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) { std::cerr << "boot-effect LAB: " << error.what() << '\n'; return 1; }
}
