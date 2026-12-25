#include <sbk_edge/mqtt/mqtt_publisher.hpp>

#include <mosquitto.h>
#include <openssl/ssl.h>

#include <atomic>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::mqtt {
namespace {

void require(int code) {
    if (code != MOSQ_ERR_SUCCESS) { throw std::runtime_error("mqtt_session_configuration"); }
}

bool text_valid(const std::string& text, std::size_t maximum) {
    return !text.empty() && text.size() <= maximum && text.find('\0') == text.npos;
}

bool trusted_file(const std::filesystem::path& path, bool secret) {
    struct stat info{};
    if (!path.is_absolute() || path.native().find('\0') != path.native().npos ||
        ::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_size <= 0 || info.st_size > 128 * 1024 || (info.st_uid != 0 && info.st_uid != ::geteuid()) ||
        (info.st_mode & 0022) != 0) {
        return false;
    }
    return !secret || (info.st_mode & 0077) == 0;
}

struct MosquittoLibrary {
    MosquittoLibrary() { require(mosquitto_lib_init()); }
    ~MosquittoLibrary() { (void)mosquitto_lib_cleanup(); }
};

}  // namespace

class Publisher::Impl {
public:
    explicit Impl(const ClientConfig& config) {
        static const MosquittoLibrary library;
        (void)library;
        if (!text_valid(config.host, 253) || !text_valid(config.client_id, 64) || config.port == 0 ||
            !trusted_file(config.ca, false) || !trusted_file(config.certificate, false) || !trusted_file(config.key, true)) {
            throw std::invalid_argument("mqtt_client_identity");
        }
        client.reset(mosquitto_new(config.client_id.c_str(), true, this));
        if (!client) { throw std::runtime_error("mqtt_session_open"); }
        require(mosquitto_int_option(client.get(), MOSQ_OPT_PROTOCOL_VERSION, MQTT_PROTOCOL_V311));
        require(mosquitto_tls_set(client.get(), config.ca.c_str(), nullptr, config.certificate.c_str(), config.key.c_str(), nullptr));
        require(mosquitto_tls_opts_set(client.get(), SSL_VERIFY_PEER, "tlsv1.2", nullptr));
        require(mosquitto_tls_insecure_set(client.get(), false));
        require(mosquitto_max_inflight_messages_set(client.get(), 1));
        require(mosquitto_reconnect_delay_set(client.get(), 1, 16, true));
        mosquitto_connect_callback_set(client.get(), on_connect);
        mosquitto_disconnect_callback_set(client.get(), on_disconnect);
        mosquitto_publish_callback_set(client.get(), on_publish);
        require(mosquitto_connect_async(client.get(), config.host.c_str(), config.port, 15));
        require(mosquitto_loop_start(client.get()));
    }

    ~Impl() {
        (void)mosquitto_disconnect(client.get());
        (void)mosquitto_loop_stop(client.get(), true);
    }

    static void on_connect(mosquitto*, void* self, int result) noexcept {
        static_cast<Impl*>(self)->online.store(result == 0);
    }
    static void on_disconnect(mosquitto*, void* self, int) noexcept { static_cast<Impl*>(self)->online.store(false); }
    static void on_publish(mosquitto*, void* self, int mid) noexcept { static_cast<Impl*>(self)->ack.store(mid); }

    std::atomic_bool online{};
    std::atomic<int> ack{};
    std::unique_ptr<mosquitto, decltype(&mosquitto_destroy)> client{nullptr, mosquitto_destroy};
};

Publisher::Publisher(const ClientConfig& config) : impl_(std::make_unique<Impl>(config)) {}
Publisher::~Publisher() = default;
bool Publisher::connected() const noexcept { return impl_->online.load(); }
int Publisher::take_puback() noexcept { return impl_->ack.exchange(0); }
std::optional<int> Publisher::publish(const std::string& topic, std::span<const std::uint8_t> bytes) noexcept {
    if (!connected() || !text_valid(topic, 256) || bytes.empty() || bytes.size() > 64 * 1024 ||
        mosquitto_pub_topic_check(topic.c_str()) != MOSQ_ERR_SUCCESS) {
        return {};
    }
    int mid{};
    const auto result = mosquitto_publish(impl_->client.get(), &mid, topic.c_str(), static_cast<int>(bytes.size()), bytes.data(), 1, false);
    return result == MOSQ_ERR_SUCCESS ? std::optional{mid} : std::nullopt;
}

}  // namespace sbk::edge::mqtt
