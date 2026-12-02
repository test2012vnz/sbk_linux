#include "boot_source_support.hpp"
#include <algorithm>
#include <iostream>

namespace native = sbk::edge::platform::linux;
namespace update = sbk::edge::update;
using namespace sbk::edge::boot_lab;
int main(int argc, char** argv) {
    try {
        need(argc == 2, "usage: boot-source-probe LAB_PROFILE"); const auto policy = load_policy(argv[1]); Clock clock;
        const auto operation = window(clock); const auto actual = native::capture_linux_nor_boot(policy, operation);
        need(actual.boot != nullptr, "capture error " + std::to_string(static_cast<int>(actual.error)));
        need(actual.boot->check(operation) == native::ReleaseFilesError::none, "fresh recheck");
        auto wrong = policy; wrong.mtd_bytes -= wrong.erase_bytes;
        need(!native::capture_linux_nor_boot(wrong, window(clock)).boot, "wrong geometry accepted");
        wrong = policy; for (auto& slot : wrong.slots) { slot.serial += "-wrong"; }
        need(!native::capture_linux_nor_boot(wrong, window(clock)).boot, "wrong root serial accepted");
        std::stop_source stop; const auto cancel = native::capture_linux_nor_boot(policy, window(clock, stop.get_token())); need(cancel.boot != nullptr, "cancel capture");
        stop.request_stop(); need(cancel.boot->check(window(clock)) == native::ReleaseFilesError::window_closed, "original cancellation lost");
        const auto& facts = actual.boot->facts(); Json attempts = Json::array();
        for (const auto& attempt : facts.attempts) { attempts.push_back({{"bootname", attempt.bootname}, {"remaining", attempt.remaining}}); }
        auto reversed = policy; std::reverse(reversed.slots.begin(), reversed.slots.end());
        const auto reordered = native::capture_linux_nor_boot(reversed, window(clock)); need(reordered.boot != nullptr, "reordered capture");
        need(reordered.boot->facts().current_slot == facts.current_slot && reordered.boot->facts().current_bootname == facts.current_bootname, "slot identity depends on position");
        clock.offset = 1000; need(actual.boot->check(window(clock)) != native::ReleaseFilesError::none, "expired view accepted");
        clock.offset = 0; need(actual.boot->check(window(clock)) != native::ReleaseFilesError::none, "expired view revived");
        std::cout << Json{{"event", "uboot_native_source"}, {"version", 2}, {"boot", hex(facts.boot)}, {"slot", facts.current_bootname}, {"canonical_slot", facts.current_slot}, {"root_serial", facts.root_serial},
            {"root_major", facts.root_major}, {"root_minor", facts.root_minor}, {"mtd_name", facts.mtd_name}, {"mtd_bytes", facts.mtd_bytes}, {"erase_bytes", facts.erase_bytes},
            {"environment_offset", facts.environment_offset}, {"environment_bytes", facts.environment_bytes}, {"order", facts.order}, {"attempts", attempts}, {"negative_guards", 4}, {"mapping_reordered", true}, {"install_authority", false}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) { std::cerr << "boot-source probe: " << error.what() << '\n'; return 1; }
}
