#include <sbk_edge/manager/credential_owner.hpp>

#include <sbk_edge/ipc/manager_config/credential_bundle.hpp>

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace sbk::edge::manager {
namespace {

using ipc::manager_config::CredentialBundleMaterial;
using ipc::manager_config::CredentialBundleRequest;
using ipc::manager_config::CredentialBundleSource;
using ipc::manager_config::CredentialEntryType;
using ipc::manager_config::RequestContext;
using vpn::CredentialKeyBuffer;
using vpn::CredentialLimits;
using vpn::CredentialMaterialView;
using vpn::CredentialRevision;
using vpn::CredentialStoreResult;
using vpn::CredentialStoreStatus;
using vpn::CredentialValidationPolicy;
using vpn::RemoteTrustMaterialView;
using vpn::StoredCredentialMaterial;

struct SecretByteVectorDeleter {
    void operator()(std::vector<std::byte>* vec) const noexcept {
        if (vec) {
            if (!vec->empty()) {
                OPENSSL_cleanse(vec->data(), vec->size());
            }
            delete vec;
        }
    }
};

using SecretFramePtr = std::shared_ptr<std::vector<std::byte>>;

std::optional<std::array<unsigned char, 32>> sha256_bytes(std::string_view data) {
    std::array<unsigned char, 32> digest{};
    unsigned int size = 0;
    if (EVP_Digest(data.data(), data.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != digest.size()) {
        return std::nullopt;
    }
    return digest;
}

void append_u16be(std::vector<std::byte>& out, std::uint16_t value) {
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>(value & 0xFFU));
}

void append_u32be(std::vector<std::byte>& out, std::uint32_t value) {
    out.push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>(value & 0xFFU));
}

void append_entry(std::vector<std::byte>& out, CredentialEntryType type, std::span<const char> data) {
    out.push_back(static_cast<std::byte>(static_cast<std::uint8_t>(type)));
    out.push_back(std::byte{0});
    append_u32be(out, static_cast<std::uint32_t>(data.size()));
    const auto old_size = out.size();
    out.resize(old_size + data.size());
    std::memcpy(out.data() + old_size, data.data(), data.size());
}

struct DerItem {
    std::string der;
    std::array<unsigned char, 32> sha256{};
};

// Encodes StoredCredentialMaterial into canonical SBKC binary bundle v1
// with zeroized move-only/shared backing.
SecretFramePtr encode_credential_bundle_v1(const StoredCredentialMaterial& material) {
    CredentialKeyBuffer key_der;
    std::size_t key_der_size = 0;
    const auto key_view = material.private_key_view();
    if (!vpn::normalize_private_key_der(
            std::string_view{key_view.data(), key_view.size()}, key_der.buffer(), key_der_size) ||
        key_der_size == 0) {
        return nullptr;
    }

    const auto leaf_der = vpn::normalize_certificate_der(material.leaf_certificate);
    if (!leaf_der || leaf_der->empty()) {
        return nullptr;
    }

    std::vector<std::string> int_ders;
    int_ders.reserve(material.intermediate_count);
    for (const auto& cert : material.intermediate_certificates()) {
        auto der = vpn::normalize_certificate_der(cert);
        if (!der || der->empty()) {
            return nullptr;
        }
        int_ders.push_back(std::move(*der));
    }

    std::vector<DerItem> ca_ders;
    ca_ders.reserve(material.remote_ca_count);
    for (const auto& ca : material.remote_ca_certificates()) {
        auto der = vpn::normalize_certificate_der(ca);
        if (!der || der->empty()) {
            return nullptr;
        }
        const auto digest = sha256_bytes(*der);
        if (!digest) {
            return nullptr;
        }
        ca_ders.push_back({std::move(*der), *digest});
    }
    if (ca_ders.empty()) {
        return nullptr;
    }
    std::sort(ca_ders.begin(), ca_ders.end(),
              [](const DerItem& a, const DerItem& b) { return a.sha256 < b.sha256; });

    std::vector<DerItem> crl_ders;
    crl_ders.reserve(material.remote_crl_count);
    for (const auto& crl : material.remote_crl_objects()) {
        auto der = vpn::normalize_crl_der(crl);
        if (!der || der->empty()) {
            return nullptr;
        }
        const auto digest = sha256_bytes(*der);
        if (!digest) {
            return nullptr;
        }
        crl_ders.push_back({std::move(*der), *digest});
    }
    std::sort(crl_ders.begin(), crl_ders.end(),
              [](const DerItem& a, const DerItem& b) { return a.sha256 < b.sha256; });

    const std::size_t entry_count = 2 + int_ders.size() + ca_ders.size() + crl_ders.size();
    if (entry_count < ipc::manager_config::credential_bundle_min_entries ||
        entry_count > ipc::manager_config::credential_bundle_max_entries) {
        return nullptr;
    }

    std::size_t total_bytes = ipc::manager_config::credential_bundle_header_bytes +
                              entry_count * ipc::manager_config::credential_bundle_entry_header_bytes +
                              key_der_size + leaf_der->size();
    for (const auto& item : int_ders) {
        total_bytes += item.size();
    }
    for (const auto& item : ca_ders) {
        total_bytes += item.der.size();
    }
    for (const auto& item : crl_ders) {
        total_bytes += item.der.size();
    }
    if (total_bytes > ipc::manager_config::credential_bundle_max_bytes) {
        return nullptr;
    }

    SecretFramePtr frame(new std::vector<std::byte>(), SecretByteVectorDeleter{});
    frame->reserve(total_bytes);
    frame->push_back(static_cast<std::byte>('S'));
    frame->push_back(static_cast<std::byte>('B'));
    frame->push_back(static_cast<std::byte>('K'));
    frame->push_back(static_cast<std::byte>('C'));
    append_u16be(*frame, ipc::manager_config::credential_bundle_version);
    append_u16be(*frame, static_cast<std::uint16_t>(entry_count));

    append_entry(*frame, CredentialEntryType::private_key, key_der.buffer().first(key_der_size));
    append_entry(*frame, CredentialEntryType::local_leaf, {leaf_der->data(), leaf_der->size()});
    for (const auto& item : int_ders) {
        append_entry(*frame, CredentialEntryType::local_intermediate, {item.data(), item.size()});
    }
    for (const auto& item : ca_ders) {
        append_entry(*frame, CredentialEntryType::remote_ca, {item.der.data(), item.der.size()});
    }
    for (const auto& item : crl_ders) {
        append_entry(*frame, CredentialEntryType::remote_crl, {item.der.data(), item.der.size()});
    }

    const auto descriptor = ipc::manager_config::describe_credential_bundle(*frame);
    if (!descriptor) {
        return nullptr;
    }
    const auto parsed = ipc::manager_config::parse_credential_bundle(*frame, *descriptor);
    if (!parsed.successful()) {
        return nullptr;
    }
    return frame;
}

}  // namespace

