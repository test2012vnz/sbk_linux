#include "credential_manifest.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>
#include <utility>

namespace sbk::edge::vpn {
namespace {

using detail::Manifest;
using detail::SlotFiles;
using platform::DurableFiles;
using platform::FileEntries;
using platform::FileError;
using Status = CredentialStoreStatus;

constexpr std::string_view lock_name = "owner.lock";
constexpr std::string_view initialized_name = "store.marker";
constexpr std::string_view initialized_content = "sbk-edge-vpn-store-v1\n";
constexpr std::string_view manifest_name = "manifest.json";
constexpr std::string_view manifest_temp = "manifest.tmp";
constexpr std::string_view staging_name = "staging";
constexpr std::string_view generation_prefix = "g-";
// Format v2 keeps up to 3 referenced generations (active, previous, staged) + staging + 1 orphan.
constexpr std::size_t max_directories = 5;
constexpr std::size_t max_root_entries = max_directories + 4;
constexpr std::uint64_t stage_space_reserve = 64 * 1024;
constexpr auto max_revision = std::numeric_limits<CredentialRevision>::max() - 1;

struct Directory {
    std::string name;
    FileEntries entries;
    CredentialRevision generation{};  // Zero denotes the staging directory.
};

std::string generation_name(CredentialRevision revision) {
    return std::string(generation_prefix) + std::to_string(revision);
}

std::optional<CredentialRevision> parse_generation(std::string_view name) {
    if (!name.starts_with(generation_prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(generation_prefix.size());
    if (name.empty() || name.front() == '0') {
        return std::nullopt;
    }
    CredentialRevision value = 0;
    const auto end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value < 2 || value > max_revision) {
        return std::nullopt;
    }
    return value;
}

std::string child_name(std::string_view dir, std::string_view file) {
    return std::string(dir) + '/' + std::string(file);
}

std::size_t material_limit(std::size_t index) {
    return index == 1 ? CredentialLimits::private_key_bytes : CredentialLimits::certificate_bytes;
}

bool known_contents(const FileEntries& listing, std::size_t max_index) {
    if (!listing.ok()) {
        return false;
    }
    for (const auto& entry : listing.entries) {
        const auto& names = detail::material_names;
        const auto found = std::find(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(max_index), entry.name);
        if (entry.directory || found == names.begin() + static_cast<std::ptrdiff_t>(max_index) ||
            entry.bytes > material_limit(static_cast<std::size_t>(found - names.begin()))) {
            return false;
        }
    }
    return true;
}

bool matches_manifest_v1(DurableFiles& files, const Directory& directory, const Manifest& manifest) {
    if (!known_contents(directory.entries, detail::v1_material_count_max) ||
        directory.entries.entries.size() != manifest.material_count) {
        return false;
    }
    CredentialKeyBuffer bytes;
    for (std::size_t i = 0; i < manifest.material_count; ++i) {
        const auto read = files.read_into(child_name(directory.name, detail::material_names[i]),
                                          bytes.buffer().first(material_limit(i)));
        if (!read.ok() || read.bytes == 0) {
            return false;
        }
        const auto digest = detail::hash_blob({bytes.buffer().data(), read.bytes});
        if (!digest || *digest != manifest.digests[i]) {
            return false;
        }
    }
    return true;
}

bool matches_slot_v2(DurableFiles& files, const Directory& directory, const SlotFiles& slot) {
    if (!known_contents(directory.entries, detail::v2_material_count_max) ||
        directory.entries.entries.size() != slot.total_files()) {
        return false;
    }
    CredentialKeyBuffer bytes;
    for (std::size_t pos = 0; pos < slot.total_files(); ++pos) {
        const auto idx = slot.index_for_slot_position(pos);
        const auto read = files.read_into(child_name(directory.name, detail::material_names[idx]),
                                          bytes.buffer().first(material_limit(idx)));
        if (!read.ok() || read.bytes == 0) {
            return false;
        }
        const auto digest = detail::hash_blob({bytes.buffer().data(), read.bytes});
        if (!digest || *digest != slot.digests[idx]) {
            return false;
        }
    }
    return true;
}

bool purge_directory(DurableFiles& files, const Directory& directory) {
    for (const auto& entry : directory.entries.entries) {
        if (!files.remove_file(child_name(directory.name, entry.name)).ok()) {
            return false;
        }
    }
    return files.remove_directory(directory.name).ok();
}

bool purge_generation_by_name(DurableFiles& files, std::string_view dir_name) {
    auto listing = files.list(dir_name, detail::v2_material_count_max);
    if (!listing.ok()) {
        return false;
    }
    return purge_directory(files, Directory{std::string(dir_name), std::move(listing), 0});
}

Status mutation_error(FileError error) {
    return error == FileError::no_space || error == FileError::limit ? Status::capacity : Status::io_error;
}

bool is_revoked(const CredentialStoreSnapshot& snapshot,
                CredentialRevision generation, const std::array<unsigned char, 32>& leaf_sha256) {
    return std::any_of(snapshot.revocations.begin(), snapshot.revocations.end(), [&](const auto& tomb) {
        return tomb.generation == generation || tomb.leaf_sha256 == leaf_sha256;
    });
}

void refresh_binding_digest(CredentialStoreSnapshot& snapshot) {
    if (snapshot.trial) {
        snapshot.binding_digest = snapshot.trial->binding_digest;
    } else if (snapshot.active) {
        snapshot.binding_digest = snapshot.active->binding_digest;
    } else {
        snapshot.binding_digest = {};
    }
    if (snapshot.staged_v2) {
        const auto& s = *snapshot.staged_v2;
        snapshot.staged = StagedCredential{
            s.generation, s.credential_ref, s.trust_ref, s.local_identity, s.validation};
    } else if (snapshot.format_version == 2) {
        snapshot.staged.reset();
    }
}

std::set<std::string> expected_generation_dirs(const Manifest& manifest) {
    std::set<std::string> dirs;
    if (manifest.snapshot.format_version == 1) {
        if (manifest.snapshot.staged) {
            dirs.insert(generation_name(manifest.snapshot.staged->generation));
        }
        return dirs;
    }
    if (manifest.snapshot.staged_v2) {
        dirs.insert(generation_name(manifest.snapshot.staged_v2->generation));
    }
    if (manifest.snapshot.active) {
        dirs.insert(generation_name(manifest.snapshot.active->generation));
    }
    if (manifest.snapshot.previous) {
        dirs.insert(generation_name(manifest.snapshot.previous->generation));
    }
    return dirs;
}

}  // namespace

struct CredentialStore::Impl {
    explicit Impl(std::unique_ptr<DurableFiles> lease) : files(std::move(lease)) {}

