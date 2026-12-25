#pragma once
#include <sbk_edge/update/development/manager_catalog.hpp>
#include <sbk_edge/update/development/file_backend.hpp>
#include <sbk_edge/update/storage_readers.hpp>
#include <sbk_edge/update/trial_journal.hpp>
#include <sbk_edge/config/startup_metadata.hpp>
#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include <array>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace sbk::edge::update::development {
struct SupervisorPublicationPath {
    std::filesystem::path root;
    std::string path;
};
struct StartupFilePaths {
    std::filesystem::path root;
    std::array<std::string, 3> files; // manager/runtime/connector, stable IDs in settings.
    std::optional<SupervisorPublicationPath> supervisor{};
};
struct StorageCatalogSettings {
    std::filesystem::path hardware, endpoint, keys;
    config::StartupMetadata metadata;
    std::optional<StartupFilePaths> startup{};
};
[[nodiscard]] std::optional<StorageCatalogSettings> parse_storage_catalog_settings(std::string_view) noexcept;
struct StartupServiceSource {
    std::string component;
    std::uint32_t pid{};
    config::StartupMetadata metadata;
};
struct StartupInventory {
    Identity supervisor{};
    std::array<StartupServiceSource, 3> services;
    ServiceContext context;
    std::string archive_profile;
    std::int64_t sampled_ms{};
};
struct SupervisedProcess {
    std::string component;
    platform::linux::ProcessBirth birth;
    platform::linux::ExecutableFileIdentity image;
    std::uint32_t uid{}, gid{};
    bool operator==(const SupervisedProcess&) const = default;
};
class SupervisorStartupView;
struct SupervisorCapture {
    platform::linux::ReleaseFilesError error{platform::linux::ReleaseFilesError::none};
    std::shared_ptr<const SupervisorStartupView> view;
};
[[nodiscard]] SupervisorCapture capture_supervised_startup(const StartupFilePaths&,
    std::shared_ptr<const platform::linux::ObservedLinuxSystem>, const UpdateWindow&,
    std::optional<Digest> fallback_source_plan = {}) noexcept;
// Protected root publisher + actual kernel PID births/liveness. This is not
// installed/current-image/boot proof until matched with the signed current tree.
class SupervisorStartupView final {
public:
    ~SupervisorStartupView();
    SupervisorStartupView(const SupervisorStartupView&) = delete;
    SupervisorStartupView& operator=(const SupervisorStartupView&) = delete;
    [[nodiscard]] const StartupInventory& startup() const noexcept;
    // Exact authenticated immutable snapshot used by this view. Valid only
    // while the view lives; does not renew publication freshness or admission.
    [[nodiscard]] std::string_view publication_bytes() const noexcept;
    [[nodiscard]] std::span<const SupervisedProcess> processes() const noexcept;
    [[nodiscard]] platform::linux::ProcessBirth publisher() const noexcept;
    [[nodiscard]] std::uint64_t sequence() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] bool same_context(const SupervisorStartupView&) const noexcept;
    [[nodiscard]] platform::linux::ReleaseFilesError check(const UpdateWindow&) const noexcept;
    [[nodiscard]] platform::linux::ReleaseFilesError match_current(const platform::linux::VerifiedReleaseFiles&, const UpdateWindow&) const noexcept;
private:
    friend SupervisorCapture capture_supervised_startup(const StartupFilePaths&,
        std::shared_ptr<const platform::linux::ObservedLinuxSystem>, const UpdateWindow&, std::optional<Digest>) noexcept;
    struct Impl;
    explicit SupervisorStartupView(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
// Trusted local supervisor input only. Parsing never authenticates its producer
// or proves that startup files on disk still equal these applied bytes.
[[nodiscard]] std::optional<StartupInventory> parse_startup_inventory(std::string_view) noexcept;
struct StorageSourceFacts {
    std::vector<OwnerStorageRequirement> owners;
    std::vector<StartupConfigRequirement> startup;
    bool config_storage_inventory{};
};
// Actual config-control/retained ranges are optional for legacy pure projection.
// Collector requires them. Neither mode proves complete target/startup/admission.
[[nodiscard]] std::optional<StorageSourceFacts> project_storage_sources(const ManagerConfigCatalog&,
    const TrialJournalObservation&, const FileBackendStorageObservation&, const StartupInventory&) noexcept;
struct StorageSourceCapture {
    Identity updater{}, boot{};
    std::uint64_t sequence{};
    StartupInventory startup;
    ManagerConfigCatalog manager;
    TrialJournalObservation journal;
    FileBackendStorageObservation backend;
    Digest admission_raw_sha256{};
    config::StartupMetadata updater_configuration;
    StorageSourceFacts facts;
    std::int64_t captured_ms{}, valid_until_ms{};
    std::shared_ptr<const platform::linux::ObservedLinuxSystem> system{};
    std::shared_ptr<const platform::linux::ProtectedStartupFiles> persisted_startup{};
    std::shared_ptr<const SupervisorStartupView> supervisor{};
};
enum class StorageSourceError { none, unavailable, expired, cancelled, clock, startup, manager, context, storage, conflict, invalid, capacity, platform };
struct StorageSourceResult {
    StorageSourceError error{StorageSourceError::unavailable};
    std::optional<StorageSourceCapture> capture;
    CatalogReadFailure manager_failure{CatalogReadFailure::none};
    platform::linux::ReleaseFilesError native_error{platform::linux::ReleaseFilesError::none};
    std::string_view stage{};
};
// One serial updater owner, same backend/journal/control root locks and one
// Manager client. Does not create a thread/context/listener or install grant.
class StorageSourceCollector final {
public:
    StorageSourceCollector(ManagerCatalogClient&, TrialJournal&, FileTrialBackend&, platform::DurableFiles&,
        LabAdmission, Identity updater, Identity boot, config::StartupMetadata updater_config,
        std::optional<StartupFilePaths> startup = {});
    ~StorageSourceCollector();
    StorageSourceCollector(const StorageSourceCollector&) = delete;
    StorageSourceCollector& operator=(const StorageSourceCollector&) = delete;
    [[nodiscard]] StorageSourceResult capture(const StartupInventory&, const UpdateWindow&) noexcept;
    [[nodiscard]] StorageSourceResult capture_current(const UpdateWindow&) noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
