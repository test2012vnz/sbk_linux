#include <sbk_edge/manager/journal_reset_participant.hpp>

#include <sbk_edge/manager/config_owner.hpp>
#include <sbk_edge/manager/confirmed_journal_service.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace sbk::edge::manager {
namespace {
constexpr std::array files{"events.db", "events.db-wal", "events.db-shm"};

class DirectoryFd {
public:
    explicit DirectoryFd(int fd) noexcept : fd_(fd) {}
    ~DirectoryFd() { if (fd_ >= 0) { (void)::close(fd_); } }
    DirectoryFd(const DirectoryFd&) = delete;
    DirectoryFd& operator=(const DirectoryFd&) = delete;
    [[nodiscard]] int get() const noexcept { return fd_; }
private:
    int fd_;
};

bool same_inode(const struct stat& left, const struct stat& right) noexcept {
    return left.st_dev == right.st_dev && left.st_ino == right.st_ino;
}

bool private_directory(const struct stat& info) noexcept {
    return S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() && (info.st_mode & 07777U) == 0700;
}

bool private_file(const struct stat& info, const struct stat& dir) noexcept {
    return S_ISREG(info.st_mode) && info.st_nlink == 1 && info.st_dev == dir.st_dev &&
        info.st_uid == dir.st_uid && (info.st_mode & 07777U) == 0600;
}

class JournalDirectory {
public:
    explicit JournalDirectory(std::filesystem::path path)
        : path_(std::move(path)), fd_(::open(path_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
        if (!current() || ::flock(fd_.get(), LOCK_EX | LOCK_NB) != 0) {
            throw std::invalid_argument("op02_reset_directory");
        }
    }

    [[nodiscard]] bool current() const {
        std::error_code error;
        const auto canonical = std::filesystem::canonical(path_, error);
        struct stat named{}, pinned{};
        return !error && path_.is_absolute() && canonical == path_ && ::lstat(path_.c_str(), &named) == 0 &&
            ::fstat(fd_.get(), &pinned) == 0 && private_directory(named) && same_inode(named, pinned);
    }

    using Entries = std::array<std::optional<struct stat>, files.size()>;

    [[nodiscard]] std::optional<Entries> inspect() const {
        if (!current()) { return {}; }
        struct stat dir{};
        if (::fstat(fd_.get(), &dir) != 0) { return {}; }
        const auto scan_fd = ::openat(fd_.get(), ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (scan_fd < 0) { return {}; }
        std::unique_ptr<DIR, decltype([](DIR* entries) { (void)::closedir(entries); })> scan{::fdopendir(scan_fd)};
        if (!scan) { (void)::close(scan_fd); return {}; }
        Entries result{};
        for (;;) {
            errno = 0;
            const auto* entry = ::readdir(scan.get());
            if (!entry) { return errno == 0 ? std::optional{result} : std::nullopt; }
            const std::string_view name{entry->d_name};
            if (name == "." || name == "..") { continue; }
            const auto match = std::find(files.begin(), files.end(), name);
            if (match == files.end()) { return {}; }
            const auto index = static_cast<std::size_t>(match - files.begin());
            struct stat file{};
            if (result[index] || ::fstatat(fd_.get(), *match, &file, AT_SYMLINK_NOFOLLOW) != 0 ||
                !private_file(file, dir)) { return {}; }
            result[index] = file;
        }
    }

    [[nodiscard]] bool remove(std::size_t index, const struct stat& expected) const {
        struct stat actual{}, dir{};
        return current() && ::fstat(fd_.get(), &dir) == 0 &&
            ::fstatat(fd_.get(), files[index], &actual, AT_SYMLINK_NOFOLLOW) == 0 &&
            same_inode(expected, actual) && private_file(actual, dir) && ::unlinkat(fd_.get(), files[index], 0) == 0;
    }

    [[nodiscard]] bool empty() const {
        const auto entries = inspect();
        return entries && std::none_of(entries->begin(), entries->end(), [](const auto& file) { return file.has_value(); });
    }

    [[nodiscard]] bool sync() const { return current() && ::fsync(fd_.get()) == 0; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    const std::filesystem::path path_;
    const DirectoryFd fd_;
};

bool same_attempt(const ResetStepRequest& a, const ResetStepRequest& b) noexcept {
    return a.operation == b.operation && a.attempt == b.attempt && a.manager_instance == b.manager_instance &&
        a.store_id == b.store_id && a.old_epoch == b.old_epoch && a.new_epoch == b.new_epoch;
}

struct JournalEpoch {
    OwnerId manager, store, epoch;
    bool operator==(const JournalEpoch&) const = default;
};

struct Admission {
    JournalEpoch old;
    OwnerId operation;
    std::optional<OwnerId> recovery_epoch;
    bool purge_recorded{};
    std::shared_ptr<const AdmissionLease> lease;
    std::shared_ptr<std::atomic_bool> attempt_live;
};

struct ResetJob {
    ResetStepRequest request;
    std::shared_ptr<const AdmissionLease> lease;
    std::shared_ptr<std::atomic_bool> attempt_live;

    [[nodiscard]] bool live(std::stop_token stop) const noexcept {
        return !stop.stop_requested() && attempt_live->load() && lease->valid();
    }
};
}  // namespace

class JournalResetParticipant::Impl {
public:
    Impl(std::filesystem::path directory, OwnerId value, LabBarrier barrier)
        : session(value), dir(std::move(directory)), lab_barrier(std::move(barrier)),
          worker([this](std::stop_token stop) { run(stop); }) {}

    ~Impl() {
        worker.request_stop();
        wake.notify_all();
        worker.join();
    }

    bool bind(const ResetAdmissionRequest& request, std::shared_ptr<const AdmissionLease> lease) {
        if (!request.expected || !valid_owner_id(request.manager_instance) || !valid_owner_id(request.operation) ||
            !lease || !lease->valid()) { return false; }
        const auto store = parse_owner_id(request.expected->store_id);
        const auto epoch = parse_owner_id(request.expected->config_epoch);
        if (!store || !epoch) { return false; }
        Admission proposed{JournalEpoch{request.manager_instance, *store, *epoch}, request.operation, {}, false,
            std::move(lease), std::make_shared<std::atomic_bool>(true)};
        if (request.recovery) {
            const auto& record = *request.recovery;
            const auto progress = std::find_if(record.participants.begin(), record.participants.end(),
                [](const auto& p) { return p.id == journal_reset_id; });
            proposed.recovery_epoch = parse_owner_id(record.target.config_epoch);
            if (progress == record.participants.end() || !proposed.recovery_epoch || *proposed.recovery_epoch == *epoch ||
                record.operation_id != id_text(request.operation) || record.expected != *request.expected ||
                record.target.store_id != request.expected->store_id) { return false; }
            proposed.purge_recorded = progress->purged;
        }
        std::lock_guard lock(mutex);
        if (admission && admission->attempt_live->load() && active && !reset_disposition) { return false; }
        if (bound && *bound != proposed.old) { return false; }
        if (fence && !request.recovery) { return false; }
        admission = std::move(proposed);
        return true;
    }

    void admit_view(const OwnerView& view) {
        const auto& state = view.status();
        const auto* version = view.version();
        if (!view.authoritative() || !version || state.lifecycle != OwnerLifecycle::running ||
            state.worker_exited || state.source_maintenance || state.readiness != ConfigReadiness::ready ||
            (state.reset.phase != ResetRunPhase::idle && state.reset.phase != ResetRunPhase::completed)) { return; }
        const auto store = parse_owner_id(version->store_id);
        const auto epoch = parse_owner_id(version->config_epoch);
        if (!store || !epoch || !valid_owner_id(state.instance)) { return; }
        const JournalEpoch candidate{state.instance, *store, *epoch};
        std::lock_guard lock(mutex);
        if (fence) {
            if (admission && admission->attempt_live->load()) { return; }
            if (!active || !reset_disposition || *reset_disposition == ResetDisposition::pending) { return; }
            const auto completed = *reset_disposition == ResetDisposition::completed;
            const auto expected_epoch = completed ? active->new_epoch : active->old_epoch;
            if (active->manager_instance != candidate.manager || active->store_id != id_text(candidate.store) ||
                expected_epoch != id_text(candidate.epoch) ||
                (completed && (state.reset.phase != ResetRunPhase::completed || state.reset.operation != active->operation))) { return; }
            if (queued || running) { return; }
            fence = false;
            active.reset();
            reset_disposition.reset();
            reply.reset();
            bound.reset();
        }
        if (bound || queued || running) { return; }
        bound = candidate;
        open_pending = true;
        wake.notify_one();
    }

    std::optional<ResetStepReceipt> step(const ResetStepRequest& request) {
        const auto old = parse_owner_id(request.old_epoch);
        const auto next = parse_owner_id(request.new_epoch);
        const auto store = parse_owner_id(request.store_id);
        if (request.session != session || request.participant != journal_reset_id || !old || !next || *old == *next ||
            !store || !valid_owner_id(request.attempt) ||
            (request.step != ResetStep::quiesce && request.step != ResetStep::purge && request.step != ResetStep::verify)) { return {}; }
        std::lock_guard lock(mutex);
        if (!admission || !admission->attempt_live->load() || !admission->lease->valid() ||
            request.operation != admission->operation || admission->old != JournalEpoch{request.manager_instance, *store, *old} ||
            (admission->recovery_epoch && *admission->recovery_epoch != *next)) { return {}; }
        // A new admission must not revive requests from the finished attempt.
        if (active && reset_disposition && same_attempt(*active, request)) { return {}; }
        if (active && !same_attempt(*active, request)) {
            if (!reset_disposition || running || queued || request.step != ResetStep::quiesce) { return {}; }
            active.reset();
            reply.reset();
        }
        if (request.step == ResetStep::quiesce && !active) {
            active = request;
            reset_disposition.reset();
            quiesced = false;
            fence = true;
            published.store(nullptr);
        }
        if (!active || !same_attempt(*active, request) ||
            (request.step != ResetStep::quiesce && !quiesced) ||
            (request.step == ResetStep::verify && !admission->purge_recorded)) { return {}; }
        if (reply && reply->first == request.step) {
            if (sequence == std::numeric_limits<std::uint64_t>::max()) { return {}; }
            ResetStepReceipt result;
            static_cast<ResetStepRequest&>(result) = request;
            result.outcome = reply->second;
            result.sequence = ++sequence;
            reply.reset();
            if (result.outcome == ResetStepOutcome::done) {
                if (request.step == ResetStep::quiesce) { quiesced = true; }
                if (request.step == ResetStep::purge) { admission->purge_recorded = true; }
            }
            return result;
        }
        if (queued || running || reply) { return {}; }
        queued = ResetJob{request, admission->lease, admission->attempt_live};
        wake.notify_one();
        return {};
    }

    void finish(ResetDisposition disposition) noexcept {
        std::lock_guard lock(mutex);
        if (admission) { admission->attempt_live->store(false); }
        if (active) { reset_disposition = disposition; }
        wake.notify_one();
    }

    const OwnerId session;
    std::atomic<std::shared_ptr<ConfirmedJournalService>> published;

private:
    [[nodiscard]] bool barrier(JournalResetCut cut, const ResetJob& job, std::stop_token stop) const {
        return job.live(stop) && (!lab_barrier || lab_barrier(cut, stop)) && job.live(stop);
    }

    bool execute(const ResetJob& job, std::stop_token stop) {
        switch (job.request.step) {
        case ResetStep::quiesce:
            if (!barrier(JournalResetCut::before_quiesce, job, stop)) { return false; }
            if (writer) {
                const auto state = writer->stop(std::chrono::milliseconds{0}).state;
                writer.reset();
                return state == JournalServiceState::stopped && job.live(stop);
            }
            return job.live(stop);
        case ResetStep::purge: {
            if (!barrier(JournalResetCut::before_purge, job, stop)) { return false; }
            const auto entries = dir.inspect();
            if (!entries) { return false; }
            for (std::size_t i = 0; i != files.size(); ++i) {
                if ((*entries)[i] && (!job.live(stop) || !dir.remove(i, *(*entries)[i]))) { return false; }
            }
            return barrier(JournalResetCut::before_sync, job, stop) && dir.sync() && dir.empty() &&
                barrier(JournalResetCut::after_sync, job, stop);
        }
        case ResetStep::verify:
            return job.live(stop) && dir.empty() && barrier(JournalResetCut::after_verify, job, stop) && dir.empty();
        }
        return false;
    }

    void run(std::stop_token stop) noexcept {
        for (;;) {
            std::optional<ResetJob> job;
            bool start{};
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, stop, [this] { return queued || open_pending; });
                if (stop.stop_requested()) { break; }
                job = std::exchange(queued, {});
                start = std::exchange(open_pending, false) && !fence;
                running = true;
            }
            if (job) {
                bool ok{};
                try { ok = execute(*job, stop); } catch (...) { }
                std::lock_guard lock(mutex);
                if (job->live(stop)) {
                    reply.emplace(job->request.step, ok ? ResetStepOutcome::done : ResetStepOutcome::failed);
                }
                running = false;
            } else {
                try {
                    if (start) {
                        if (writer) { (void)writer->stop(std::chrono::milliseconds{0}); writer.reset(); }
                        if (dir.inspect()) {
                            writer = std::make_shared<ConfirmedJournalService>();
                            (void)writer->start(dir.path());
                        }
                    }
                } catch (...) { }
                std::lock_guard lock(mutex);
                if (!fence) { published.store(writer); }
                running = false;
            }
        }
        published.store(nullptr);
        if (writer) { (void)writer->stop(std::chrono::milliseconds{500}); }
    }

