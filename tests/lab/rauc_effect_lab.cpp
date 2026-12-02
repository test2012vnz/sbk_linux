#include "rauc_effect_instance.hpp"
using namespace sbk::edge::rauc_effect_lab;
int main(int argc, char**) {
    try {
        need(argc == 1 && ::geteuid() == 0, "QEMU Root broker only"); peer::lab_image(); need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "broker subreaper");
        const auto policy = sbk::edge::boot_lab::load_policy("/etc/sbk-boot-source.json"); Clock clock; const auto observed = sbk::edge::platform::linux::capture_linux_nor_boot(policy, window(clock)); need(observed.boot != nullptr, "broker native source");
        const auto slot = observed.boot->facts().current_bootname, boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
        Fd journal(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)); need(journal.get() >= 0, "broker journal"); auto lease = owner_lease(journal.get());
        unsigned service_uid{};
        if (slot == "B") {
            { Instance expired(journal.get(), lease.get(), clock, policy, boot); expired.start(); expired.expired(); expired.close(); }
            { Instance accepted(journal.get(), lease.get(), clock, policy, boot); accepted.start(); accepted.forged(); accepted.mark(); service_uid = accepted.uid(); accepted.close(); }
        }
        const auto actual = variables(environment()); const auto op = actual.at("SBK_RAUC_OP"); need(record::hex(op, 32), "RAUC marker"); const auto prefix = "rauc-" + op + '-';
        const auto intent = load_record(journal.get(), prefix + "intent.json", record::Kind::intent), receipt = load_record(journal.get(), prefix + "receipt.json", record::Kind::receipt);
        need(record::same_operation(intent, receipt) && receipt.at("action") == "rauc-primary-A" && receipt.at("boot") == actual.at("SBK_RAUC_BOOT") && actual.at("BOOT_ORDER") == "A B", "RAUC receipt context");
        need(slot == "B" ? receipt.at("boot") == boot : receipt.at("boot") != boot, "RAUC receipt boot");
        std::cout << Json{{"event", "uboot_rauc_guard"}, {"slot", slot}, {"operation", op}, {"origin_boot", receipt.at("boot")}, {"journal_version", 2}, {"service_uid", slot == "B" ? Json(service_uid) : Json(nullptr)},
            {"mark_verified", true}, {"expired_denied", slot == "B"}, {"foreign_session_denied", slot == "B"}, {"duplicate_without_write", slot == "B"}, {"child_quiesced", true}, {"receipt_verified", true},
            {"effect_dispatches", slot == "B" ? 1 : 0}, {"install_authority", false}, {"signed_install_verified", false}}.dump() << '\n'; return 0;
    } catch (const std::exception& error) { std::cerr << "RAUC effect LAB: " << error.what() << '\n'; return 1; }
}