struct CredentialOwner::Impl {
    explicit Impl(CredentialOwnerOptions opts)
        : store(std::move(opts.store)),
          issuer_policy(std::move(opts.issuer_policy)),
          utc_time(std::move(opts.utc_time)),
          require_crl(opts.require_crl),
          reset_session(opts.reset_session_epoch) {
        if (store) {
            if (const auto* snap = store->inspect(); snap && snap->trial) {
                pending_startup_trial = true;
            }
        }
    }

    mutable std::mutex mutex;
    std::unique_ptr<vpn::CredentialStore> store;
    std::shared_ptr<const IssuerPolicyProvider> issuer_policy;
    std::shared_ptr<const UtcTimeProvider> utc_time;
    bool require_crl{true};
    bool quiesced{};
    bool pending_startup_trial{};
    OwnerId reset_session{};
    std::uint64_t reset_sequence{};
    std::uint64_t delivery_count{};
    CredentialStoreStatus last_status{CredentialStoreStatus::ok};

    std::optional<IssuerPolicySnapshot> fetch_issuer_policy_locked() const {
        if (!issuer_policy) {
            return std::nullopt;
        }
        auto snap = issuer_policy->current_policy();
        if (!snap || snap->policy_id.empty() || snap->revision == 0 || snap->issuer_trust_anchors.empty()) {
            return std::nullopt;
        }
        return snap;
    }

    std::optional<std::chrono::sys_seconds> fetch_utc_locked() const {
        return utc_time ? utc_time->trusted_utc() : std::nullopt;
    }