    Status reopen() {
        const auto listing = files->list("", max_root_entries);
        if (!listing.ok()) {
            return Status::recovery_required;
        }
        bool has_lock = false;
        bool has_marker = false;
        bool has_manifest = false;
        bool has_temp = false;
        std::vector<Directory> directories;
        directories.reserve(max_directories);
        for (const auto& entry : listing.entries) {
            if (entry.directory) {
                const auto generation = parse_generation(entry.name);
                if ((!generation && entry.name != staging_name) || directories.size() == max_directories) {
                    return Status::recovery_required;
                }
                auto children = files->list(entry.name, detail::v2_material_count_max);
                if (!known_contents(children, detail::v2_material_count_max)) {
                    return Status::recovery_required;
                }
                directories.push_back({entry.name, std::move(children), generation.value_or(0)});
            } else if (entry.name == lock_name) {
                has_lock = true;
            } else if (entry.name == initialized_name && entry.bytes == initialized_content.size()) {
                has_marker = true;
            } else if (entry.name == manifest_name && entry.bytes <= detail::manifest_limit) {
                has_manifest = true;
            } else if (entry.name == manifest_temp && entry.bytes <= detail::manifest_limit) {
                has_temp = true;
            } else {
                return Status::recovery_required;
            }
        }
        if (!has_lock || has_manifest != has_marker || (!has_manifest && (has_temp || !directories.empty()))) {
            return Status::recovery_required;
        }
        if (!has_manifest) {
            return Status::ok;
        }
        const auto marker = files->read(initialized_name, initialized_content.size());
        if (!marker.ok() || marker.bytes != initialized_content) {
            return Status::recovery_required;
        }

        auto bytes = files->read(manifest_name, detail::manifest_limit);
        auto loaded = bytes.ok() ? detail::parse_manifest(bytes.bytes) : std::nullopt;
        if (!loaded) {
            return Status::recovery_required;
        }

        if (loaded->snapshot.format_version == 1) {
            // Preserve exact v1 reopen semantics & directory cap (max 4 directories in v1).
            if (directories.size() > 4) {
                return Status::recovery_required;
            }
            const auto revision = loaded->snapshot.revision;
            const auto& staged = loaded->snapshot.staged;
            bool found_staged = false;
            for (const auto& directory : directories) {
                if (staged && directory.generation == staged->generation) {
                    if (!matches_manifest_v1(*files, directory, *loaded)) {
                        return Status::recovery_required;
                    }
                    found_staged = true;
                    continue;
                }
                if (staged || (directory.generation != 0 &&
                    directory.generation != revision + 1 && directory.generation != revision - 1)) {
                    return Status::recovery_required;
                }
            }
            if (staged && !found_staged) {
                return Status::recovery_required;
            }
        } else {
            // Format v2: verify every referenced slot directory and allow bounded orphan cleanup.
            const auto check_ref = [&](const std::optional<CredentialSlotRecord>& slot,
                                       const std::optional<SlotFiles>& slot_files,
                                       bool& found_flag) -> bool {
                if (!slot) {
                    found_flag = true;
                    return true;
                }
                for (const auto& dir : directories) {
                    if (dir.generation == slot->generation) {
                        if (!slot_files || !matches_slot_v2(*files, dir, *slot_files)) {
                            return false;
                        }
                        found_flag = true;
                        return true;
                    }
                }
                return false;
            };
            bool found_staged = false;
            bool found_active = false;
            bool found_previous = false;
            if (!check_ref(loaded->snapshot.staged_v2, loaded->staged_files, found_staged) ||
                !check_ref(loaded->snapshot.active, loaded->active_files, found_active) ||
                !check_ref(loaded->snapshot.previous, loaded->previous_files, found_previous) ||
                !found_staged || !found_active || !found_previous) {
                return Status::recovery_required;
            }
            const auto referenced = expected_generation_dirs(*loaded);
            std::size_t orphan_count = 0;
            for (const auto& dir : directories) {
                if (referenced.contains(dir.name)) {
                    continue;
                }
                if (dir.generation != 0 && dir.generation > loaded->snapshot.revision + 1) {
                    return Status::recovery_required;
                }
                if (++orphan_count > 2) {
                    return Status::recovery_required;
                }
            }
        }

        // Stabilize inspected manifest before deleting any unreferenced target.
        if (!files->sync_directory("").ok()) {
            return Status::recovery_required;
        }
        bool cleanup_changed = has_temp;
        if (has_temp && !files->remove_file(manifest_temp).ok()) {
            return Status::cleanup_pending;
        }
        const auto keep = expected_generation_dirs(*loaded);
        for (const auto& directory : directories) {
            if (keep.contains(directory.name)) {
                continue;
            }
            if (!purge_directory(*files, directory)) {
                return Status::cleanup_pending;
            }
            cleanup_changed = true;
        }
        if (cleanup_changed && !files->sync_directory("").ok()) {
            return Status::cleanup_pending;
        }
        manifest = std::move(*loaded);
        committed_bytes = std::move(bytes.bytes);
        return Status::ok;
    }

