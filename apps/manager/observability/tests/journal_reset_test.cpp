#include <sbk_edge/manager/journal_reset_participant.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::manager;
using namespace std::chrono_literals;

class Permit final : public AdmissionLease {
public:
    std::atomic_bool allowed{true};
    bool valid() const noexcept override { return allowed.load(); }
};

template <class Predicate> bool until(Predicate ready) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (ready()) { return true; }
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

bool verify(std::filesystem::path directory) {
    const auto session = *parse_owner_id("10000000000000000000000000000000");
    const auto owner = *parse_owner_id("20000000000000000000000000000000");
    const auto operation = *parse_owner_id("30000000000000000000000000000000");
    const auto attempt = *parse_owner_id("41000000000000000000000000000000");
    const auto retry_attempt = *parse_owner_id("42000000000000000000000000000000");
    const storage::ConfigVersion version{"50000000000000000000000000000000", "local",
        "60000000000000000000000000000000", 2, "70000000000000000000000000000000"};
    const std::string target{"80000000000000000000000000000000"};
    const auto db = directory / "events.db";
    { std::ofstream{db} << "test only"; }
    std::filesystem::permissions(db, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    std::atomic_bool reached{}, release{};
    auto participant = JournalResetParticipant{directory, session, [&](JournalResetCut cut, std::stop_token stop) {
        if (cut != JournalResetCut::before_purge) { return true; }
        reached.store(true);
        return until([&] { return release.load() || stop.stop_requested(); });
    }};

    auto grant = std::make_shared<Permit>();
    const ResetAdmissionRequest admission{owner, operation, &version, nullptr};
    if (!participant.bind_admission(admission, grant)) { return false; }
    ResetStepRequest step{operation, version.store_id, version.config_epoch, target,
        std::string(journal_reset_id), session, ResetStep::quiesce, owner, attempt};
    std::optional<ResetStepReceipt> receipt;
    const auto wait = [&](const ResetStepRequest& request) {
        return until([&] { receipt = participant.step(request); return receipt.has_value(); });
    };
    if (!wait(step) || receipt->outcome != ResetStepOutcome::done || receipt->attempt != attempt) { return false; }
    const auto prior = receipt->sequence;
    step.step = ResetStep::purge;
    auto wrong = step;
    wrong.attempt = retry_attempt;
    if (participant.step(wrong) || reached.load()) { return false; }
    (void)participant.step(step);
    if (!until([&] { return reached.load(); }) || !std::filesystem::exists(db)) { return false; }
    grant->allowed.store(false);
    participant.finish_attempt(ResetDisposition::pending);
    release.store(true);

    storage::ConfigResetRecord record;
    record.operation_id = id_text(operation);
    record.expected = version;
    record.target = version;
    record.target.config_epoch = target;
    record.phase = storage::ResetPhase::purging;
    record.participants.push_back({std::string(journal_reset_id), false, {}, 0});
    auto next = std::make_shared<Permit>();
    if (!participant.bind_admission({owner, operation, &version, &record}, next)) { return false; }
    if (participant.step(step) || !std::filesystem::exists(db)) { return false; }
    step.attempt = retry_attempt;
    step.step = ResetStep::quiesce;
    if (!wait(step) || receipt->outcome != ResetStepOutcome::done || receipt->sequence <= prior) { return false; }
    step.step = ResetStep::verify;
    if (participant.step(step) || !std::filesystem::exists(db)) { return false; }
    step.step = ResetStep::purge;
    if (!wait(step) || receipt->outcome != ResetStepOutcome::done || receipt->attempt != retry_attempt ||
        std::filesystem::exists(db)) { return false; }
    step.step = ResetStep::verify;
    if (!wait(step) || receipt->outcome != ResetStepOutcome::done) { return false; }
    participant.finish_attempt(ResetDisposition::completed);
    return !participant.service();
}

bool verify_idle_rebind(const std::filesystem::path& directory) {
    const auto session = *parse_owner_id("10000000000000000000000000000000");
    const auto owner = *parse_owner_id("20000000000000000000000000000000");
    const auto operation = *parse_owner_id("30000000000000000000000000000000");
    const auto attempt = *parse_owner_id("41000000000000000000000000000000");
    const auto retry = *parse_owner_id("42000000000000000000000000000000");
    const storage::ConfigVersion version{"50000000000000000000000000000000", "local",
        "60000000000000000000000000000000", 2, "70000000000000000000000000000000"};
    const std::string target{"80000000000000000000000000000000"};
    const auto db = directory / "events.db";
    { std::ofstream{db} << "test only"; }
    std::filesystem::permissions(db, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    std::atomic_bool allow_purge{};
    std::atomic_uint purges{};
    JournalResetParticipant participant{directory, session, [&](JournalResetCut cut, std::stop_token) {
        if (cut != JournalResetCut::before_purge) { return true; }
        purges.fetch_add(1);
        return allow_purge.load();
    }};
    auto grant = std::make_shared<Permit>();
    if (!participant.bind_admission({owner, operation, &version, nullptr}, grant)) { return false; }
    ResetStepRequest step{operation, version.store_id, version.config_epoch, target,
        std::string(journal_reset_id), session, ResetStep::quiesce, owner, attempt};
    std::optional<ResetStepReceipt> receipt;
    const auto wait = [&] {
        return until([&] { receipt = participant.step(step); return receipt.has_value(); });
    };
    if (!wait() || receipt->outcome != ResetStepOutcome::done) { return false; }
    // The receipt synchronizes with the worker becoming idle, avoiding a sleep-based race.
    const auto sequence = receipt->sequence;
    participant.finish_attempt(ResetDisposition::pending);
    storage::ConfigResetRecord record;
    record.operation_id = id_text(operation);
    record.expected = version;
    record.target = version;
    record.target.config_epoch = target;
    record.phase = storage::ResetPhase::purging;
    record.participants.push_back({std::string(journal_reset_id), false, {}, 0});
    auto next = std::make_shared<Permit>();
    if (!participant.bind_admission({owner, operation, &version, &record}, next)) { return false; }
    auto stale = step;
    stale.step = ResetStep::purge;
    if (participant.step(stale)) { return false; }
    step.attempt = retry;
    if (!wait() || receipt->outcome != ResetStepOutcome::done || receipt->attempt != retry ||
        receipt->sequence <= sequence) { return false; }
    // Any erroneously queued stale work must have finished before this fresh receipt.
    if (purges.load() != 0 || !std::filesystem::exists(db)) { return false; }
    allow_purge.store(true);
    step.step = ResetStep::purge;
    if (!wait() || receipt->outcome != ResetStepOutcome::done || receipt->attempt != retry ||
        std::filesystem::exists(db) || purges.load() != 1) { return false; }
    step.step = ResetStep::verify;
    if (!wait() || receipt->outcome != ResetStepOutcome::done) { return false; }
    participant.finish_attempt(ResetDisposition::completed);
    return !participant.service();
}
}

int main() {
    auto pattern = (std::filesystem::temp_directory_path() / "sbk-op02-reset.XXXXXXXX").string();
    if (!::mkdtemp(pattern.data())) { return 1; }
    const std::filesystem::path directory{pattern};
    bool ok{};
    try {
        ok = verify_idle_rebind(directory);
        if (!ok) { std::cerr << "Finished reset attempt admitted after rebind\n"; }
        if (ok) { ok = verify(directory); }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    if (!ok || error) { std::cerr << "Journal reset admission or receipt mismatch\n"; return 1; }
}
