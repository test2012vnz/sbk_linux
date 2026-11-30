#include "credential_manifest.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>

namespace sbk::edge::vpn {
namespace {

using detail::Manifest;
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
constexpr std::size_t max_directories = 4;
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

bool known_contents(const FileEntries& listing) {
    if (!listing.ok()) {
        return false;
    }
    for (const auto& entry : listing.entries) {
        const auto& names = detail::material_names;
        const auto found = std::find(names.begin(), names.end(), entry.name);
        if (entry.directory || found == names.end() ||
            entry.bytes > material_limit(static_cast<std::size_t>(found - names.begin()))) {
            return false;
        }
    }
    return true;
}

bool matches_manifest(DurableFiles& files, const Directory& directory, const Manifest& manifest) {
    if (!known_contents(directory.entries) || directory.entries.entries.size() != manifest.material_count) {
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

bool purge_directory(DurableFiles& files, const Directory& directory) {
    for (const auto& entry : directory.entries.entries) {
        if (!files.remove_file(child_name(directory.name, entry.name)).ok()) {
            return false;
        }
    }
    return files.remove_directory(directory.name).ok();
}

Status mutation_error(FileError error) {
    return error == FileError::no_space || error == FileError::limit ? Status::capacity : Status::io_error;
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
                auto children = files->list(entry.name, detail::material_names.size());
                if (!known_contents(children)) {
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
        const auto revision = loaded->snapshot.revision;
        const auto& staged = loaded->snapshot.staged;
        bool found_staged = false;
        for (const auto& directory : directories) {
            if (staged && directory.generation == staged->generation) {
                if (!matches_manifest(*files, directory, *loaded)) {
                    return Status::recovery_required;
                }
                found_staged = true;
                continue;
            }
            // A failed stage can leave the next generation. A committed discard
            // can leave the immediately preceding generation. No other is ours.
            if (staged || (directory.generation != 0 &&
                directory.generation != revision + 1 && directory.generation != revision - 1)) {
                return Status::recovery_required;
            }
        }
        if (staged && !found_staged) {
            return Status::recovery_required;
        }

        // A successful rename can be visible even after its fsync failed.
        // Stabilize the inspected manifest before deleting any former target.
        if (!files->sync_directory("").ok()) {
            return Status::recovery_required;
        }
        bool cleanup_changed = has_temp;
        if (has_temp && !files->remove_file(manifest_temp).ok()) {
            return Status::cleanup_pending;
        }
        for (const auto& directory : directories) {
            if (staged && directory.generation == staged->generation) {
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
        const auto& staged = manifest.snapshot.staged;
        const auto staged_dir = staged ? generation_name(staged->generation) : std::string{};
        const auto current = files->list("", max_root_entries);
        const std::size_t expected_entries = std::size_t{1} + (expected != 0 ? 2U : 0U) +
                                             (staged ? 1U : 0U);
        if (!current.ok() || current.entries.size() != expected_entries ||
            !std::all_of(current.entries.begin(), current.entries.end(), [&](const auto& entry) {
                if (entry.directory) {
                    return staged && entry.name == staged_dir;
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

CredentialStoreResult CredentialStore::initialize(CredentialRevision expected) {
    if (const auto status = impl_->check_mutation(expected); status != Status::ok) {
        return {status};
    }
    if (expected != 0) {
        return {Status::conflict};
    }
    Manifest next{};
    next.snapshot.revision = 1;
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
    next.snapshot.revision = expected + 1;
    next.snapshot.staged = StagedCredential{next.snapshot.revision, std::string(credential_ref),
        std::string(trust_ref), std::string(policy.local_identity), std::get<ValidatedCredential>(result)};
    std::array<std::string_view, detail::material_names.size()> inputs{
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
    const Directory staged{std::string(staging_name), files.list(staging_name, detail::material_names.size())};
    if (!matches_manifest(files, staged, next)) {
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
    auto entries = impl_->files->list(name, detail::material_names.size());
    if (!known_contents(entries) || entries.entries.size() != impl_->manifest.material_count ||
        impl_->manifest.material_count < 2 ||
        impl_->manifest.material_count > detail::material_names.size()) {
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
    const auto& staged = impl_->manifest.snapshot.staged;
    if (!staged) {
        return {Status::nothing_staged};
    }
    if (expected == max_revision) {
        return {Status::capacity};
    }

    auto& files = *impl_->files;
    const auto name = generation_name(staged->generation);
    const Directory directory{name, files.list(name, detail::material_names.size())};
    if (!matches_manifest(files, directory, impl_->manifest)) {
        impl_->fenced = true;
        return {Status::recovery_required};
    }
    Manifest next{};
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

}  // namespace sbk::edge::vpn
