#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::platform {

enum class FileError { none, invalid_path, missing, exists, unsafe, locked, io, no_space, limit, unsupported, cancelled };
struct FileResult {
    FileError error{FileError::none};
    [[nodiscard]] bool ok() const noexcept { return error == FileError::none; }
};
struct FileBytes : FileResult { std::string bytes; };
struct FileRead : FileResult { std::size_t bytes{}; };
struct FileNodeId {
    std::uint64_t device{}, inode{};
    bool operator==(const FileNodeId&) const = default;
};
struct FileEntry {
    std::string name;
    bool directory{};
    std::uint64_t bytes{};
    FileNodeId identity{};
    bool operator==(const FileEntry&) const = default;
};
struct FileEntries : FileResult { std::vector<FileEntry> entries; };
struct FileSpace : FileResult { std::uint64_t available_bytes{}; };
struct FileRootIdentity : FileResult { FileNodeId identity; };
struct FileAllocation { std::string path; std::uint64_t bytes{}; };
struct FileWork {
    bool (*admitted)(const void*) noexcept{};
    const void* context{};
};
inline constexpr std::size_t reserved_file_limit = 128;
inline constexpr std::uint64_t reserved_bytes_limit = 128U*1024U*1024U;
inline constexpr std::size_t reserved_chunk_bytes = 64U*1024U;
// Holds real destination inodes/extents and the owner/root lease. Serial caller.
// finish syncs/closes files; caller syncs containing directories before publish.
// Destruction only closes descriptors. Explicit discard never removes a name
// whose inode/parent has changed; failed/unselected staging belongs to recovery.
class ReservedFiles {
public:
    virtual ~ReservedFiles() = default;
    [[nodiscard]] virtual FileResult append(std::string_view path, std::span<const char>, FileWork = {}) = 0;
    [[nodiscard]] virtual FileResult finish(FileWork = {}) = 0;
    [[nodiscard]] virtual FileResult discard() = 0;
};
// A failed allocation may still own partial reservations for explicit discard.
struct FileReservation : FileResult { std::unique_ptr<ReservedFiles> files; };
inline constexpr std::uint64_t reserved_record_bytes_limit = reserved_chunk_bytes;
struct ReservedRecordIdentity {
    std::string path;
    std::uint64_t capacity_bytes{};
    FileNodeId parent, file;
    bool operator==(const ReservedRecordIdentity&) const = default;
};
// Resource inventory only. A trusted owner must persist/bind it to the job and
// track consumption; zero-filled bytes do not prove absence of an effect/grant.
struct RecordReservationInventory {
    FileNodeId root, owner_lock;
    std::vector<ReservedRecordIdentity> records;
    bool operator==(const RecordReservationInventory&) const = default;
};
class ReservedRecords {
public:
    virtual ~ReservedRecords() = default;
    [[nodiscard]] virtual const RecordReservationInventory& inventory() const noexcept = 0;
    // Writes an unselected reserved inode once, truncates to actual payload,
    // syncs/closes it and syncs its parent. Does not publish/rename any record.
    // Error may leave payload; destruction only closes, never unlinks evidence.
    [[nodiscard]] virtual FileResult write_record(std::string_view, std::span<const char>, FileWork = {}) = 0;
};
struct FileRecordReservation : FileResult { std::unique_ptr<ReservedRecords> files; };
class DurableFiles;
enum class FileRootMode { create, existing };
struct FileRootOpen : FileResult { std::unique_ptr<DurableFiles> files; };