    bool revalidate_material_locked(
        const StoredCredentialMaterial& material,
        const IssuerPolicySnapshot& issuer_snap,
        std::chrono::sys_seconds now_utc) const {
        std::vector<std::string_view> anchors;
        anchors.reserve(issuer_snap.issuer_trust_anchors.size());
        for (const auto& a : issuer_snap.issuer_trust_anchors) {
            anchors.emplace_back(a);
        }
        std::array<std::string_view, CredentialLimits::ca_count_per_group> ints{};
        for (std::size_t i = 0; i < material.intermediate_count; ++i) {
            ints[i] = material.intermediates[i];
        }
        const CredentialMaterialView local_view{
            material.leaf_certificate,
            std::string_view{material.private_key_view().data(), material.private_key_view().size()},
            std::span<const std::string_view>{ints.data(), material.intermediate_count},
        };
        const CredentialValidationPolicy policy{
            anchors,
            material.credential.local_identity,
            now_utc,
        };
        if (std::holds_alternative<vpn::CredentialValidationError>(vpn::validate_credential(local_view, policy))) {
            return false;
        }
        std::array<std::string_view, CredentialLimits::ca_count_per_group> cas{};
        for (std::size_t i = 0; i < material.remote_ca_count; ++i) {
            cas[i] = material.remote_cas[i];
        }
        std::array<std::string_view, CredentialLimits::ca_count_per_group> crls{};
        for (std::size_t i = 0; i < material.remote_crl_count; ++i) {
            crls[i] = material.remote_crls[i];
        }
        const RemoteTrustMaterialView trust_view{
            std::span<const std::string_view>{cas.data(), material.remote_ca_count},
            std::span<const std::string_view>{crls.data(), material.remote_crl_count},
            require_crl,
        };
        return !std::holds_alternative<vpn::CredentialValidationError>(
            vpn::validate_remote_trust(trust_view, now_utc));
    }

    std::optional<CredentialBundleMaterial> read_bundle_locked(
        const RequestContext&, const CredentialBundleRequest& request) {
        if (quiesced || !store) {
            return std::nullopt;
        }
        const auto* snap = store->inspect();
        if (!snap || snap->format_version != 2) {
            return std::nullopt;
        }

        // Only serve the currently active or active-trial generation.
        const vpn::CredentialSlotRecord* allowed = nullptr;
        if (snap->trial && snap->staged_v2 && snap->trial->generation == request.generation) {
            allowed = &*snap->staged_v2;
        } else if (snap->active && snap->active->generation == request.generation) {
            allowed = &*snap->active;
        }
        if (!allowed || allowed->credential_ref != request.credential_ref ||
            allowed->trust_ref != request.trust_ref) {
            return std::nullopt;
        }

        const auto now_utc = fetch_utc_locked();
        const auto issuer_snap = fetch_issuer_policy_locked();
        if (!now_utc || !issuer_snap) {
            return std::nullopt;
        }
        if (allowed->issuer_policy_id != issuer_snap->policy_id ||
            allowed->issuer_policy_revision != issuer_snap->revision) {
            return std::nullopt;
        }

        auto read = store->read_material(request.generation, request.credential_ref, request.trust_ref);
        if (!read.ok()) {
            last_status = read.status;
            return std::nullopt;
        }
        if (!revalidate_material_locked(*read.material, *issuer_snap, *now_utc)) {
            return std::nullopt;
        }

        auto frame = encode_credential_bundle_v1(*read.material);
        if (!frame) {
            return std::nullopt;
        }
        ++delivery_count;
        CredentialBundleMaterial out{};
        out.generation = request.generation;
        out.credential_ref = request.credential_ref;
        out.trust_ref = request.trust_ref;
        out.bytes = *frame;
        out.pin = std::move(frame);
        return out;
    }

    std::optional<ResetStepReceipt> handle_reset_step_locked(const ResetStepRequest& req) {
        if (req.participant != CredentialOwner::reset_participant_id ||
            req.session != reset_session) {
            return std::nullopt;
        }
        ResetStepReceipt receipt{};
        static_cast<ResetStepRequest&>(receipt) = req;
        receipt.sequence = ++reset_sequence;

        if (!store) {
            receipt.outcome = ResetStepOutcome::failed;
            return receipt;
        }

        switch (req.step) {
            case ResetStep::quiesce:
                quiesced = true;
                receipt.outcome = ResetStepOutcome::done;
                return receipt;
            case ResetStep::purge: {
                if (!quiesced) {
                    receipt.outcome = ResetStepOutcome::failed;
                    return receipt;
                }
                const auto* snap = store->inspect();
                if (!snap) {
                    receipt.outcome = ResetStepOutcome::failed;
                    return receipt;
                }
                if (snap->revision == 0) {
                    receipt.outcome = ResetStepOutcome::done;
                    return receipt;
                }
                const auto res = store->purge_all_site_credentials(snap->revision);
                last_status = res.status;
                if (res.ok()) {
                    pending_startup_trial = false;
                    receipt.outcome = ResetStepOutcome::done;
                } else {
                    receipt.outcome = ResetStepOutcome::failed;
                }
                return receipt;
            }
            case ResetStep::verify: {
                const auto* snap = store->inspect();
                const bool clean = quiesced && snap && !snap->active && !snap->previous &&
                                   !snap->staged && !snap->staged_v2 && !snap->trial;
                receipt.outcome = clean ? ResetStepOutcome::done : ResetStepOutcome::failed;
                return receipt;
            }
        }
        receipt.outcome = ResetStepOutcome::failed;
        return receipt;
    }
    struct BundleSourceAdapter final : public CredentialBundleSource {
        explicit BundleSourceAdapter(std::weak_ptr<Impl> impl) : impl_(std::move(impl)) {}