    Status check_mutation(CredentialRevision expected) {
        if (fenced) {
            return Status::recovery_required;
        }
        if (expected != manifest.snapshot.revision) {
            return Status::conflict;
        }
        const auto expected_dirs = expected_generation_dirs(manifest);
        const auto current = files->list("", max_root_entries);
        const std::size_t expected_entries = std::size_t{1} + (expected != 0 ? 2U : 0U) + expected_dirs.size();
        if (!current.ok() || current.entries.size() != expected_entries ||
            !std::all_of(current.entries.begin(), current.entries.end(), [&](const auto& entry) {
                if (entry.directory) {
                    return expected_dirs.contains(entry.name);
                }
                return entry.name == lock_name || (expected != 0 &&
                    ((entry.name == manifest_name && entry.bytes <= detail::manifest_limit) ||
                     (entry.name == initialized_name && entry.bytes == initialized_content.size())));
            })) {
            fenced = true;
            return Status::recovery_required;
        }
        if (expected != 0) {
            const auto marker = files->read(initialized_name, initialized_content.size());
            const auto bytes = files->read(manifest_name, detail::manifest_limit);
            if (!marker.ok() || marker.bytes != initialized_content ||
                !bytes.ok() || bytes.bytes != committed_bytes) {
                fenced = true;
                return Status::recovery_required;
            }
        }
        return Status::ok;
    }

    Status commit(Manifest next, std::string bytes) {
        if (const auto result = files->write_new(manifest_temp, bytes); !result.ok()) {
            return mutation_error(result.error);
        }
        if (!files->replace_file(manifest_temp, manifest_name).ok() || !files->sync_directory("").ok()) {
            return Status::indeterminate;
        }
        manifest = std::move(next);
        committed_bytes = std::move(bytes);
        return Status::ok;
    }

    CredentialMaterialRead read_slot_material(
        const CredentialSlotRecord& record, const SlotFiles& slot_files) {
        auto fail_closed = [&] {
            fenced = true;
            return CredentialMaterialRead{Status::recovery_required, std::nullopt};
        };
        const auto name = generation_name(record.generation);
        auto entries = files->list(name, detail::v2_material_count_max);
        if (!known_contents(entries, detail::v2_material_count_max) ||
            entries.entries.size() != slot_files.total_files()) {
            return fail_closed();
        }

        StoredCredentialMaterial material;
        material.credential = StagedCredential{
            record.generation, record.credential_ref, record.trust_ref,
            record.local_identity, record.validation};
        material.binding_digest = record.binding_digest;

        auto leaf = files->read(child_name(name, detail::material_names[0]),
                                CredentialLimits::certificate_bytes);
        const auto leaf_digest = leaf.ok() && !leaf.bytes.empty() ? detail::hash_blob(leaf.bytes) : std::nullopt;
        if (!leaf_digest || *leaf_digest != slot_files.digests[0]) {
            return fail_closed();
        }
        material.leaf_certificate = std::move(leaf.bytes);

        const auto key = files->read_into(child_name(name, detail::material_names[1]),
            material.private_key.buffer().first(CredentialLimits::private_key_bytes));
        const auto key_digest = key.ok() && key.bytes != 0
            ? detail::hash_blob({material.private_key.buffer().data(), key.bytes}) : std::nullopt;
        if (!key_digest || *key_digest != slot_files.digests[1]) {
            return fail_closed();
        }
        material.private_key_size = key.bytes;

        material.intermediate_count = slot_files.intermediate_count;
        for (std::size_t i = 0; i < material.intermediate_count; ++i) {
            const std::size_t idx = 2 + i;
            auto cert = files->read(child_name(name, detail::material_names[idx]),
                                    CredentialLimits::certificate_bytes);
            const auto digest = cert.ok() && !cert.bytes.empty() ? detail::hash_blob(cert.bytes) : std::nullopt;
            if (!digest || *digest != slot_files.digests[idx]) {
                return fail_closed();
            }
            material.intermediates[i] = std::move(cert.bytes);
        }

        material.remote_ca_count = slot_files.remote_ca_count;
        for (std::size_t i = 0; i < material.remote_ca_count; ++i) {
            const std::size_t idx = 6 + i;
            auto ca = files->read(child_name(name, detail::material_names[idx]),
                                  CredentialLimits::certificate_bytes);
            const auto digest = ca.ok() && !ca.bytes.empty() ? detail::hash_blob(ca.bytes) : std::nullopt;
            if (!digest || *digest != slot_files.digests[idx]) {
                return fail_closed();
            }
            material.remote_cas[i] = std::move(ca.bytes);
        }

        material.remote_crl_count = slot_files.remote_crl_count;
        for (std::size_t i = 0; i < material.remote_crl_count; ++i) {
            const std::size_t idx = 10 + i;
            auto crl = files->read(child_name(name, detail::material_names[idx]),
                                   CredentialLimits::certificate_bytes);
            const auto digest = crl.ok() && !crl.bytes.empty() ? detail::hash_blob(crl.bytes) : std::nullopt;
            if (!digest || *digest != slot_files.digests[idx]) {
                return fail_closed();
            }
            material.remote_crls[i] = std::move(crl.bytes);
        }
        return {Status::ok, std::move(material)};
    }

    CredentialStoreResult revalidate_slot_material(
        const CredentialSlotRecord& record, const SlotFiles& slot_files,
        const CredentialValidationPolicy& policy, bool require_crl) {
        auto read = read_slot_material(record, slot_files);
        if (!read.ok()) {
            return {read.status};
        }
        const auto& mat = *read.material;
        std::array<std::string_view, CredentialLimits::ca_count_per_group> int_views{};
        for (std::size_t i = 0; i < mat.intermediate_count; ++i) {
            int_views[i] = mat.intermediates[i];
        }
        const CredentialMaterialView local_view{
            mat.leaf_certificate,
            std::string_view{mat.private_key_view().data(), mat.private_key_view().size()},
            std::span<const std::string_view>{int_views.data(), mat.intermediate_count},
        };
        const auto local_res = validate_credential(local_view, policy);
        if (const auto* err = std::get_if<CredentialValidationError>(&local_res)) {
            return {Status::rejected_material, *err};
        }
        std::array<std::string_view, CredentialLimits::ca_count_per_group> ca_views{};
        for (std::size_t i = 0; i < mat.remote_ca_count; ++i) {
            ca_views[i] = mat.remote_cas[i];
        }
        std::array<std::string_view, CredentialLimits::ca_count_per_group> crl_views{};
        for (std::size_t i = 0; i < mat.remote_crl_count; ++i) {
            crl_views[i] = mat.remote_crls[i];
        }
        const RemoteTrustMaterialView trust_view{
            std::span<const std::string_view>{ca_views.data(), mat.remote_ca_count},
            std::span<const std::string_view>{crl_views.data(), mat.remote_crl_count},
            require_crl,
        };
        const auto trust_res = validate_remote_trust(trust_view, policy.trusted_utc);
        if (const auto* err = std::get_if<CredentialValidationError>(&trust_res)) {
            return {Status::rejected_material, *err};
        }
        return {Status::ok};
    }

