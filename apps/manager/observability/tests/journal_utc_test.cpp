#include <sbk_edge/manager/journal_completion_observer.hpp>

#include <iostream>

int main() {
    using namespace sbk::edge;
    using manager::journal_utc_from_snapshot;
    time::Snapshot snapshot;
    snapshot.sampled_ms = 4000;
    snapshot.valid_until_ms = 5500;
    snapshot.utc_ms = time::utc_min_ms;
    snapshot.valid = true;
    snapshot.state = time::State::synchronized;
    if (journal_utc_from_snapshot(&snapshot, 4123) != time::utc_min_ms + 123 ||
        journal_utc_from_snapshot(&snapshot, 3999) || journal_utc_from_snapshot(&snapshot, 5500) ||
        journal_utc_from_snapshot(nullptr, 4000)) {
        std::cerr << "UTC projection or TTL boundary mismatch\n";
        return 1;
    }
    snapshot.state = time::State::discontinuous;
    snapshot.valid = false;
    snapshot.utc_ms.reset();
    if (journal_utc_from_snapshot(&snapshot, 4000)) {
        std::cerr << "UTC projected through a discontinuity\n";
        return 1;
    }
    snapshot.state = time::State::synchronized;
    snapshot.valid = true;
    snapshot.utc_ms = time::utc_max_ms - 20;
    if (journal_utc_from_snapshot(&snapshot, 4019) != time::utc_max_ms - 1 ||
        journal_utc_from_snapshot(&snapshot, 4020)) {
        std::cerr << "UTC projection exceeded the supported range\n";
        return 1;
    }

    manager::JournalCompletionObserver missing_owner{
        std::shared_ptr<manager::ConfirmedJournalService>{},
        std::shared_ptr<const manager::development::TimeOwner>{}};
    if (missing_owner.sample_clock().utc_ms) {
        std::cerr << "No UTC expected without the configured TimeOwner\n";
        return 1;
    }
}
