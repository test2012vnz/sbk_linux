#pragma once
#include <sbk_edge/storage/config_branch_registry.hpp>
#include <utility>

namespace sbk::edge::storage {
inline constexpr std::size_t config_branch_selection_max_bytes=16U*1024U;
inline constexpr std::size_t config_branch_selection_slot_limit=8;
struct ConfigBranchPreparedReference {
    std::string operation_id,plan_sha256;
    bool operator==(const ConfigBranchPreparedReference&) const = default;
};
struct ConfigBranchSlotSelection {
    std::string slot,release_sha256;
    std::uint64_t install_generation{};
    std::optional<std::string> install_operation_id,job_id;
    std::string branch_id,reset_epoch;
    std::uint64_t reset_generation{};
    ConfigVersion initial_version;
    std::optional<ConfigBranchPreparedReference> prepared;
    bool operator==(const ConfigBranchSlotSelection&) const = default;
};
struct ConfigBranchSelections {
    std::string selection_id,registry_id;
    std::uint64_t revision{1};
    std::vector<ConfigBranchSlotSelection> slots;
    bool operator==(const ConfigBranchSelections&) const = default;
};
class ConfigBranchSelectionDocument;
enum class ConfigBranchSelectionError { none,invalid,hash_failed,capacity };
struct ConfigBranchSelectionParse {
    std::shared_ptr<const ConfigBranchSelectionDocument> document;
    ConfigBranchSelectionError error{ConfigBranchSelectionError::invalid};
};
[[nodiscard]] std::optional<std::string> encode_config_branch_selections(const ConfigBranchSelections&) noexcept;
[[nodiscard]] ConfigBranchSelectionParse parse_config_branch_selections(std::string_view) noexcept;
// Parsed bytes/digest only. Neither constructor provenance nor install authority.
class ConfigBranchSelectionDocument final {
public:
    [[nodiscard]] const ConfigBranchSelections& selections() const noexcept {return state_;}
    [[nodiscard]] const std::string& sha256() const noexcept {return digest_;}
    [[nodiscard]] std::string_view bytes() const noexcept {return bytes_;}
private:
    friend ConfigBranchSelectionParse parse_config_branch_selections(std::string_view) noexcept;
    ConfigBranchSelectionDocument(ConfigBranchSelections state,std::string bytes,std::string digest)
        :state_(std::move(state)),bytes_(std::move(bytes)),digest_(std::move(digest)) {}
    const ConfigBranchSelections state_;
    const std::string bytes_,digest_;
};
struct ConfigBranchSelectionResult {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const ConfigBranchSelectionDocument> document;
};
// Dedicated protected Root metadata root, one serial owner. Persistence only;
// caller must validate actual install/readers/branch proof before publication.
class ConfigBranchSelectionStore final {
public:
    explicit ConfigBranchSelectionStore(std::unique_ptr<platform::DurableFiles>,std::uint64_t free_floor_bytes=64U*1024U);
    ~ConfigBranchSelectionStore();
    [[nodiscard]] ConfigBranchSelectionResult open(FileOperation={});
    [[nodiscard]] ConfigBranchSelectionResult commit(std::uint64_t expected_revision,ConfigBranchSelections,FileOperation={});
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace sbk::edge::storage