// Serial owner only. Paths are root-relative; an empty path denotes the root
// for list/sync only. Implementations hold the root and exclusive owner lock.
class DurableFiles {
public:
    virtual ~DurableFiles() = default;
    [[nodiscard]] virtual FileResult check_root() = 0;
    [[nodiscard]] virtual FileRootIdentity root_identity() { return {{FileError::unsupported}, {}}; }
    // Single child name, opened relative to this pinned root. Create is an
    // exclusive directory+lock transaction; existing never creates/repairs.
    // New lock/child/parent are synced before success. No cleanup on failure.
    [[nodiscard]] virtual FileRootOpen open_root(std::string_view,FileRootMode) { return {{FileError::unsupported},{}}; }
    [[nodiscard]] virtual FileReservation reserve_new_files(std::span<const FileAllocation>, std::uint64_t,
                                                           FileWork = {}) { return {{FileError::unsupported}, {}}; }
    // Re-establish allocation/durability on already verified unselected files.
    // No create/truncate/payload write; returned group cannot discard old files.
    [[nodiscard]] virtual FileReservation confirm_existing_files(std::span<const FileAllocation>,std::uint64_t,
                                                                FileWork = {}) { return {{FileError::unsupported}, {}}; }
    // Checks physical capacity on a pinned regular child of the locked root.
    [[nodiscard]] virtual FileResult verify_allocated_file(const FileEntry&, FileWork = {}) { return {FileError::unsupported}; }
    // Rewrites an unselected, fully allocated inode and shrinks it to the
    // payload length before syncing. No create, allocation, rename or unlink.
    [[nodiscard]] virtual FileResult write_allocated_file(const FileEntry&, std::string_view, FileWork = {}) {
        return {FileError::unsupported};
    }
    [[nodiscard]] virtual FileResult create_directory(std::string_view path) = 0;
    // Exclusive regular-file create, full write, file sync and checked close.
    [[nodiscard]] virtual FileResult write_new(std::string_view path, std::string_view bytes) = 0;
    [[nodiscard]] virtual FileBytes read(std::string_view path, std::size_t max_bytes) = 0;
    // No intermediate byte buffer. On error returns zero bytes, but output may
    // contain partial data. The caller owns cleanup of the entire buffer.
    [[nodiscard]] virtual FileRead read_into(std::string_view, std::span<char>) {
        return {{FileError::unsupported}, 0};
    }
    [[nodiscard]] virtual FileResult sync_directory(std::string_view path) = 0;
    [[nodiscard]] virtual FileResult publish_directory(std::string_view from, std::string_view to) = 0;
    // Atomic name replacement only: caller must sync the containing directory.
    [[nodiscard]] virtual FileResult replace_file(std::string_view from, std::string_view to) = 0;
    // Atomic exchange of two allocated regular children, preserving both
    // original inodes/extents. No create/unlink/fallback sequence. Caller syncs
    // the directory. An error after exchange requires reopening the state.
    [[nodiscard]] virtual FileResult exchange_allocated_files(const FileEntry&, const FileEntry&, FileWork = {}) {
        return {FileError::unsupported};
    }
    [[nodiscard]] virtual FileResult remove_file(std::string_view path) = 0;
    [[nodiscard]] virtual FileResult remove_directory(std::string_view path) = 0;
    [[nodiscard]] virtual FileEntries list(std::string_view path, std::size_t max_entries) = 0;
    [[nodiscard]] virtual FileSpace space() = 0;
    // Real capacity/inodes for future bounded records. Success includes file
    // and parent sync; unused records survive process death without auto-delete.
    [[nodiscard]] virtual FileRecordReservation reserve_records(std::span<const FileAllocation>,std::uint64_t,
                                                               FileWork = {}) { return {{FileError::unsupported},{}}; }
    // Re-establish capacity of untouched zero-filled staging on exact root/lock/
    // parent/file IDs. May allocate again; not proof that extents were retained.
    // Never creates a name or overwrites a partial payload.
    [[nodiscard]] virtual FileRecordReservation resume_unused_records(const RecordReservationInventory&,std::uint64_t,
                                                                     FileWork = {}) { return {{FileError::unsupported},{}}; }
    // Read-only verification of a reserved inode at its staging or published
    // name. Does not allocate/sync/repair and never derives effect authority.
    [[nodiscard]] virtual FileResult verify_reserved_record(const RecordReservationInventory&,std::string_view,
        std::string_view,std::span<const char>,FileWork = {}) { return {FileError::unsupported}; }
    // Strict unused-capacity path. Missing extents are refused, never repaired.
    // Verification is read-only, including no sync; open returns a one-write
    // handle after checking/syncing existing capacity without allocation.
    [[nodiscard]] virtual FileResult verify_unused_records(const RecordReservationInventory&,FileWork = {}) { return {FileError::unsupported}; }
    [[nodiscard]] virtual FileRecordReservation open_unused_records(const RecordReservationInventory&,std::uint64_t,
        FileWork = {}) { return {{FileError::unsupported},{}}; }
};
}  // namespace sbk::edge::platform