    std::unique_ptr<DurableFiles> files;
    Manifest manifest;
    std::string committed_bytes;
    bool fenced{};
};

CredentialKeyBuffer::CredentialKeyBuffer() : bytes_(new char[CredentialLimits::private_key_bytes]) {}

void CredentialKeyBuffer::ClearKey::operator()(char* data) const noexcept {
    OPENSSL_cleanse(data, CredentialLimits::private_key_bytes);
    delete[] data;
}

std::span<char> CredentialKeyBuffer::buffer() noexcept {
    return bytes_ ? std::span{bytes_.get(), CredentialLimits::private_key_bytes} : std::span<char>{};
}

std::span<const char> CredentialKeyBuffer::buffer() const noexcept {
    return bytes_ ? std::span<const char>{bytes_.get(), CredentialLimits::private_key_bytes}
                  : std::span<const char>{};
}

CredentialStore::CredentialStore(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
CredentialStore::~CredentialStore() = default;

CredentialStoreOpen CredentialStore::open(std::unique_ptr<DurableFiles> files) {
    if (!files) {
        return {nullptr, Status::recovery_required};
    }
    auto impl = std::make_unique<Impl>(std::move(files));
    if (const auto status = impl->reopen(); status != Status::ok) {
        return {nullptr, status};
    }
    return {std::unique_ptr<CredentialStore>(new CredentialStore(std::move(impl))), Status::ok};
}

const CredentialStoreSnapshot* CredentialStore::inspect() const noexcept {
    return impl_->fenced ? nullptr : &impl_->manifest.snapshot;
}

bool CredentialStore::supports_reader_format(unsigned max_supported_format) const noexcept {
    if (impl_->fenced) {
        return false;
    }
    return impl_->manifest.snapshot.format_version <= max_supported_format;
}

CredentialStoreResult CredentialStore::initialize(CredentialRevision expected) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected != 0) {
        return {Status::conflict};
    }
    Manifest next{};
    next.snapshot.revision = 1;
    next.snapshot.format_version = 1;
    auto bytes = detail::serialize_manifest(next);
    impl_->fenced = true;
    auto& files = *impl_->files;
    if (const auto marker = files.write_new(initialized_name, initialized_content); !marker.ok()) {
        return {mutation_error(marker.error)};
    }
    if (const auto synced = files.sync_directory(""); !synced.ok()) {
        return {mutation_error(synced.error)};
    }
    const auto status = impl_->commit(std::move(next), std::move(bytes));
    impl_->fenced = status != Status::ok;
    return {status};
}

CredentialStoreResult CredentialStore::stage(CredentialRevision expected,
    std::string_view credential_ref, std::string_view trust_ref,
    const CredentialMaterialView& material, const CredentialValidationPolicy& policy) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 1) {
        return {Status::conflict};
    }
    if (impl_->manifest.snapshot.staged) {
        return {Status::staged_exists};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }
    if (!detail::valid_reference(credential_ref) || !detail::valid_reference(trust_ref)) {
        return {Status::invalid_reference};
    }
    const auto result = validate_credential(material, policy);
    if (const auto* error = std::get_if<CredentialValidationError>(&result)) {
        return {Status::rejected_material, *error};
    }

    Manifest next{};
    next.snapshot.format_version = 1;
    next.snapshot.revision = expected + 1;
    next.snapshot.staged = StagedCredential{next.snapshot.revision, std::string(credential_ref),
        std::string(trust_ref), std::string(policy.local_identity), std::get<ValidatedCredential>(result)};
    std::array<std::string_view, detail::v1_material_count_max> inputs{
        material.leaf_certificate, material.private_key};
    std::copy(material.intermediates.begin(), material.intermediates.end(), inputs.begin() + 2);
    next.material_count = 2 + material.intermediates.size();
    const auto generation = generation_name(next.snapshot.revision);
    std::uint64_t required_bytes = stage_space_reserve;
    for (std::size_t i = 0; i < next.material_count; ++i) {
        const auto digest = detail::hash_blob(inputs[i]);
        if (!digest) {
            return {Status::io_error};
        }
        next.digests[i] = *digest;
        required_bytes += inputs[i].size();
    }
    auto serialized = detail::serialize_manifest(next);
    const auto space = impl_->files->space();
    if (!space.ok()) {
        return {mutation_error(space.error)};
    }
    if (space.available_bytes < required_bytes + serialized.size()) {
        return {Status::capacity};
    }

    auto& files = *impl_->files;
    impl_->fenced = true;
    if (const auto created = files.create_directory(staging_name); !created.ok()) {
        return {mutation_error(created.error)};
    }
    for (std::size_t i = 0; i < next.material_count; ++i) {
        const auto written = files.write_new(child_name(staging_name, detail::material_names[i]), inputs[i]);
        if (!written.ok()) {
            return {mutation_error(written.error)};
        }
    }
    if (const auto synced = files.sync_directory(staging_name); !synced.ok()) {
        return {mutation_error(synced.error)};
    }
    const Directory staged{std::string(staging_name), files.list(staging_name, detail::v1_material_count_max)};
    if (!matches_manifest_v1(files, staged, next)) {
        return {Status::io_error};
    }
    if (const auto renamed = files.publish_directory(staging_name, generation); !renamed.ok()) {
        return {mutation_error(renamed.error)};
    }
    if (const auto synced = files.sync_directory(""); !synced.ok()) {
        return {mutation_error(synced.error)};
    }
    const auto status = impl_->commit(std::move(next), std::move(serialized));
    impl_->fenced = status != Status::ok;
    return {status};
}

