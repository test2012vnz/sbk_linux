#include "test_support.hpp"

#include <sbk_edge/observability/event_journal.hpp>
#include <sqlite3.h>

#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

using namespace sbk::edge::observability;
namespace {

Event sample(std::int64_t utc_ms = 1000) {
    return {EventSource::runtime, EventCode::resource_unavailable, Severity::warning, utc_ms, 17, 3};
}

void write_one(EventJournal& journal, const Event& event, std::uint64_t expected) {
    AppendReceipt receipt;
    CHECK(journal.append(std::span{&event, 1}, receipt) == JournalError::none);
    CHECK(receipt.first_sequence == expected && receipt.last_sequence == expected);
}

void reopen(const std::filesystem::path& path) {
    auto event = sample();
    event.revision = std::numeric_limits<std::uint64_t>::max();
    event.generation = std::nullopt;
    {
        EventJournal journal;
        CHECK(journal.open(path, JournalOpenMode::create_new) == JournalError::none);
        write_one(journal, event, 1);
        write_one(journal, sample(900), 2);
    }
    EventJournal journal;
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::none);
    JournalPage page;
    CHECK(journal.read_after(0, 1, page) == JournalError::none);
    CHECK(page.first_available_sequence == 1 && page.count == 1 && page.has_more && !page.truncated_before);
    CHECK(page.records()[0].sequence == 1 && page.records()[0].event == event);
    CHECK(journal.read_after(1, 2, page) == JournalError::none);
    CHECK(page.count == 1 && !page.has_more && page.records()[0].event == sample(900));
    write_one(journal, sample(), 3);
}

void retention(const std::filesystem::path& path) {
    EventJournal journal;
    CHECK(journal.open(path, JournalOpenMode::create_new, {12, 16}) == JournalError::none);
    std::array<Event, 5> batch;
    batch.fill(sample());
    std::uint32_t evicted{};
    for (std::uint64_t n = 1; n <= 300; ++n) {
        AppendReceipt receipt;
        CHECK(journal.append(batch, receipt) == JournalError::none);
        CHECK(receipt.first_sequence == n * 5 - 4 && receipt.last_sequence == n * 5);
        evicted += receipt.evicted;
    }
    CHECK(evicted == 1488);
    JournalPage page;
    CHECK(journal.read_after(0, 128, page) == JournalError::none);
    CHECK(page.truncated_before && page.first_available_sequence == 1489 && page.count == 12 && !page.has_more);
    CHECK(page.records().back().sequence == 1500);
    CHECK(journal.read_after(1488, 4, page) == JournalError::none);
    CHECK(!page.truncated_before && page.count == 4 && page.has_more);
    CHECK(std::filesystem::file_size(path) <= 16 * 4096);
    const auto wal = path.string() + "-wal";
    CHECK(std::filesystem::is_regular_file(wal));
    CHECK(std::filesystem::file_size(wal) <= 512 * 1024);
}

void capacity(const std::filesystem::path& path) {
    constexpr JournalLimits limits{4096, 8};
    std::uint64_t last{};
    {
        EventJournal journal;
        CHECK(journal.open(path, JournalOpenMode::create_new, limits) == JournalError::none);
        std::array<Event, max_journal_batch> events;
        events.fill(sample(std::numeric_limits<std::int64_t>::max()));
        bool full{};
        for (unsigned i = 0; i < 48; ++i) {
            AppendReceipt receipt;
            const auto status = journal.append(events, receipt);
            if (status == JournalError::capacity) {
                CHECK(receipt.first_sequence == 0 && receipt.last_sequence == 0);
                full = true;
                break;
            }
            CHECK(status == JournalError::none && receipt.last_sequence == last + events.size());
            last = receipt.last_sequence;
        }
        CHECK(full && last != 0);
        JournalPage page;
        CHECK(journal.read_after(last, 1, page) == JournalError::none && page.count == 0);
    }
    CHECK(std::filesystem::file_size(path) <= limits.db_pages * 4096);
    EventJournal journal;
    CHECK(journal.open(path, JournalOpenMode::open_existing, limits) == JournalError::none);
    JournalPage page;
    CHECK(journal.read_after(last - 1, 2, page) == JournalError::none && page.count == 1);
    CHECK(page.records().back().sequence == last && !page.has_more);
}