    JournalDirectory dir;
    LabBarrier lab_barrier;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::optional<JournalEpoch> bound;
    std::optional<Admission> admission;
    std::optional<ResetStepRequest> active;
    std::optional<ResetJob> queued;
    std::optional<std::pair<ResetStep, ResetStepOutcome>> reply;
    std::optional<ResetDisposition> reset_disposition;
    std::uint64_t sequence{};
    bool quiesced{}, fence{}, open_pending{}, running{};
    std::shared_ptr<ConfirmedJournalService> writer;
    std::jthread worker;
};

JournalResetParticipant::JournalResetParticipant(std::filesystem::path directory, OwnerId session, LabBarrier barrier)
    : impl_(std::make_unique<Impl>(std::move(directory), session, std::move(barrier))) {}
JournalResetParticipant::~JournalResetParticipant() = default;
bool JournalResetParticipant::bind_admission(const ResetAdmissionRequest& request,
                                             std::shared_ptr<const AdmissionLease> lease) {
    return impl_->bind(request, std::move(lease));
}
void JournalResetParticipant::admit_view(const OwnerView& view) { impl_->admit_view(view); }
std::shared_ptr<ConfirmedJournalService> JournalResetParticipant::service() const noexcept { return impl_->published.load(); }
OwnerId JournalResetParticipant::session_epoch() const noexcept { return impl_->session; }
std::optional<ResetStepReceipt> JournalResetParticipant::step(const ResetStepRequest& request) const { return impl_->step(request); }
void JournalResetParticipant::finish_attempt(ResetDisposition disposition) const noexcept { impl_->finish(disposition); }
}  // namespace sbk::edge::manager
