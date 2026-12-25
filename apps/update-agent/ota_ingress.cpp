#include <sbk_edge/update/ota_ingress.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <stdexcept>

namespace sbk::edge::update::ingress {
namespace {
template<std::size_t N>
bool decode(std::string_view text, std::array<std::uint8_t, N>& out) {
    if (text.size() != N * 2) { return false; }
    constexpr std::string_view digits = "0123456789abcdef";
    for (std::size_t i = 0; i < N; ++i) {
        const auto high = digits.find(text[i * 2]);
        const auto low = digits.find(text[i * 2 + 1]);
        if (high == digits.npos || low == digits.npos) { return false; }
        out[i] = static_cast<std::uint8_t>(high * 16 + low);
    }
    return std::any_of(out.begin(), out.end(), [](auto byte) { return byte != 0; });
}
constexpr auto record_path = "transfer.state";
constexpr auto next_path = "transfer.next";
constexpr std::size_t record_limit = 160;
constexpr auto record_format = std::string_view{"sbk.ota.transfer.v1 "};

std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15]);
    }
    return result;
}
}
std::optional<Identity> job_identity(std::string_view text) {
    Identity job;
    if (!decode(text, job)) { return {}; }
    return job;
}
std::optional<platform::linux::ArtifactIdentity> identity(
        std::string_view job, std::string_view sha256, std::string_view length) {
    platform::linux::ArtifactIdentity value;
    if (!decode(job, value.job) || !decode(sha256, value.sha256) || length.empty() || length.front() == '0') { return {}; }
    const auto end = length.data() + length.size();
    const auto parsed = std::from_chars(length.data(), end, value.bytes);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value.bytes > maximum_bytes) { return {}; }
    return value;
}
std::optional<platform::linux::ArtifactIdentity> identity(std::string_view header) {
    constexpr std::size_t length_offset = 98;
    if (header.size() <= length_offset || header.size() >= maximum_header || header[32] != ' ' || header[97] != ' ') { return {}; }
    return identity(header.substr(0, 32), header.substr(33, 64), header.substr(length_offset));
}
std::optional<socklen_t> socket_address(std::string_view name, sockaddr_un& address) noexcept {
    address = {};
    if (name.empty() || name.size() >= sizeof(address.sun_path) || !std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
    })) { return {}; }
    address.sun_family = AF_UNIX;
    std::copy(name.begin(), name.end(), address.sun_path + 1);
    return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
}
bool peer_is(int fd, uid_t uid) noexcept {
    ucred peer{};
    socklen_t length = sizeof(peer);
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0 && length == sizeof(peer) && peer.uid == uid;
}
const char* error_name(platform::linux::StagingError error) noexcept {
    using Error = platform::linux::StagingError;
    switch (error) {
    case Error::none: return "staged";
    case Error::invalid_input: return "invalid_input";
    case Error::unsafe: return "unsafe";
    case Error::busy: return "busy";
    case Error::limit: return "size_limit";
    case Error::no_space: return "no_space";
    case Error::io: return "storage_io";
    case Error::missing: return "missing";
    case Error::recovery_required: return "recovery_required";
    case Error::hash_mismatch: return "hash_mismatch";
    case Error::window_closed: return "transfer_deadline";
    case Error::commit_indeterminate: return "commit_indeterminate";
    case Error::transfer_interrupted: return "transfer_interrupted";
    }
    return "storage_io";
}

const char* receipt_name(std::uint8_t code) noexcept {
    switch (static_cast<ReceiptPhase>(code)) {
    case ReceiptPhase::installed: return "installed";
    case ReceiptPhase::confirmed: return "confirmed";
    case ReceiptPhase::rolled_back: return "rolled_back";
    }
    return nullptr;
}

std::optional<ReceiptPhase> read_root_result(platform::DurableFiles& files,
        const platform::linux::ArtifactIdentity& expected) {
    constexpr std::string_view format = "sbk.ota.root-receipt.v1 ";
    const auto record = files.read("result.state", 256);
    if (record.error == platform::FileError::missing) { return {}; }
    if (!record.ok()) { throw std::runtime_error("Root result unavailable"); }
    auto text = std::string_view(record.bytes);
    if (!text.starts_with(format) || !text.ends_with('\n')) { throw std::runtime_error("invalid Root result"); }
    text.remove_prefix(format.size());
    text.remove_suffix(1);
    const auto phase_end = text.find(' ');
    const auto proof_start = text.rfind(' ');
    if (phase_end == text.npos || phase_end >= proof_start) { throw std::runtime_error("invalid Root result fields"); }
    const auto artifact = identity(text.substr(phase_end + 1, proof_start - phase_end - 1));
    Digest proof{};
    if (!artifact || !decode(text.substr(proof_start + 1), proof)) { throw std::runtime_error("invalid Root result binding"); }
    for (auto phase : {ReceiptPhase::installed, ReceiptPhase::confirmed, ReceiptPhase::rolled_back}) {
        if (text.substr(0, phase_end) == receipt_name(static_cast<std::uint8_t>(phase))) {
            if (*artifact == expected) { return phase; }
            throw std::runtime_error("stale Root result");
        }
    }
    throw std::runtime_error("invalid Root result phase");
}

std::optional<TransferRecord> read_transfer(platform::DurableFiles& files) {
    using Error = platform::linux::StagingError;
    const auto stored = files.read(record_path, record_limit);
    if (stored.error == platform::FileError::missing) { return {}; }
    if (!stored.ok()) { throw std::runtime_error("transfer record unavailable"); }
    auto text = std::string_view(stored.bytes);
    if (!text.starts_with(record_format) || !text.ends_with('\n')) {
        throw std::runtime_error("invalid transfer record");
    }
    text.remove_prefix(record_format.size());
    text.remove_suffix(1);
    const auto split = text.find(' ');
    const auto artifact = split == text.npos ? std::nullopt : identity(text.substr(split + 1));
    if (!artifact) { throw std::runtime_error("invalid transfer identity"); }
    const auto state = text.substr(0, split);
    if (state == "pending") { return TransferRecord{*artifact, std::nullopt}; }
    for (unsigned value = 0; value <= static_cast<unsigned>(Error::transfer_interrupted); ++value) {
        const auto error = static_cast<Error>(value);
        if (state == error_name(error)) { return TransferRecord{*artifact, error}; }
    }
    throw std::runtime_error("invalid transfer state");
}

bool write_transfer(platform::DurableFiles& files, const TransferRecord& record, const UpdateWindow& window) {
    if (!window.live()) { return false; }
    const auto stale = files.read(next_path, record_limit);
    if (stale.error != platform::FileError::missing && (!stale.ok() || !files.remove_file(next_path).ok())) {
        return false;
    }
    const auto& artifact = record.artifact;
    const auto state = record.outcome ? error_name(*record.outcome) : "pending";
    const auto value = std::string(record_format) + state + " " + hex(artifact.job) + " " + hex(artifact.sha256)
        + " " + std::to_string(artifact.bytes) + "\n";
    return window.live() && files.write_new(next_path, value).ok()
        && window.live() && files.replace_file(next_path, record_path).ok() && files.sync_directory("").ok();
}
}