CredentialMaterialRead CredentialStore::read_staged(CredentialRevision generation,
    std::string_view credential_ref, std::string_view trust_ref) {
    if (!detail::valid_reference(credential_ref) || !detail::valid_reference(trust_ref)) {
        return {Status::invalid_reference, std::nullopt};
    }
    if (impl_->fenced) {
        return {Status::recovery_required, std::nullopt};
    }
    const auto& snapshot = impl_->manifest.snapshot;
    if (snapshot.format_version == 2) {
        if (!snapshot.staged_v2 || !impl_->manifest.staged_files) {
            return {Status::nothing_staged, std::nullopt};
        }
        const auto& s = *snapshot.staged_v2;
        if (generation == 0 || generation != s.generation ||
            credential_ref != s.credential_ref || trust_ref != s.trust_ref) {
            return {Status::conflict, std::nullopt};
        }
        if (is_revoked(snapshot, s.generation, s.validation.leaf_sha256)) {
            return {Status::revoked_generation, std::nullopt};
        }
        return impl_->read_slot_material(s, *impl_->manifest.staged_files);
    }

    if (!snapshot.staged) {
        return {Status::nothing_staged, std::nullopt};
    }
    const auto& staged = *snapshot.staged;
    if (generation == 0 || generation != staged.generation || generation != snapshot.revision ||
        credential_ref != staged.credential_ref || trust_ref != staged.trust_ref) {
        return {Status::conflict, std::nullopt};
    }

    auto fail_closed = [&] {
        impl_->fenced = true;
        return CredentialMaterialRead{Status::recovery_required, std::nullopt};
    };
    const auto name = generation_name(generation);
    auto entries = impl_->files->list(name, detail::v1_material_count_max);
    if (!known_contents(entries, detail::v1_material_count_max) ||
        entries.entries.size() != impl_->manifest.material_count ||
        impl_->manifest.material_count < 2 ||
        impl_->manifest.material_count > detail::v1_material_count_max) {
        return fail_closed();
    }

    StoredCredentialMaterial material;
    material.credential = staged;
    auto leaf = impl_->files->read(child_name(name, detail::material_names[0]),
                                   CredentialLimits::certificate_bytes);
    const auto leaf_digest = leaf.ok() && !leaf.bytes.empty() ? detail::hash_blob(leaf.bytes) : std::nullopt;
    if (!leaf_digest || *leaf_digest != impl_->manifest.digests[0]) {
        return fail_closed();
    }
    material.leaf_certificate = std::move(leaf.bytes);

    const auto key = impl_->files->read_into(child_name(name, detail::material_names[1]),
        material.private_key.buffer().first(CredentialLimits::private_key_bytes));
    const auto key_digest = key.ok() && key.bytes != 0
        ? detail::hash_blob({material.private_key.buffer().data(), key.bytes}) : std::nullopt;
    if (!key_digest || *key_digest != impl_->manifest.digests[1]) {
        return fail_closed();
    }
    material.private_key_size = key.bytes;

    material.intermediate_count = impl_->manifest.material_count - 2;
    for (std::size_t index = 0; index < material.intermediate_count; ++index) {
        const auto file_index = index + 2;
        auto intermediate = impl_->files->read(
            child_name(name, detail::material_names[file_index]), CredentialLimits::certificate_bytes);
        const auto digest = intermediate.ok() && !intermediate.bytes.empty()
            ? detail::hash_blob(intermediate.bytes) : std::nullopt;
        if (!digest || *digest != impl_->manifest.digests[file_index]) {
            return fail_closed();
        }
        material.intermediates[index] = std::move(intermediate.bytes);
    }
    return {Status::ok, std::move(material)};
}

CredentialStoreResult CredentialStore::discard(CredentialRevision expected) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }

    auto& files = *impl_->files;
    if (impl_->manifest.snapshot.format_version == 1) {
        const auto& staged = impl_->manifest.snapshot.staged;
        if (!staged) {
            return {Status::nothing_staged};
        }
        const auto name = generation_name(staged->generation);
        const Directory directory{name, files.list(name, detail::v1_material_count_max)};
        if (!matches_manifest_v1(files, directory, impl_->manifest)) {
            impl_->fenced = true;
            return {Status::recovery_required};
        }
        Manifest next{};
        next.snapshot.format_version = 1;
        next.snapshot.revision = expected + 1;
        auto serialized = detail::serialize_manifest(next);
        impl_->fenced = true;
        if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
            return {status};
        }
        if (!purge_directory(files, directory) || !files.sync_directory("").ok()) {
            return {Status::cleanup_pending};
        }
        impl_->fenced = false;
        return {Status::ok};
    }

    if (!impl_->manifest.snapshot.staged_v2 || !impl_->manifest.staged_files) {
        return {Status::nothing_staged};
    }
    if (impl_->manifest.snapshot.trial) {
        return {Status::trial_exists};
    }
    const auto name = generation_name(impl_->manifest.snapshot.staged_v2->generation);
    const Directory directory{name, files.list(name, detail::v2_material_count_max)};
    if (!matches_slot_v2(files, directory, *impl_->manifest.staged_files)) {
        impl_->fenced = true;
        return {Status::recovery_required};
    }
    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;
    next.snapshot.staged_v2.reset();
    next.staged_files.reset();
    refresh_binding_digest(next.snapshot);
    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
        return {status};
    }
    if (!purge_directory(files, directory) || !files.sync_directory("").ok()) {
        return {Status::cleanup_pending};
    }
    impl_->fenced = false;
    return {Status::ok};
}