void validation(const std::filesystem::path& path) {
    EventJournal journal;
    CHECK(journal.open("relative.db", JournalOpenMode::create_new) == JournalError::invalid);
    CHECK(journal.open(path, JournalOpenMode::create_new, {0, 16}) == JournalError::invalid);
    CHECK(!std::filesystem::exists(path));
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::io);
    CHECK(!std::filesystem::exists(path));
    CHECK(journal.open(path, JournalOpenMode::create_new) == JournalError::none);
    const Event invalid[] = {
        {static_cast<EventSource>(30), EventCode::service_failed, Severity::error, 10, {}, {}},
        {EventSource::manager, static_cast<EventCode>(99), Severity::error, 10, {}, {}},
        {EventSource::manager, EventCode::service_failed, static_cast<Severity>(34), 10, {}, {}},
        {EventSource::manager, EventCode::service_failed, Severity::error, -1, {}, {}},
        {EventSource::manager, EventCode::service_failed, Severity::error, 10, 0, {}},
        {EventSource::manager, EventCode::service_failed, Severity::error, 10, {}, 0},
        {EventSource::manager, EventCode::alarm_raised, Severity::error, 10, {}, {}},
        {EventSource::manager, EventCode::alarm_raised, Severity::error, 10, {}, {}, static_cast<AlarmCondition>(34)},
        {EventSource::manager, EventCode::service_failed, Severity::error, 10, {}, {}, AlarmCondition::service_health},
    };
    for (const auto& bad : invalid) {
        const std::array events{sample(), bad};
        AppendReceipt receipt{99, 99, 99};
        CHECK(journal.append(events, receipt) == JournalError::invalid);
        CHECK(receipt.first_sequence == 0 && receipt.last_sequence == 0 && receipt.evicted == 0);
    }
    std::array<Event, max_journal_batch + 1> oversized;
    oversized.fill(sample());
    AppendReceipt receipt;
    CHECK(journal.append(oversized, receipt) == JournalError::invalid);
    CHECK(journal.append({}, receipt) == JournalError::invalid);
    JournalPage page;
    CHECK(journal.read_after(0, max_journal_page + 1, page) == JournalError::invalid);
    CHECK(journal.read_after(0, 1, page) == JournalError::none && page.count == 0);
    write_one(journal, sample(), 1);
}

void edit_database(const std::filesystem::path& path, const char* sql) {
    sqlite3* handle{};
    const int rc = sqlite3_open(path.c_str(), &handle);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db{handle, &sqlite3_close_v2};
    CHECK(rc == SQLITE_OK);
    CHECK(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

std::string bytes(const std::filesystem::path& path) {
    std::ifstream source{path, std::ios::binary};
    CHECK(static_cast<bool>(source));
    return {std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
}

void foreign(const std::filesystem::path& path) {
    edit_database(path, "CREATE TABLE unrelated (db_value TEXT)");
    const auto before = bytes(path);
    EventJournal journal;
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::incompatible);
    CHECK(journal.open(path, JournalOpenMode::create_new) == JournalError::invalid);
    CHECK(bytes(path) == before);
    CHECK(!std::filesystem::exists(path.string() + "-wal"));
    const auto link = path.parent_path() / "link.db";
    std::filesystem::create_symlink(path, link);
    CHECK(journal.open(link, JournalOpenMode::open_existing) == JournalError::invalid);
    edit_database(path, "PRAGMA application_id=1396854602; PRAGMA user_version=2");
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::incompatible);
    edit_database(path, "PRAGMA user_version=1");
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::corrupt);
}

void exclusive(const std::filesystem::path& path) {
    EventJournal owner;
    CHECK(owner.open(path, JournalOpenMode::create_new) == JournalError::none);
    write_one(owner, sample(), 1);

    // A separate process cannot join the active writer's fixture DB.
    const auto pid = ::fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        ::execl("/proc/self/exe", "op02_journal_test", "busy-probe", path.c_str(), nullptr);
        ::_exit(2);
    }
    int status{};
    CHECK(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    write_one(owner, sample(), 2);
}

void wal_recovery(const std::filesystem::path& path) {
    const auto pid = ::fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        EventJournal journal;
        if (journal.open(path, JournalOpenMode::create_new) != JournalError::none) { ::_exit(1); }
        auto event = sample();
        AppendReceipt receipt;
        if (journal.append(std::span{&event, 1}, receipt) != JournalError::none) { ::_exit(2); }
        ::_exit(0); // Deliberately skip close/checkpoint.
    }
    int status{};
    CHECK(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(std::filesystem::file_size(path.string() + "-wal") > 0);
    EventJournal journal;
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::none);
    JournalPage page;
    CHECK(journal.read_after(0, 2, page) == JournalError::none && page.count == 1);
    CHECK(page.records()[0].sequence == 1 && page.records()[0].event == sample());
    write_one(journal, sample(), 2);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view{argv[1]} == "busy-probe") {
            EventJournal journal;
            return journal.open(argv[2], JournalOpenMode::open_existing) == JournalError::busy ? 0 : 1;
        }
        CHECK(argc == 2);
        const std::pair<std::string_view, void (*)(const std::filesystem::path&)> cases[] = {
            {"reopen", reopen}, {"retention", retention}, {"capacity", capacity}, {"validation", validation},
            {"foreign", foreign}, {"exclusive", exclusive}, {"wal_recovery", wal_recovery},
        };
        for (const auto& [name, run] : cases) {
            if (name == argv[1]) {
                const TempDirectory work;
                run(work.path() / "journal.db");
                return 0;
            }
        }
        CHECK(false);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
