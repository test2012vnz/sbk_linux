#include "credential_secret_frame.hpp"
#include <openssl/crypto.h>
#include <cstring>
#include <new>
namespace sbk::edge::ipc::manager_config::support {
namespace {
struct SecretBacking {
    sbk::edge::ipc::ByteBudget& budget;
    std::size_t size;
    char* data{};
    ~SecretBacking() {
        if (data) { OPENSSL_cleanse(data, size); delete[] data; }
        budget.release(size);
    }
};
void release_secret(void*, void* hint) noexcept { delete static_cast<SecretBacking*>(hint); }
}
std::optional<zmq::message_t> make_credential_secret_message(
    sbk::edge::ipc::ByteBudget& budget, std::span<const std::byte> payload) noexcept {
    if (payload.empty() || payload.size() > credential_secret_frame_max_bytes ||
        !budget.reserve(payload.size())) { return std::nullopt; }
    auto* backing = new (std::nothrow) SecretBacking{budget, payload.size()};
    if (!backing) { budget.release(payload.size()); return std::nullopt; }
    backing->data = new (std::nothrow) char[payload.size()];
    if (!backing->data) { delete backing; return std::nullopt; }
    std::memcpy(backing->data, payload.data(), payload.size());
    try {
        std::optional<zmq::message_t> message;
        message.emplace(backing->data, backing->size, release_secret, backing);
        return message;
    } catch (...) {
        // The pinned libzmq init_data path returns before installing the callback
        // if it cannot allocate its reference metadata.
        delete backing;
        return std::nullopt;
    }
}
}