        std::optional<CredentialBundleMaterial> read(
            const RequestContext& ctx, const CredentialBundleRequest& req) override {
            auto locked = impl_.lock();
            if (!locked) {
                return std::nullopt;
            }
            std::lock_guard<std::mutex> guard(locked->mutex);
            return locked->read_bundle_locked(ctx, req);
        }

        std::weak_ptr<Impl> impl_;
    };

    struct ResetParticipantAdapter final : public ResetParticipant {
        explicit ResetParticipantAdapter(std::weak_ptr<Impl> impl) : impl_(std::move(impl)) {}

        OwnerId session_epoch() const noexcept override {
            auto locked = impl_.lock();
            if (!locked) {
                return {};
            }
            std::lock_guard<std::mutex> guard(locked->mutex);
            return locked->reset_session;
        }

        std::optional<ResetStepReceipt> step(const ResetStepRequest& req) const override {
            auto locked = impl_.lock();
            if (!locked) {
                return std::nullopt;
            }
            std::lock_guard<std::mutex> guard(locked->mutex);
            return locked->handle_reset_step_locked(req);
        }

        void finish_attempt(ResetDisposition disposition) const noexcept override {
            auto locked = impl_.lock();
            if (!locked) {
                return;
            }
            std::lock_guard<std::mutex> guard(locked->mutex);
            if (disposition == ResetDisposition::aborted_before_intent) {
                locked->quiesced = false;
            }
        }

        std::weak_ptr<Impl> impl_;
    };
};

std::shared_ptr<CredentialOwner> CredentialOwner::create(CredentialOwnerOptions options) {
    if (!options.store) {
        return nullptr;
    }
    auto impl = std::make_shared<Impl>(std::move(options));
    return std::shared_ptr<CredentialOwner>(new CredentialOwner(std::move(impl)));
}

CredentialOwner::CredentialOwner(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
CredentialOwner::~CredentialOwner() = default;

CredentialOwnerStatus CredentialOwner::status() const {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    CredentialOwnerStatus out{};
    out.last_status = impl_->last_status;
    out.quiesced = impl_->quiesced;
    out.pending_startup_trial = impl_->pending_startup_trial;
    out.delivery_count = impl_->delivery_count;
    if (impl_->store) {
        if (const auto* snap = impl_->store->inspect()) {
            out.snapshot = *snap;
        }
    }
    return out;
}

vpn::BindingDigest CredentialOwner::current_binding_digest() const {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->store) {
        if (const auto* snap = impl_->store->inspect()) {
            return snap->binding_digest;
        }
    }
    return {};
}

CredentialStoreResult CredentialOwner::migrate_to_v2(CredentialRevision expected) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto res = impl_->store->migrate_to_v2(expected);
    impl_->last_status = res.status;
    return res;
}

CredentialStoreResult CredentialOwner::stage_candidate(
    CredentialRevision expected,
    std::string_view credential_ref,
    std::string_view trust_ref,
    std::string_view local_identity,
    const CredentialMaterialView& material,
    const RemoteTrustMaterialView& remote_trust) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto now_utc = impl_->fetch_utc_locked();
    if (!now_utc) {
        return {CredentialStoreStatus::rejected_material, vpn::CredentialValidationError::untrusted_time};
    }
    const auto issuer_snap = impl_->fetch_issuer_policy_locked();
    if (!issuer_snap) {
        return {CredentialStoreStatus::policy_mismatch};
    }
    std::vector<std::string_view> anchors;
    anchors.reserve(issuer_snap->issuer_trust_anchors.size());
    for (const auto& a : issuer_snap->issuer_trust_anchors) {
        anchors.emplace_back(a);
    }
    const CredentialValidationPolicy policy{anchors, local_identity, *now_utc};
    RemoteTrustMaterialView enforced_trust = remote_trust;
    enforced_trust.require_crl = impl_->require_crl;
    const auto res = impl_->store->stage_v2(
        expected, credential_ref, trust_ref, issuer_snap->policy_id, issuer_snap->revision,
        material, enforced_trust, policy);
    impl_->last_status = res.status;
    return res;
}

