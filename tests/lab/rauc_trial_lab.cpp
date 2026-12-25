#include "rauc_effect_instance.hpp"
#include "rauc_install_support.hpp"
#include "rauc_image_support.hpp"
#include "rauc_reader_inventory.hpp"
#include "rauc_activation_guard.hpp"
#ifdef SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2
#include "rauc_config_activation_launch.hpp"
#include "rauc_config_generation_recovery.hpp"
#include "rauc_config_retention.hpp"
#endif

namespace {
using namespace sbk::edge::boot_effect_lab;
namespace record = sbk::edge::boot_effect_record;
using sbk::edge::rauc_effect_lab::Instance;
using sbk::edge::rauc_effect_lab::Effect;
using sbk::edge::rauc_install_support::device_hash;
Json historical(int journal, const Map& state, const std::string& marker, const std::string& action) {
    const auto op = state.at(marker + "_OP"), origin = state.at(marker + "_BOOT"); need(record::hex(op, 32) && record::uuid(origin), "trial marker identity");
    const auto prefix = "rauc-" + op + '-'; const auto intent = load_record(journal, prefix + "intent.json", record::Kind::intent), receipt = load_record(journal, prefix + "receipt.json", record::Kind::receipt);
    need(record::same_operation(intent, receipt) && receipt.at("version") == 3 && receipt.at("action") == action && receipt.at("boot") == origin && receipt.at("observed_exit") == 0, "trial historical receipt"); return receipt;
}
void effect(int journal, int lease, Clock& clock, const sbk::edge::platform::linux::NorBootPolicy& policy, const std::string& boot, Effect action) {
    { Instance expired(journal, lease, clock, policy, boot, action); expired.start(); expired.expired(); expired.close(); }
    { Instance accepted(journal, lease, clock, policy, boot, action); accepted.start(); accepted.forged(); accepted.mark(); accepted.close(); }
}
}
int main(int argc, char** argv) {
    try {
#ifdef SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2
        if (argc == 3 && (std::string_view(argv[1]) == "--config-branch-write" || std::string_view(argv[1]) == "--release-config-fallback")) {
            sbk::edge::rauc_effect_peer::lab_image();
            try { return sbk::edge::rauc_config_branch_writer::run(argv[2],std::string_view(argv[1])=="--release-config-fallback"); }
            catch (const Json::exception&) { throw std::runtime_error("branch writer policy JSON"); }
        }
        if (argc == 3 && std::string_view(argv[1]) == "--activate-config-generation") {
            sbk::edge::rauc_effect_peer::lab_image();
            try { return sbk::edge::rauc_config_activation::run(argv[2]); }
            catch (const Json::exception&) { throw std::runtime_error("config activation policy JSON"); }
        }
        if (argc == 3 && std::string_view(argv[1]) == "--recover-config-generation") {
            try { return sbk::edge::rauc_config_generation_recovery::run(argv[2]); }
            catch (const Json::exception&) { throw std::runtime_error("config generation recovery policy JSON"); }
        }
        if (argc == 3) {
            using sbk::edge::rauc_config_retention::CheckpointAction;
            const std::string_view command(argv[1]);
            const auto action = command == "--inspect-config-retention" ? std::optional{CheckpointAction::inspect} :
                command == "--inspect-b8-sources" ? std::optional{CheckpointAction::observe_abandonment} :
                command == "--close-b8-job" ? std::optional{CheckpointAction::close_abandonment} :
                command == "--prepare-config-checkpoint" ? std::optional{CheckpointAction::prepare} :
                command == "--publish-config-checkpoint" ? std::optional{CheckpointAction::publish} :
                command == "--reclaim-config-checkpoint" ? std::optional{CheckpointAction::reclaim} : std::nullopt;
            if (action) {
                sbk::edge::rauc_effect_peer::lab_image();
                try { std::cout<<sbk::edge::rauc_config_retention::run(argv[2],*action).dump()<<'\n';return 0; }
                catch (const Json::exception&) { throw std::runtime_error("config retention policy JSON"); }
            }
        }
#endif
        if(argc==2&&std::string_view(argv[1])=="--activation-support"){
            namespace readers=sbk::edge::root_journal_readers;
            // Read-only build declaration; does not admit a job or access boot/device/state.
            std::cout<<Json{{"format","sbk.edge.qemu.activation-writer"},{"version",1},
                {"protocol",sbk::edge::rauc_activation_guard::ConfigGateOptions{}.protocol},
                {"lab_only",true},{"install_journal",Json::parse(readers::install_support_text)}}.dump()<<'\n';return 0;
        }
        const bool activation_only = argc == 2 && std::string_view(argv[1]) == "--activate-only";
        const bool generation_activation = argc == 2 && std::string_view(argv[1]) == "--activate-generation";
        const bool generation_inspection = argc == 2 && std::string_view(argv[1]) == "--inspect-generation";
        need((argc == 1 || activation_only || generation_activation || generation_inspection) && ::geteuid() == 0, "trial Root only"); sbk::edge::rauc_effect_peer::lab_image(); need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "trial subreaper");
        if (generation_activation || generation_inspection) {
            Fd journal(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            need(journal.get() >= 0, "generation activation journal");
            const auto lease = owner_lease(journal.get());
            const auto policy = sbk::edge::boot_lab::load_policy("/etc/sbk-boot-source.json");
            if (generation_activation) { sbk::edge::rauc_activation_guard::activate(journal.get(), lease.get(), policy); }
            else { sbk::edge::rauc_activation_guard::inspect_boot(journal.get(), lease.get(), policy); }
            return 0;
        }
        const auto policy = sbk::edge::boot_lab::load_policy("/etc/sbk-boot-source.json"); Clock clock; const auto captured = sbk::edge::platform::linux::capture_linux_nor_boot(policy, window(clock)); need(captured.boot != nullptr, "trial native source");
        const auto slot = captured.boot->facts().current_bootname, boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
        Fd journal(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)); need(journal.get() >= 0, "trial journal"); auto lease = owner_lease(journal.get());
        struct stat gate{}; if (!::lstat("/run/rauc-gate", &gate)) { need(S_ISDIR(gate.st_mode) && gate.st_uid == 0 && !(gate.st_mode & 0022) && !::chmod("/run/rauc-gate", 0711), "trial gate traversal"); }
        const auto installed = sbk::edge::rauc_install_support::installed_receipt(journal.get()); const auto slot_bytes = installed.at("image_bytes").get<std::uint64_t>();
        need(device_hash("/dev/vdc", slot_bytes) == installed.at("candidate_sha256").get<std::string>() && device_hash("/dev/vdb", slot_bytes) == installed.at("active_sha256").get<std::string>(), "installed/fallback image identity");
        if (installed.at("version") == 2 && !activation_only) { std::cout << sbk::edge::rauc_image_lab::verify_paired_image(installed, slot, boot).dump() << '\n'; }
        const auto before = variables(environment()); unsigned writes{}; std::string phase;
        need(!activation_only || (slot == "A" && !before.contains("SBK_TRIAL_OP")), "activation-only cannot confirm or reactivate");
        if (slot == "A" && !before.contains("SBK_TRIAL_OP")) {
            const auto settings = sbk::edge::rauc_install_lab::policy(read_file("/etc/sbk-install-policy.json", 4096)); need(settings && settings->at("image_sha256") == installed.at("candidate_sha256") && installed.at("boot") == boot && before.at("BOOT_B_LEFT") == "0", "activation source receipt");
            if (settings->at("version")==3) {
                namespace source=sbk::edge::root_reader_source;
                namespace readers=sbk::edge::root_journal_readers;
                namespace inventory=sbk::edge::root_reader_inventory;
                source::SlotPair pair(slot,installed);
                const auto facts=inventory::capture(journal.get(),lease.get());
                // After activation, the retained A image is the rollback target.
                const std::array<std::optional<readers::Support>,3> roles{
                    pair.candidate_support(),pair.current_support(),pair.current_support()};
                need(readers::assess(roles,facts.facts).decision==readers::Decision::compatible &&
                    readers::permits_writes(pair.current_support(),readers::activation_writes) &&
                    readers::permits_writes(pair.current_support(),readers::native_health_writes) &&
                    readers::permits_writes(pair.candidate_support(),readers::native_health_writes),"activation actual reader/writer floor");
                pair.check(); need(inventory::capture(journal.get(),lease.get()).sha256==facts.sha256,"activation inventory changed");
                std::cout<<Json{{"event","uboot_root_activation_reader_gate"},{"version",1},{"boot",boot},{"slot",slot},
                    {"install_operation",installed.at("operation")},{"inventory_sha256",facts.sha256},{"readers",pair.evidence()},
                    {"assessment","compatible"},{"actual_writers_declared",true},{"rollback_slot","A"},{"production_admission",false}}.dump()<<'\n'<<std::flush;
            }
            effect(journal.get(), lease.get(), clock, policy, boot, Effect::trial_b); writes = 1; phase = "activated";
        } else if (slot == "B" && !before.contains("SBK_CONFIRM_OP")) {
            const auto activation = historical(journal.get(), before, "SBK_TRIAL", "rauc-primary-B"); need(activation.at("boot") == installed.at("boot") && activation.at("boot") != boot && before.at("BOOT_B_LEFT") == "0", "new boot trial lineage");
            const auto mode = read_file("/etc/sbk-trial-mode", 16); need(mode == "confirm\n" || mode == "fallback\n", "explicit LAB probation mode");
            if (mode == "confirm\n") {
                const auto until = std::chrono::steady_clock::now() + 2s;
                while (std::chrono::steady_clock::now() < until) { const auto sample = sbk::edge::platform::linux::capture_linux_nor_boot(policy, window(clock)); need(sample.boot && sample.boot->facts().current_bootname == "B" && read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36) == boot, "LAB probation boot changed"); std::this_thread::sleep_for(100ms); }
                effect(journal.get(), lease.get(), clock, policy, boot, Effect::confirm_b); writes = 1; phase = "confirmed";
            } else { phase = "probation-failed"; need(variables(environment()) == before, "failed probation changed boot state"); }
        } else if (slot == "B") {
            const auto confirmed = historical(journal.get(), before, "SBK_CONFIRM", "rauc-confirm-B"); need(confirmed.at("boot") != boot && before.at("BOOT_B_LEFT") == "2", "cold confirmed boot"); phase = "retained";
        } else {
            const auto activation = historical(journal.get(), before, "SBK_TRIAL", "rauc-primary-B"); need(activation.at("boot") == installed.at("boot") && activation.at("boot") != boot && !before.contains("SBK_CONFIRM_OP") && before.at("BOOT_B_LEFT") == "0", "natural fallback lineage"); phase = "fallback";
        }
        const auto after = variables(environment()); const auto activation = historical(journal.get(), after, "SBK_TRIAL", "rauc-primary-B");
        Json result{{"event", "uboot_installed_trial"}, {"slot", slot}, {"boot", boot}, {"phase", phase}, {"install_operation", installed.at("operation")}, {"activation_operation", activation.at("operation")}, {"candidate_sha256", installed.at("candidate_sha256")}, {"effect_dispatches", writes}, {"journal_version", 3}, {"production_admission", false}, {"full_app_health", false}, {"lab_probation_only", true}, {"a_left", after.at("BOOT_A_LEFT")}, {"b_left", after.at("BOOT_B_LEFT")}};
        std::cout << result.dump() << '\n'; return 0;
    } catch (const std::exception& error) { std::cerr << "RAUC installed trial LAB: " << error.what() << '\n'; return 1; }
}
