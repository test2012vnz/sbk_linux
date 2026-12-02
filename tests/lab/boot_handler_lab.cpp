#include "boot_source_support.hpp"
#include <algorithm>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    using namespace sbk::edge::boot_lab;
    try {
        need(argc >= 3, "usage: boot-handler-lab PROFILE COMMAND [BOOTNAME]");
        const std::string_view command(argv[2]);
        if (command == "set-primary" || command == "set-state") { std::cerr << "read-only boot backend: effect grant unavailable\n"; return 3; }
        need(((command == "get-primary" || command == "get-current") && argc == 3) || (command == "get-state" && argc == 4), "unsupported boot command");
        const auto policy = load_policy(argv[1]);
        if (command == "get-state") {
            need(std::any_of(policy.slots.begin(), policy.slots.end(), [&](const auto& slot) { return slot.bootname == argv[3]; }), "unknown bootname");
        }
        Clock clock; const auto operation = window(clock); const auto view = native::capture_linux_nor_boot(policy, operation);
        need(view.boot != nullptr, "boot state unavailable"); const auto& facts = view.boot->facts();
        const auto available = [&](std::string_view name) {
            const auto value = std::find_if(facts.attempts.begin(), facts.attempts.end(), [&](const auto& attempt) { return attempt.bootname == name; });
            return value != facts.attempts.end() && value->remaining > 0 && std::find(facts.order.begin(), facts.order.end(), name) != facts.order.end();
        };
        std::string output;
        if (command == "get-current") { output = facts.current_bootname; }
        else if (command == "get-state") { output = available(argv[3]) ? "good" : "bad"; }
        else {
            const auto primary = std::find_if(facts.order.begin(), facts.order.end(), available);
            need(primary != facts.order.end(), "no bootable primary"); output = *primary;
        }
        need(view.boot->check(operation) == native::ReleaseFilesError::none, "boot state changed");
        std::cout << output << '\n'; return 0;
    } catch (const std::exception& error) { std::cerr << "boot handler: " << error.what() << '\n'; return 1; }
}