CredentialStoreResult CredentialOwner::begin_trial(
    CredentialRevision expected,
    std::string_view operation_id,
    std::uint64_t config_revision) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto* snap = impl_->store->inspect();
    if (!snap || !snap->staged_v2) {
        return {CredentialStoreStatus::nothing_staged};
    }
    const auto now_utc = impl_->fetch_utc_locked();
    if (!now_utc) {
        return {CredentialStoreStatus::rejected_material, vpn::CredentialValidationError::untrusted_time};
    }
    const auto issuer_snap = impl_->fetch_issuer_policy_locked();
    if (!issuer_snap) {
        return {CredentialStoreStatus::policy_mismatch};
    }
    std::vector<std::string_view> anchors;
    anchors.reserve(issuer_snap->issuer_trust_anchors.size());
    for (const auto& a : issuer_snap->issuer_trust_anchors) {
        anchors.emplace_back(a);
    }
    const CredentialValidationPolicy policy{anchors, snap->staged_v2->local_identity, *now_utc};
    const auto res = impl_->store->begin_trial(
        expected, operation_id, config_revision, issuer_snap->policy_id, issuer_snap->revision,
        policy, impl_->require_crl);
    impl_->last_status = res.status;
    if (res.ok()) {
        impl_->pending_startup_trial = false;
    }
    return res;
}

CredentialStoreResult CredentialOwner::commit_trial(
    CredentialRevision expected, std::string_view operation_id) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto res = impl_->store->commit_trial(expected, operation_id);
    impl_->last_status = res.status;
    if (res.ok()) {
        impl_->pending_startup_trial = false;
    }
    return res;
}

CredentialStoreResult CredentialOwner::abort_trial(
    CredentialRevision expected, std::string_view operation_id, bool discard_staged) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto res = impl_->store->abort_trial(expected, operation_id, discard_staged);
    impl_->last_status = res.status;
    if (res.ok()) {
        impl_->pending_startup_trial = false;
    }
    return res;
}

CredentialStoreResult CredentialOwner::rollback_to_previous(CredentialRevision expected) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto* snap = impl_->store->inspect();
    if (!snap || !snap->previous) {
        return {CredentialStoreStatus::no_previous};
    }
    const auto now_utc = impl_->fetch_utc_locked();
    if (!now_utc) {
        return {CredentialStoreStatus::rejected_material, vpn::CredentialValidationError::untrusted_time};
    }
    const auto issuer_snap = impl_->fetch_issuer_policy_locked();
    if (!issuer_snap) {
        return {CredentialStoreStatus::policy_mismatch};
    }
    if (snap->previous->issuer_policy_id != issuer_snap->policy_id ||
        snap->previous->issuer_policy_revision != issuer_snap->revision) {
        return {CredentialStoreStatus::policy_mismatch};
    }
    std::vector<std::string_view> anchors;
    anchors.reserve(issuer_snap->issuer_trust_anchors.size());
    for (const auto& a : issuer_snap->issuer_trust_anchors) {
        anchors.emplace_back(a);
    }
    const CredentialValidationPolicy policy{anchors, snap->previous->local_identity, *now_utc};
    const auto res = impl_->store->rollback_to_previous(expected, policy, impl_->require_crl);
    impl_->last_status = res.status;
    if (res.ok()) {
        impl_->pending_startup_trial = false;
    }
    return res;
}

CredentialStoreResult CredentialOwner::revoke_generation(
    CredentialRevision expected, CredentialRevision target_generation) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->quiesced) {
        return {CredentialStoreStatus::recovery_required};
    }
    const auto res = impl_->store->revoke_generation(expected, target_generation);
    impl_->last_status = res.status;
    return res;
}

bool CredentialOwner::check_ota_reader_admission(
    unsigned candidate_reader_format, unsigned rollback_reader_format) const noexcept {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (!impl_->store) {
        return false;
    }
    return impl_->store->supports_reader_format(candidate_reader_format) &&
           impl_->store->supports_reader_format(rollback_reader_format);
}

std::shared_ptr<CredentialBundleSource> CredentialOwner::bundle_source() {
    return std::make_shared<Impl::BundleSourceAdapter>(impl_);
}

std::shared_ptr<const ResetParticipant> CredentialOwner::reset_participant() {
    return std::make_shared<Impl::ResetParticipantAdapter>(impl_);
}

void CredentialOwner::reopen_after_reset_admission(OwnerId new_session_epoch) noexcept {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->quiesced = false;
    impl_->reset_session = new_session_epoch;
    impl_->reset_sequence = 0;
}

}  // namespace sbk::edge::manager
