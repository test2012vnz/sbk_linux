#include <sbk_edge/ipc/compatibility.hpp>
#include "internal.hpp"

#include <new>

namespace sbk::edge::ipc {
namespace {
bool list_valid(const std::vector<std::string>& ids) {
    if (ids.size() > limits::features) { return false; }
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (!detail::identifier(ids[i], true)) { return false; }
        for (std::size_t j = 0; j < i; ++j) { if (ids[i] == ids[j]) { return false; } }
    }
    return true;
}
bool contains(const std::vector<std::string>& ids, std::string_view id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}
const Feature* find(std::span<const Feature> catalog, std::string_view id) {
    const auto found = std::find_if(catalog.begin(), catalog.end(), [id](const auto& item) { return item.id == id; });
    return found == catalog.end() ? nullptr : &*found;
}
bool catalog_valid(std::span<const Feature> catalog) {
    if (catalog.size() > limits::features) { return false; }
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        if (!detail::identifier(catalog[i].id, true)) { return false; }
        for (std::size_t j = 0; j < i; ++j) { if (catalog[i].id == catalog[j].id) { return false; } }
    }
    return true;
}
}
std::span<const Feature> baseline_features() noexcept {
    return runtime_read_features().first(3);
}
std::span<const Feature> runtime_read_features() noexcept {
    static constexpr std::array catalog{Feature{feature_id::snapshot_full, 0}, Feature{feature_id::service_status_read, 0},
        Feature{feature_id::status_subscribe, 0}, Feature{feature_id::telemetry_evn_read, 1},
        Feature{feature_id::linux_ports_read, 2}, Feature{feature_id::production_ports_read, 3},
        Feature{feature_id::production_uart_read, 4}};
    return catalog;
}
std::optional<CodecError> validate_offer(const HelloRequest& offer) noexcept {
    if (offer.min_minor > offer.max_minor || !list_valid(offer.supported_features) || !list_valid(offer.required_features) || validate_limits(offer.frame_limits)) {
        return CodecError::invalid_message;
    }
    for (const auto& id : offer.required_features) {
        if (!contains(offer.supported_features, id)) { return CodecError::invalid_message; }
    }
    return std::nullopt;
}
std::optional<CodecError> validate_hello_reply(const HelloReply& reply) noexcept {
    if (!list_valid(reply.selected_features) || !detail::build_id(reply.build_id) || reply.feed_major != 1 ||
        reply.feed_minor != 0 || reply.feed_profile != limits::feed_profile || validate_limits(reply.frame_limits)) {
        return CodecError::invalid_message;
    }
    return std::nullopt;
}
std::optional<CodecError> validate_limits(const FrameLimits& frame) noexcept {
    if (frame.request_bytes == 0 ||
        frame.request_bytes > limits::request_bytes || frame.reply_bytes == 0 || frame.reply_bytes > limits::reply_bytes ||
        frame.status_bytes <= sizeof(limits::status_prefix) || frame.status_bytes > limits::reply_bytes) {
        return CodecError::invalid_message;
    }
    return std::nullopt;
}
std::optional<CodecError> validate_selection(const HelloRequest& client, const HelloReply& reply,
                                          std::span<const Feature> local_catalog) noexcept {
    if (validate_offer(client) || validate_hello_reply(reply) || !catalog_valid(local_catalog)) { return CodecError::invalid_message; }
    if (reply.selected_minor < client.min_minor || reply.selected_minor > client.max_minor) { return CodecError::unsupported_version; }
    if (reply.frame_limits.request_bytes > client.frame_limits.request_bytes || reply.frame_limits.reply_bytes > client.frame_limits.reply_bytes ||
        reply.frame_limits.status_bytes > client.frame_limits.status_bytes) { return CodecError::resource_limit; }
    for (const auto& id : reply.selected_features) {
        const auto* feature = find(local_catalog, id);
        if (!contains(client.supported_features, id) || !feature || feature->minimum_minor > reply.selected_minor) {
            return CodecError::unsupported_feature;
        }
    }
    for (const auto& id : client.required_features) {
        if (!contains(reply.selected_features, id)) { return CodecError::unsupported_feature; }
    }
    return std::nullopt;
}
Result<HelloReply> negotiate(const HelloRequest& client, const NegotiationPolicy& server) noexcept {
    try {
        if (validate_offer(client) || validate_offer(server.offer) || !catalog_valid(server.catalog)) {
            return detail::fail<HelloReply>(CodecError::invalid_message);
        }
        const auto low = std::max(client.min_minor, server.offer.min_minor);
        const auto high = std::min(client.max_minor, server.offer.max_minor);
        if (low > high) { return detail::fail<HelloReply>(CodecError::unsupported_version); }
        HelloReply reply;
        reply.selected_minor = high; reply.build_id = server.build_id;
        reply.frame_limits = {std::min(client.frame_limits.request_bytes, server.offer.frame_limits.request_bytes),
            std::min(client.frame_limits.reply_bytes, server.offer.frame_limits.reply_bytes),
            std::min(client.frame_limits.status_bytes, server.offer.frame_limits.status_bytes)};
        for (const auto& id : client.supported_features) {
            const auto* feature = find(server.catalog, id);
            if (contains(server.offer.supported_features, id) && feature && feature->minimum_minor <= high) {
                reply.selected_features.push_back(id);
            }
        }
        std::sort(reply.selected_features.begin(), reply.selected_features.end());
        for (const auto& id : server.offer.required_features) {
            if (!contains(reply.selected_features, id)) { return detail::fail<HelloReply>(CodecError::unsupported_feature); }
        }
        if (const auto error = validate_selection(client, reply, server.catalog)) { return detail::fail<HelloReply>(*error); }
        return {std::move(reply), std::nullopt};
    } catch (const std::bad_alloc&) { return detail::fail<HelloReply>(CodecError::allocation_failed); }
    catch (...) { return detail::fail<HelloReply>(CodecError::invalid_message); }
}
}  // namespace sbk::edge::ipc