CredentialStoreResult CredentialStore::migrate_to_v2(CredentialRevision expected) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version == 2) {
        return {Status::ok};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }

    Manifest next{};
    next.snapshot.format_version = 2;
    next.snapshot.revision = expected + 1;
    if (const auto& s1 = impl_->manifest.snapshot.staged) {
        // Carry over v1 staged generation into v2 with zero remote trust (must re-stage v2 for trial).
        SlotFiles sf{};
        sf.intermediate_count = impl_->manifest.material_count >= 2 ? impl_->manifest.material_count - 2 : 0;
        for (std::size_t i = 0; i < impl_->manifest.material_count; ++i) {
            sf.digests[i] = impl_->manifest.digests[i];
        }
        CredentialSlotRecord rec{};
        rec.generation = s1->generation;
        rec.credential_ref = s1->credential_ref;
        rec.trust_ref = s1->trust_ref;
        rec.local_identity = s1->local_identity;
        rec.validation = s1->validation;
        rec.intermediate_count = sf.intermediate_count;
        const auto bd = detail::compute_binding_digest(rec, sf);
        if (!bd) {
            return {Status::io_error};
        }
        rec.binding_digest = *bd;
        next.snapshot.staged_v2 = std::move(rec);
        next.staged_files = sf;
    }
    refresh_binding_digest(next.snapshot);
    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    const auto status = impl_->commit(std::move(next), std::move(serialized));
    impl_->fenced = status != Status::ok;
    return {status};
}

CredentialStoreResult CredentialStore::stage_v2(CredentialRevision expected,
    std::string_view credential_ref, std::string_view trust_ref,
    std::string_view issuer_policy_id, CredentialRevision issuer_policy_revision,
    const CredentialMaterialView& material, const RemoteTrustMaterialView& remote_trust,
    const CredentialValidationPolicy& policy) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 2) {
        return {Status::migration_required};
    }
    if (impl_->manifest.snapshot.staged_v2) {
        return {Status::staged_exists};
    }
    if (impl_->manifest.snapshot.trial) {
        return {Status::trial_exists};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }
    if (!detail::valid_reference(credential_ref) || !detail::valid_reference(trust_ref) ||
        !detail::valid_reference(issuer_policy_id) || issuer_policy_revision == 0) {
        return {Status::invalid_reference};
    }

    const auto local_res = validate_credential(material, policy);
    if (const auto* err = std::get_if<CredentialValidationError>(&local_res)) {
        return {Status::rejected_material, *err};
    }
    const auto& validated_local = std::get<ValidatedCredential>(local_res);
    if (is_revoked(impl_->manifest.snapshot, expected + 1, validated_local.leaf_sha256)) {
        return {Status::revoked_generation};
    }

    const auto trust_res = validate_remote_trust(remote_trust, policy.trusted_utc);
    if (const auto* err = std::get_if<CredentialValidationError>(&trust_res)) {
        return {Status::rejected_material, *err};
    }
    const auto& validated_trust = std::get<ValidatedRemoteTrust>(trust_res);

    SlotFiles slot_files{};
    slot_files.intermediate_count = material.intermediates.size();
    slot_files.remote_ca_count = remote_trust.remote_cas.size();
    slot_files.remote_crl_count = remote_trust.remote_crls.size();

    std::array<std::string_view, detail::v2_material_count_max> inputs{};
    inputs[0] = material.leaf_certificate;
    inputs[1] = material.private_key;
    for (std::size_t i = 0; i < material.intermediates.size(); ++i) {
        inputs[2 + i] = material.intermediates[i];
    }
    for (std::size_t i = 0; i < remote_trust.remote_cas.size(); ++i) {
        inputs[6 + i] = remote_trust.remote_cas[i];
    }
    for (std::size_t i = 0; i < remote_trust.remote_crls.size(); ++i) {
        inputs[10 + i] = remote_trust.remote_crls[i];
    }

    std::uint64_t required_bytes = stage_space_reserve;
    std::size_t payload_sum = 0;
    for (std::size_t pos = 0; pos < slot_files.total_files(); ++pos) {
        const auto idx = slot_files.index_for_slot_position(pos);
        const auto digest = detail::hash_blob(inputs[idx]);
        if (!digest) {
            return {Status::io_error};
        }
        slot_files.digests[idx] = *digest;
        required_bytes += inputs[idx].size();
        payload_sum += inputs[idx].size();
    }
    // Enforce the 128 KiB total bundle ceiling up front (8 byte header + 6 bytes/entry).
    const std::size_t wire_overhead = 8U + 6U * slot_files.total_files();
    if (payload_sum + wire_overhead > CredentialLimits::total_bytes) {
        return {Status::rejected_material, CredentialValidationError::input_limit};
    }

    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;

    CredentialSlotRecord record{};
    record.generation = next.snapshot.revision;
    record.credential_ref = std::string(credential_ref);
    record.trust_ref = std::string(trust_ref);
    record.local_identity = std::string(policy.local_identity);
    record.issuer_policy_id = std::string(issuer_policy_id);
    record.issuer_policy_revision = issuer_policy_revision;
    record.validation = validated_local;
    record.trust_valid_until_utc = validated_trust.valid_until_utc;
    record.intermediate_count = slot_files.intermediate_count;
    record.remote_ca_count = slot_files.remote_ca_count;
    record.remote_crl_count = slot_files.remote_crl_count;
    const auto bd = detail::compute_binding_digest(record, slot_files);
    if (!bd) {
        return {Status::io_error};
    }
    record.binding_digest = *bd;
    next.snapshot.staged_v2 = std::move(record);
    next.staged_files = slot_files;
    refresh_binding_digest(next.snapshot);

    auto serialized = detail::serialize_manifest(next);
    if (serialized.size() > detail::manifest_limit) {
        return {Status::capacity};
    }
    const auto space = impl_->files->space();
    if (!space.ok()) {
        return {mutation_error(space.error)};
    }
    if (space.available_bytes < required_bytes + serialized.size()) {
        return {Status::capacity};
    }

    auto& files = *impl_->files;
    const auto gen_dir = generation_name(next.snapshot.revision);
    impl_->fenced = true;
    if (const auto created = files.create_directory(staging_name); !created.ok()) {
        return {mutation_error(created.error)};
    }
    for (std::size_t pos = 0; pos < slot_files.total_files(); ++pos) {
        const auto idx = slot_files.index_for_slot_position(pos);
        const auto written = files.write_new(child_name(staging_name, detail::material_names[idx]), inputs[idx]);
        if (!written.ok()) {
            return {mutation_error(written.error)};
        }
    }
    if (const auto synced = files.sync_directory(staging_name); !synced.ok()) {
        return {mutation_error(synced.error)};
    }
    const Directory staged{std::string(staging_name), files.list(staging_name, detail::v2_material_count_max)};
    if (!matches_slot_v2(files, staged, slot_files)) {
        return {Status::io_error};
    }
    if (const auto renamed = files.publish_directory(staging_name, gen_dir); !renamed.ok()) {
        return {mutation_error(renamed.error)};
    }
    if (const auto synced = files.sync_directory(""); !synced.ok()) {
        return {mutation_error(synced.error)};
    }
    const auto status = impl_->commit(std::move(next), std::move(serialized));
    impl_->fenced = status != Status::ok;
    return {status};
}

