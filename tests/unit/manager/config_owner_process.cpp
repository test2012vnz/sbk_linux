#include "owner_fixture.hpp"
#include <iostream>
#include <unistd.h>

namespace {
using namespace owner_test;
const char* name(OwnerOutcome outcome) {
    switch (outcome) {
    case OwnerOutcome::loaded: return "loaded";
    case OwnerOutcome::saved: return "saved";
    case OwnerOutcome::no_change: return "no_change";
    case OwnerOutcome::conflict: return "conflict";
    default: return "error";
    }
}
}
int main(int argc, char** argv) {
    if (argc < 3) { return 2; }
    try {
        Harness lab(argv[2]); lab.real_identities = true; lab.start();
        const std::string mode(argv[1]);
        if (mode == "hold") { std::cout << "HELD" << std::endl; for (;;) { ::pause(); } }
        OwnerOutcome outcome = OwnerOutcome::loaded;
        if (mode == "init") { outcome = lab.provision().outcome; }
        else if (mode == "save" && argc > 3) { outcome = lab.wait(lab.save_async(argv[3], lab.version(), 4)).outcome; }
        else if (mode == "confirm") {
            lab.sessions(); const auto began = lab.apply_start();
            if (began.outcome != OwnerOutcome::accepted) { return 4; }
            auto a = lab.owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
            auto b = lab.owner->take_apply(peer(Participant::network), {Participant::network, id(51)});
            if (!a || !b || lab.receipt(a.envelope()).outcome != OwnerOutcome::accepted || lab.receipt(b.envelope()).outcome != OwnerOutcome::accepted) { return 4; }
            lab.authority->confirm_allowed.store(true); const auto version = lab.version();
            auto request = lab.request(OwnerAction::confirm, 150); request.expected = &version; request.apply_id = began.apply_id;
            outcome = lab.call(request).outcome;
        } else if (mode != "read") { return 2; }
        auto current = lab.view(); if (!current.lease || !current.lease.view().version()) { return 4; }
        const auto& view = current.lease.view();
        if (!view.site() || !view.authoritative()) { return 4; }
        std::cout << Json{{"outcome", name(outcome)}, {"revision", std::to_string(view.version()->revision)},
            {"name", view.site()->display_name}, {"instance", id_text(view.status().instance)},
            {"confirmed", view.confirmed_version() != nullptr}, {"applied", view.status().apply_phase == ApplyPhase::applied}}.dump() << std::endl;
        return 0;
    } catch (...) { std::cout << "{\"outcome\":\"open_failed\"}" << std::endl; return 3; }
}
