#include "factory_reset_state.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>

namespace sbk::edge::manager::detail {
namespace {
bool name(std::string_view s, bool binding = false) {
    if (s.empty() || s.size() > (binding ? 64U : 48U) || !((s.front() >= 'a' && s.front() <= 'z') || (s.front() >= '0' && s.front() <= '9'))) { return false; }
    return std::all_of(s.begin(), s.end(), [&](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || (!binding && c == '.'); });
}
}
bool valid_reset_catalog(const ResetCatalog& c) {
    if (!c.defaults || c.bindings.empty() || c.bindings.size() > storage::reset_inventory_limit ||
        c.participants.size() < 2 || c.participants.size() > storage::reset_inventory_limit || c.namespaces.empty() || c.namespaces.size() > 32) { return false; }
    std::set<std::string> bindings, peers, spaces; bool config = false, safety = false, site_data = false;
    for (const auto& b : c.bindings) { if (!name(b, true) || !bindings.insert(b).second) { return false; } }
    for (const auto& p : c.participants) {
        if (!name(p.id) || !peers.insert(p.id).second) { return false; }
        if (p.id == "config_store") { if (p.backend) { return false; } config = true; }
        else if (!p.backend) { return false; }
        if (p.id == "runtime_safety") { safety = true; }
    }
    for (const auto& s : c.namespaces) {
        if (!name(s.name) || !name(s.owner) || !spaces.insert(s.name).second ||
            (s.classification != ResetDataClass::factory_preserve && s.classification != ResetDataClass::site_reset)) { return false; }
        if (s.classification == ResetDataClass::site_reset) {
            if (!peers.contains(s.owner)) { return false; }
            site_data = site_data || s.owner == "config_store";
        }
    }
    for (const auto& space : spaces) {
        for (auto dot = space.find('.'); dot != space.npos; dot = space.find('.', dot + 1)) {
            if (spaces.contains(space.substr(0, dot))) { return false; }
        }
    }
    return config && safety && site_data;
}
std::string reset_catalog_digest(const ResetCatalog& c) {
    if (!valid_reset_catalog(c)) { throw std::invalid_argument("invalid reset catalog"); }
    std::vector<std::string> rows;
    for (const auto& b : c.bindings) { rows.push_back("binding:" + b); }
    for (const auto& p : c.participants) { rows.push_back("participant:" + p.id); }
    for (const auto& s : c.namespaces) { rows.push_back("namespace:" + s.name + ':' + s.owner + ':' + std::to_string(static_cast<unsigned>(s.classification))); }
    std::sort(rows.begin(), rows.end()); std::string text = "sbk.reset.catalog.v1";
    for (const auto& row : rows) { text.push_back('\0'); text += row; }
    std::array<unsigned char, 32> bytes{}; unsigned count = 0;
    if (EVP_Digest(text.data(), text.size(), bytes.data(), &count, EVP_sha256(), nullptr) != 1 || count != bytes.size()) { throw std::runtime_error("reset catalog hash failed"); }
    std::string result(64, '0'); constexpr char digits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) { result[2*i] = digits[bytes[i] >> 4]; result[2*i+1] = digits[bytes[i] & 15]; }
    return result;
}
bool valid_reset_receipt(const ResetStepRequest& q, const ResetStepReceipt& r, std::uint64_t previous) noexcept {
    return q.operation == r.operation && q.store_id == r.store_id && q.old_epoch == r.old_epoch && q.new_epoch == r.new_epoch &&
        q.participant == r.participant && q.session == r.session && q.step == r.step && valid_owner_id(r.session) &&
        q.manager_instance == r.manager_instance && q.attempt == r.attempt && valid_owner_id(r.manager_instance) && valid_owner_id(r.attempt) &&
        r.sequence > previous && (r.outcome == ResetStepOutcome::done || r.outcome == ResetStepOutcome::failed);
}
}  // namespace sbk::edge::manager::detail