CredentialStoreResult CredentialStore::begin_trial(CredentialRevision expected,
    std::string_view operation_id, std::uint64_t config_revision,
    std::string_view current_issuer_policy_id, CredentialRevision current_issuer_policy_revision,
    const CredentialValidationPolicy& current_policy, bool require_crl) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 2) {
        return {Status::migration_required};
    }
    if (!impl_->manifest.snapshot.staged_v2 || !impl_->manifest.staged_files) {
        return {Status::nothing_staged};
    }
    if (impl_->manifest.snapshot.trial) {
        return {Status::trial_exists};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }
    if (!detail::valid_operation_id(operation_id) ||
        !detail::valid_reference(current_issuer_policy_id) || current_issuer_policy_revision == 0) {
        return {Status::invalid_reference};
    }
    const auto& staged = *impl_->manifest.snapshot.staged_v2;
    if (is_revoked(impl_->manifest.snapshot, staged.generation, staged.validation.leaf_sha256)) {
        return {Status::revoked_generation};
    }
    if (staged.issuer_policy_id != current_issuer_policy_id ||
        staged.issuer_policy_revision != current_issuer_policy_revision ||
        staged.local_identity != current_policy.local_identity) {
        return {Status::policy_mismatch};
    }
    if (const auto reval = impl_->revalidate_slot_material(
            staged, *impl_->manifest.staged_files, current_policy, require_crl); !reval.ok()) {
        return reval;
    }

    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;
    next.snapshot.trial = TrialIntent{
        staged.generation,
        std::string(operation_id),
        config_revision,
        staged.binding_digest,
    };
    refresh_binding_digest(next.snapshot);
    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    const auto status = impl_->commit(std::move(next), std::move(serialized));
    impl_->fenced = status != Status::ok;
    return {status};
}

CredentialStoreResult CredentialStore::commit_trial(
    CredentialRevision expected, std::string_view operation_id) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 2) {
        return {Status::migration_required};
    }
    if (!impl_->manifest.snapshot.trial || !impl_->manifest.snapshot.staged_v2 || !impl_->manifest.staged_files) {
        return {Status::no_trial};
    }
    if (impl_->manifest.snapshot.trial->operation_id != operation_id) {
        return {Status::conflict};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }
    const auto& staged = *impl_->manifest.snapshot.staged_v2;
    if (is_revoked(impl_->manifest.snapshot, staged.generation, staged.validation.leaf_sha256)) {
        return {Status::revoked_generation};
    }

    std::optional<std::string> retired_dir;
    if (impl_->manifest.snapshot.previous) {
        retired_dir = generation_name(impl_->manifest.snapshot.previous->generation);
    }

    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;
    // Move previous active to previous (only if not revoked); otherwise retire it too.
    std::optional<std::string> retired_active_dir;
    if (next.snapshot.active && !is_revoked(next.snapshot, next.snapshot.active->generation,
                                            next.snapshot.active->validation.leaf_sha256)) {
        next.snapshot.previous = std::move(next.snapshot.active);
        next.previous_files = std::move(next.active_files);
    } else {
        if (next.snapshot.active) {
            retired_active_dir = generation_name(next.snapshot.active->generation);
        }
        next.snapshot.previous.reset();
        next.previous_files.reset();
    }
    next.snapshot.active = std::move(next.snapshot.staged_v2);
    next.active_files = std::move(next.staged_files);
    next.snapshot.staged_v2.reset();
    next.staged_files.reset();
    next.snapshot.trial.reset();
    refresh_binding_digest(next.snapshot);

    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
        return {status};
    }
    auto& files = *impl_->files;
    bool cleaned = false;
    if (retired_dir) {
        if (!purge_generation_by_name(files, *retired_dir)) {
            return {Status::cleanup_pending};
        }
        cleaned = true;
    }
    if (retired_active_dir) {
        if (!purge_generation_by_name(files, *retired_active_dir)) {
            return {Status::cleanup_pending};
        }
        cleaned = true;
    }
    if (cleaned && !files.sync_directory("").ok()) {
        return {Status::cleanup_pending};
    }
    impl_->fenced = false;
    return {Status::ok};
}

CredentialStoreResult CredentialStore::abort_trial(
    CredentialRevision expected, std::string_view operation_id, bool discard_staged) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 2) {
        return {Status::migration_required};
    }
    if (!impl_->manifest.snapshot.trial) {
        return {Status::no_trial};
    }
    if (!operation_id.empty() && impl_->manifest.snapshot.trial->operation_id != operation_id) {
        return {Status::conflict};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }

    std::optional<std::string> discard_dir;
    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;
    next.snapshot.trial.reset();
    if (discard_staged && next.snapshot.staged_v2) {
        discard_dir = generation_name(next.snapshot.staged_v2->generation);
        next.snapshot.staged_v2.reset();
        next.staged_files.reset();
    }
    refresh_binding_digest(next.snapshot);
    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
        return {status};
    }
    if (discard_dir) {
        if (!purge_generation_by_name(*impl_->files, *discard_dir) || !impl_->files->sync_directory("").ok()) {
            return {Status::cleanup_pending};
        }
    }
    impl_->fenced = false;
    return {Status::ok};
}

CredentialStoreResult CredentialStore::rollback_to_previous(
    CredentialRevision expected, const CredentialValidationPolicy& current_policy, bool require_crl) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 2) {
        return {Status::migration_required};
    }
    if (!impl_->manifest.snapshot.previous || !impl_->manifest.previous_files) {
        return {Status::no_previous};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }
    const auto& prev = *impl_->manifest.snapshot.previous;
    if (is_revoked(impl_->manifest.snapshot, prev.generation, prev.validation.leaf_sha256)) {
        return {Status::revoked_generation};
    }
    if (const auto reval = impl_->revalidate_slot_material(
            prev, *impl_->manifest.previous_files, current_policy, require_crl); !reval.ok()) {
        return reval;
    }

    std::optional<std::string> retired_active;
    if (impl_->manifest.snapshot.active) {
        retired_active = generation_name(impl_->manifest.snapshot.active->generation);
    }

    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;
    next.snapshot.trial.reset();
    next.snapshot.active = std::move(next.snapshot.previous);
    next.active_files = std::move(next.previous_files);
    next.snapshot.previous.reset();
    next.previous_files.reset();
    refresh_binding_digest(next.snapshot);

    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
        return {status};
    }
    if (retired_active) {
        if (!purge_generation_by_name(*impl_->files, *retired_active) || !impl_->files->sync_directory("").ok()) {
            return {Status::cleanup_pending};
        }
    }
    impl_->fenced = false;
    return {Status::ok};
}

CredentialStoreResult CredentialStore::revoke_generation(
    CredentialRevision expected, CredentialRevision target_generation) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (impl_->manifest.snapshot.format_version != 2) {
        return {Status::migration_required};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }
    const auto& snap = impl_->manifest.snapshot;
    if (std::any_of(snap.revocations.begin(), snap.revocations.end(),
                    [&](const auto& r) { return r.generation == target_generation; })) {
        return {Status::ok};
    }

    const CredentialSlotRecord* found = nullptr;
    if (snap.active && snap.active->generation == target_generation) {
        found = &*snap.active;
    } else if (snap.previous && snap.previous->generation == target_generation) {
        found = &*snap.previous;
    } else if (snap.staged_v2 && snap.staged_v2->generation == target_generation) {
        found = &*snap.staged_v2;
    }
    if (!found) {
        return {Status::invalid_reference};
    }
    if (snap.revocations.size() >= max_revocations) {
        return {Status::capacity};
    }

    const auto retired_dir = generation_name(target_generation);
    Manifest next = impl_->manifest;
    next.snapshot.revision = expected + 1;
    next.snapshot.revocations.push_back(RevocationTombstone{
        target_generation,
        found->validation.leaf_sha256,
        next.snapshot.revision,
    });
    if (next.snapshot.active && next.snapshot.active->generation == target_generation) {
        next.snapshot.active.reset();
        next.active_files.reset();
    }
    if (next.snapshot.previous && next.snapshot.previous->generation == target_generation) {
        next.snapshot.previous.reset();
        next.previous_files.reset();
    }
    if (next.snapshot.staged_v2 && next.snapshot.staged_v2->generation == target_generation) {
        next.snapshot.staged_v2.reset();
        next.staged_files.reset();
    }
    if (next.snapshot.trial && next.snapshot.trial->generation == target_generation) {
        next.snapshot.trial.reset();
    }
    refresh_binding_digest(next.snapshot);

    auto serialized = detail::serialize_manifest(next);
    if (serialized.size() > detail::manifest_limit) {
        return {Status::capacity};
    }
    // Commit revocation tombstone durably BEFORE purging directory.
    impl_->fenced = true;
    if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
        return {status};
    }
    if (!purge_generation_by_name(*impl_->files, retired_dir) || !impl_->files->sync_directory("").ok()) {
        return {Status::cleanup_pending};
    }
    impl_->fenced = false;
    return {Status::ok};
}

CredentialMaterialRead CredentialStore::read_material(
    CredentialRevision generation, std::string_view credential_ref, std::string_view trust_ref) {
    if (!detail::valid_reference(credential_ref) || !detail::valid_reference(trust_ref)) {
        return {Status::invalid_reference, std::nullopt};
    }
    if (impl_->fenced) {
        return {Status::recovery_required, std::nullopt};
    }
    const auto& snap = impl_->manifest.snapshot;
    if (snap.format_version == 1) {
        return read_staged(generation, credential_ref, trust_ref);
    }

    const CredentialSlotRecord* slot = nullptr;
    const SlotFiles* files = nullptr;
    if (snap.staged_v2 && snap.staged_v2->generation == generation) {
        slot = &*snap.staged_v2;
        files = impl_->manifest.staged_files ? &*impl_->manifest.staged_files : nullptr;
    } else if (snap.active && snap.active->generation == generation) {
        slot = &*snap.active;
        files = impl_->manifest.active_files ? &*impl_->manifest.active_files : nullptr;
    } else if (snap.previous && snap.previous->generation == generation) {
        slot = &*snap.previous;
        files = impl_->manifest.previous_files ? &*impl_->manifest.previous_files : nullptr;
    }
    if (!slot || !files) {
        return {Status::conflict, std::nullopt};
    }
    if (credential_ref != slot->credential_ref || trust_ref != slot->trust_ref) {
        return {Status::conflict, std::nullopt};
    }
    if (is_revoked(snap, slot->generation, slot->validation.leaf_sha256)) {
        return {Status::revoked_generation, std::nullopt};
    }
    return impl_->read_slot_material(*slot, *files);
}

CredentialStoreResult CredentialStore::purge_all_site_credentials(CredentialRevision expected) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected == 0) {
        return {Status::not_initialized};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }

    const auto to_remove = expected_generation_dirs(impl_->manifest);
    Manifest next{};
    next.snapshot.format_version = impl_->manifest.snapshot.format_version;
    next.snapshot.revision = expected + 1;
    // Preserve revocation tombstones across site purge? No: factory reset wipes site credentials & state cleanly.
    auto serialized = detail::serialize_manifest(next);
    impl_->fenced = true;
    if (const auto status = impl_->commit(std::move(next), std::move(serialized)); status != Status::ok) {
        return {status};
    }
    auto& files = *impl_->files;
    for (const auto& dir : to_remove) {
        if (!purge_generation_by_name(files, dir)) {
            return {Status::cleanup_pending};
        }
    }
    if (!to_remove.empty() && !files.sync_directory("").ok()) {
        return {Status::cleanup_pending};
    }
    impl_->fenced = false;
    return {Status::ok};
}

}  // namespace sbk::edge::vpn
