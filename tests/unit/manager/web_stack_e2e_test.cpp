// Chặng 4A: nghiệm thu WebStack end-to-end, không cần Drogon. Mọi dịch vụ đều thật:
// SessionAuthority, WebApiRouter, SpaAssetServer (cây dist trong thư mục tạm), CommissioningEngine +
// BusOwnerScanAdapter trên PTY thật (khung Modbus RTU CRC-16), OtaJobService trên LinuxDurableFiles và
// SeqpacketMaintenanceClient trên socketpair(SOCK_SEQPACKET) với Runtime giả ở đầu bên kia.
#include <sbk_edge/commissioning/bounded_scanner.hpp>
#include <sbk_edge/commissioning/bus_owner_scan_adapter.hpp>
#include <sbk_edge/commissioning/commissioning_engine.hpp>
#include <sbk_edge/manager/web/web_stack.hpp>
#include <sbk_edge/update/runtime_maintenance_client.hpp>

#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include <poll.h>
#include <pty.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace sbk::edge::manager::web::test {
namespace {

using Json = nlohmann::json;
using Clock = SessionAuthority::Clock;
using namespace std::chrono_literals;
namespace comm = sbk::edge::commissioning;
namespace upd = sbk::edge::update;
namespace fs = std::filesystem;

constexpr const char* kBootHex = "a1b2c3d4e5f60718293a4b5c6d7e8f90";

// ----------------------------------------------------------------------------- tài khoản (băm PBKDF2 một lần)

std::string hex(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (std::size_t i = 0; i < size; ++i) { text.push_back(digits[data[i] >> 4U]); text.push_back(digits[data[i] & 15U]); }
    return text;
}
std::string random_secret() {
    std::array<unsigned char, 18> random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) { throw std::runtime_error("fixture_random"); }
    return "Pw-" + hex(random.data(), random.size());
}

struct Fixture {
    std::map<std::string, std::string> password;
    std::string json;
    Fixture() {
        Json doc{{"schema_version", 1}, {"users", Json::array()}};
        for (const auto& [user, role] : std::vector<std::pair<std::string, std::string>>{{"admin", "admin"}, {"viewer", "viewer"}}) {
            password[user] = random_secret();
            std::array<unsigned char, 16> salt{};
            std::array<unsigned char, 32> hash{};
            if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1 ||
                PKCS5_PBKDF2_HMAC(password[user].data(), static_cast<int>(password[user].size()), salt.data(),
                    static_cast<int>(salt.size()), 600000, EVP_sha256(), static_cast<int>(hash.size()), hash.data()) != 1) {
                throw std::runtime_error("fixture_hash");
            }
            doc["users"].push_back({{"id", user}, {"role", role}, {"disabled", false}, {"salt_hex", hex(salt.data(), salt.size())},
                {"password_hash_hex", hex(hash.data(), hash.size())}});
        }
        json = doc.dump();
    }
};
const Fixture& fixture() {
    static const Fixture value;
    return value;
}

// ----------------------------------------------------------------------------- Runtime giả cho maintenance

class FakeRuntime {
public:
    using Handler = std::function<std::string(const Json&, int)>;
    FakeRuntime(int fd, Handler handler) : fd_(fd), handler_(std::move(handler)), thread_([this] { run(); }) {}
    ~FakeRuntime() {
        stop_ = true;
        thread_.join();
        (void)::close(fd_);
    }
    FakeRuntime(const FakeRuntime&) = delete;
    FakeRuntime& operator=(const FakeRuntime&) = delete;
    [[nodiscard]] int requests() const { return count_.load(); }

private:
    void run() {
        while (!stop_.load()) {
            pollfd pfd{fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 10) <= 0) { continue; }
            std::array<char, 1024> bytes{};
            const auto n = ::recv(fd_, bytes.data(), bytes.size(), MSG_DONTWAIT);
            if (n <= 0) { return; }
            auto request = Json::parse(bytes.data(), bytes.data() + n, nullptr, false);
            if (!request.is_object()) { return; }
            const auto reply = handler_(request, ++count_);
            (void)::send(fd_, reply.data(), reply.size(), MSG_NOSIGNAL);
        }
    }
    int fd_;
    Handler handler_;
    std::atomic<bool> stop_{false};
    std::atomic<int> count_{0};
    std::thread thread_;
};
std::string with_state(Json request, const char* state) {
    request["state"] = state;
    return request.dump();
}

// ----------------------------------------------------------------------------- bus RS485 giả trên PTY thật

std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i) {
        crc = static_cast<std::uint16_t>(crc ^ data[i]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1U) != 0 ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001U) : static_cast<std::uint16_t>(crc >> 1);
        }
    }
    return crc;
}
void append_crc(std::vector<std::uint8_t>& frame) {
    const auto crc = crc16(frame.data(), frame.size());
    frame.push_back(static_cast<std::uint8_t>(crc & 0xFFU));
    frame.push_back(static_cast<std::uint8_t>(crc >> 8));
}
bool write_all(int fd, const std::vector<std::uint8_t>& data) {
    std::size_t done = 0;
    while (done < data.size()) {
        const auto n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) { continue; }
        if (n <= 0) { return false; }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

using SlaveRegs = std::map<std::pair<std::uint8_t, std::uint16_t>, std::uint16_t>;  // (fc, addr) -> value

// Một cặp PTY: bus owner dùng đầu slave như cổng nối tiếp, thread responder đóng vai các thiết bị trên đầu master.
class PtyRtuBus final : public comm::RegisterBusOwner {
public:
    PtyRtuBus(std::string bus_id, std::map<std::uint8_t, SlaveRegs> slaves) : bus_id_(std::move(bus_id)), slaves_(std::move(slaves)) {
        if (::openpty(&master_, &slave_, nullptr, nullptr, nullptr) != 0) { throw std::runtime_error("openpty_failed"); }
        termios tio{};
        ::tcgetattr(slave_, &tio);
        ::cfmakeraw(&tio);
        ::tcsetattr(slave_, TCSANOW, &tio);
        responder_ = std::thread([this] { run(); });
    }
    ~PtyRtuBus() override {
        quit_ = true;
        responder_.join();
        ::close(master_);
        ::close(slave_);
    }
    PtyRtuBus(const PtyRtuBus&) = delete;
    PtyRtuBus& operator=(const PtyRtuBus&) = delete;

    [[nodiscard]] std::uint64_t bytes_received_by_devices() const { return bytes_rx_.load(); }
    [[nodiscard]] bool owns_bus(std::string_view id) const noexcept override { return id == bus_id_; }
    [[nodiscard]] bool bus_quarantined(std::string_view) const noexcept override { return false; }

    comm::BusReadOutcome read_registers(std::string_view id, comm::RegisterBank bank, std::uint8_t unit, std::uint16_t start,
                                        std::span<std::uint16_t> out, std::uint32_t timeout_ms, std::stop_token stop) override {
        using Err = comm::BusReadError;
        if (id != bus_id_) { return {Err::unknown_bus, 0, 0}; }
        std::lock_guard lock(bus_mutex_);  // một giao dịch tại một thời điểm trên cùng bus
        const auto t0 = std::chrono::steady_clock::now();
        const auto rtt = [&] {
            return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        };
        const std::uint8_t fc = bank == comm::RegisterBank::holding ? 3 : 4;
        std::vector<std::uint8_t> req{unit, fc, static_cast<std::uint8_t>(start >> 8), static_cast<std::uint8_t>(start & 0xFFU),
            static_cast<std::uint8_t>(out.size() >> 8), static_cast<std::uint8_t>(out.size() & 0xFFU)};
        append_crc(req);
        ::tcflush(slave_, TCIOFLUSH);
        if (!write_all(slave_, req)) { return {Err::io_error, rtt(), 0}; }
        const auto deadline = t0 + std::chrono::milliseconds(timeout_ms);
        std::vector<std::uint8_t> rx;
        const auto needed = [&]() -> std::size_t {
            if (rx.size() < 3) { return 5; }
            return (rx[1] & 0x80U) != 0 ? 5 : static_cast<std::size_t>(5U + rx[2]);
        };
        while (rx.size() < needed()) {
            if (stop.stop_requested()) { return {Err::cancelled, rtt(), 0}; }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) { return {Err::timeout, rtt(), 0}; }
            pollfd p{slave_, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(std::min<long long>(left, 5))) <= 0) { continue; }
            std::uint8_t tmp[64];
            const auto n = ::read(slave_, tmp, sizeof(tmp));
            if (n <= 0) { return {Err::io_error, rtt(), 0}; }
            rx.insert(rx.end(), tmp, tmp + n);
        }
        const auto len = rx.size();
        const auto crc = static_cast<std::uint16_t>(rx[len - 2] | (rx[len - 1] << 8));
        if (crc != crc16(rx.data(), len - 2)) { return {Err::crc_error, rtt(), 0}; }
        if (rx[0] != unit || (rx[1] & 0x7FU) != fc) { return {Err::io_error, rtt(), 0}; }
        if ((rx[1] & 0x80U) != 0) { return {Err::exception_response, rtt(), rx[2]}; }
        if (rx[2] != out.size() * 2U) { return {Err::io_error, rtt(), 0}; }
        for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<std::uint16_t>((rx[3 + 2 * i] << 8) | rx[4 + 2 * i]); }
        return {Err::none, rtt(), 0};
    }

private:
    void run() {
        std::vector<std::uint8_t> buf;
        while (!quit_) {
            pollfd p{master_, POLLIN, 0};
            if (::poll(&p, 1, 5) <= 0 || (p.revents & POLLIN) == 0) { continue; }
            std::uint8_t tmp[64];
            const auto n = ::read(master_, tmp, sizeof(tmp));
            if (n <= 0) { continue; }
            bytes_rx_ += static_cast<std::uint64_t>(n);
            buf.insert(buf.end(), tmp, tmp + n);
            while (buf.size() >= 8) {
                const auto crc = static_cast<std::uint16_t>(buf[6] | (buf[7] << 8));
                if (crc != crc16(buf.data(), 6)) { buf.erase(buf.begin()); continue; }
                handle({buf.begin(), buf.begin() + 8});
                buf.erase(buf.begin(), buf.begin() + 8);
            }
        }
    }
    void handle(const std::vector<std::uint8_t>& req) {
        const auto it = slaves_.find(req[0]);
        if (it == slaves_.end()) { return; }  // thiết bị không tồn tại: im lặng như bus thật
        const auto fc = req[1];
        const auto addr = static_cast<std::uint16_t>((req[2] << 8) | req[3]);
        const auto count = static_cast<std::uint16_t>((req[4] << 8) | req[5]);
        std::vector<std::uint8_t> rsp{req[0], fc, static_cast<std::uint8_t>(count * 2U)};
        for (std::uint16_t i = 0; i < count; ++i) {
            const auto r = it->second.find({fc, static_cast<std::uint16_t>(addr + i)});
            const std::uint16_t v = r == it->second.end() ? 0 : r->second;
            rsp.push_back(static_cast<std::uint8_t>(v >> 8));
            rsp.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        }
        append_crc(rsp);
        (void)write_all(master_, rsp);
    }

    std::string bus_id_;
    std::map<std::uint8_t, SlaveRegs> slaves_;  // bất biến sau khi responder chạy
    int master_{-1};
    int slave_{-1};
    std::mutex bus_mutex_;
    std::thread responder_;
    std::atomic<bool> quit_{false};
    std::atomic<std::uint64_t> bytes_rx_{0};
};

// ----------------------------------------------------------------------------- tiện ích

std::size_t open_fd_count() {
    std::size_t n = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator("/proc/self/fd")) { ++n; }
    return n;
}
std::int64_t steady_ms(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
}
upd::OtaSlotState slots() { return {"slot_a", "slot_b", "slot_a", "1.0.0", "1.0.0"}; }
Json offer_body(const std::string& id) {
    return {{"job_id", id}, {"idempotency_key", "key-" + id}, {"release_id", "rel-" + id}, {"target_version", "1.1.0"},
        {"artifact_sha256", std::string(64, 'a')}, {"artifact_bytes", 1000}};
}
Json binding_json(const std::string& id, const std::string& role, unsigned unit, const std::string& profile) {
    return {{"device_id", id}, {"role", role}, {"profile_id", profile}, {"profile_version", "1"}, {"transport", "rs485"},
        {"bus_id", "rs485_1"}, {"unit_id", unit}, {"rated_kw", 100.0}};
}
Json body_of(const WebHttpResponse& r) {
    auto j = Json::parse(r.body, nullptr, false);
    EXPECT_FALSE(j.is_discarded()) << r.body;
    return j;
}
std::string error_of(const WebHttpResponse& r) {
    const auto j = Json::parse(r.body, nullptr, false);
    return j.is_object() && j.contains("error") && j["error"].is_string() ? j["error"].get<std::string>() : std::string();
}

void write_text(const fs::path& path, const std::string& body) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

// TLS helpers (giống test router).
struct KeyFree { void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); } };
struct CertFree { void operator()(X509* p) const noexcept { X509_free(p); } };
using KeyPtr = std::unique_ptr<EVP_PKEY, KeyFree>;
using CertPtr = std::unique_ptr<X509, CertFree>;
KeyPtr make_ec_key() { return KeyPtr(EVP_EC_gen("P-256")); }
CertPtr make_cert(EVP_PKEY* key, std::time_t nb, std::time_t na) {
    CertPtr cert(X509_new());
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 4344);
    ASN1_TIME* a = ASN1_TIME_set(nullptr, nb);
    ASN1_TIME* b = ASN1_TIME_set(nullptr, na);
    X509_set1_notBefore(cert.get(), a);
    X509_set1_notAfter(cert.get(), b);
    ASN1_TIME_free(a);
    ASN1_TIME_free(b);
    X509_NAME* name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("web-stack-test"), -1, -1, 0);
    X509_set_issuer_name(cert.get(), name);
    X509_set_pubkey(cert.get(), key);
    EXPECT_GT(X509_sign(cert.get(), key, EVP_sha256()), 0);
    return cert;
}
std::string slurp(BIO* bio) {
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio, &data);
    return std::string(data, static_cast<std::size_t>(size));
}
std::string cert_pem(X509* cert) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), BIO_free_all);
    PEM_write_bio_X509(bio.get(), cert);
    return slurp(bio.get());
}
std::string key_pem(EVP_PKEY* key) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), BIO_free_all);
    PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr);
    return slurp(bio.get());
}

// ----------------------------------------------------------------------------- môi trường full-stack

struct Opt {
    bool ota{true};
    bool commissioning{true};
    bool spa{true};
    bool maintenance{true};
};

struct Env {
    explicit Env(FakeRuntime::Handler handler = [](const Json& r, int) { return with_state(r, "held"); }, Opt options = {})
        : opt(options) {
        sessions = std::make_unique<SessionAuthority>(fixture().json, 900s, 600s);
        int fds[2];
        if (::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) != 0) { throw std::runtime_error("socketpair_failed"); }
        upd::SeqpacketMaintenanceOptions mopt;
        mopt.boot_id = kBootHex;
        client = std::make_unique<upd::SeqpacketMaintenanceClient>(fds[0], mopt);
        runtime = std::make_unique<FakeRuntime>(fds[1], std::move(handler));
        if (opt.spa) {
            dist = dist_dir.path / "dist";
            write_text(dist / "index.html", "<!doctype html><title>HelioGate</title>");
            write_text(dist / "assets/app-abc123.js", "console.log(1);");
        }
        ota_dir = ota_root.path / "ota";
        fs::create_directories(ota_dir);
        ::chmod(ota_dir.c_str(), 0700);
        make_stack();
    }
    ~Env() {
        stack.reset();  // dịch vụ trước, rồi mới tới client/runtime mà chúng mượn
        runtime.reset();
        client.reset();
    }
    void make_stack() {
        WebStackConfig cfg;
        cfg.sessions = sessions.get();
        cfg.site_id = "site-e2e";
        if (opt.ota) {
            cfg.ota_state_dir = ota_dir.string();
            cfg.ota_initial_slots = slots();
            if (opt.maintenance) { cfg.ota_maintenance = client.get(); }
        }
        cfg.enable_commissioning = opt.commissioning;
        if (opt.spa) { cfg.web_dist_dir = dist.string(); }
        stack = std::make_unique<WebStack>(std::move(cfg));
    }
    std::string token(const std::string& user) {
        if (const auto it = tokens.find(user); it != tokens.end()) { return it->second; }
        const auto r = sessions->login(user, fixture().password.at(user), Clock::now() + 60s);
        EXPECT_EQ(r.status, 200) << user;
        return tokens[user] = r.token;
    }
    // Đồng hồ ảo tăng 1 giây mỗi lần gọi (bộ giới hạn tốc độ theo phiên), nhưng không bao giờ đi lùi so với đồng hồ thật.
    WebHttpResponse call(const std::string& method, const std::string& path, const std::string& tok = {},
                         const std::string& body = {}, AccessZone zone = AccessZone::local_lan) {
        WebHttpRequest req;
        req.method = method; req.path = path; req.token = tok; req.body = body; req.zone = zone;
        clock = std::max(clock + 1s, Clock::now());
        req.now = clock; req.deadline = clock + 5s;
        req.now_utc = std::chrono::system_clock::now();
        auto response = stack->handle_http(req);
        bodies.push_back({path, response.body});
        return response;
    }
    [[nodiscard]] std::int64_t now_ms() const { return steady_ms(clock) + 1; }
    // Đưa job đã submit qua download/verify/preflight bằng chính OtaJobService của stack.
    void advance_to_preflight(const std::string& id) {
        auto* ota = stack->ota_jobs();
        ASSERT_NE(ota, nullptr);
        ASSERT_EQ(ota->begin_download(id, now_ms()).status, 200);
        ASSERT_EQ(ota->complete_download_and_verify(id, std::string(64, 'a'), 1000, true, now_ms()).status, 200);
        ASSERT_TRUE(ota->record_preflight(id, {true, true, true, true, true, true, "ok"}, now_ms()).accepted);
    }

    Opt opt;
    file_test::TempRoot ota_root, dist_dir;
    fs::path ota_dir, dist;
    std::unique_ptr<SessionAuthority> sessions;
    std::unique_ptr<upd::SeqpacketMaintenanceClient> client;
    std::unique_ptr<FakeRuntime> runtime;
    std::unique_ptr<WebStack> stack;
    std::map<std::string, std::string> tokens;
    std::vector<std::pair<std::string, std::string>> bodies;  // (path, body) mọi response đã nhận
    Clock::time_point clock{Clock::now()};
};

// ----------------------------------------------------------------------------- 1

TEST(WebStackE2e, SpaAuthAndRbacThroughHandleHttp) {
    Env env;
    for (const char* path : {"/", "/commissioning", "/ota"}) {
        const auto r = env.call("GET", path);
        EXPECT_EQ(r.status, 200) << path;
        EXPECT_EQ(r.content_type, "text/html; charset=utf-8");
        EXPECT_NE(r.body.find("HelioGate"), std::string::npos);
    }
    EXPECT_EQ(env.call("GET", "/assets/app-abc123.js").status, 200);

    // /api/* không bao giờ rơi sang index.html.
    const auto unknown = env.call("GET", "/api/v1/unknown");
    EXPECT_EQ(unknown.status, 404);
    EXPECT_EQ(unknown.content_type, "application/json");
    EXPECT_EQ(error_of(unknown), "not_found");
    EXPECT_EQ(unknown.body.find("HelioGate"), std::string::npos);
    EXPECT_EQ(env.call("GET", "/api").status, 404);
    EXPECT_EQ(env.call("GET", "/api/").content_type, "application/json");
    EXPECT_EQ(env.call("GET", "/api/commissioning").body.find("HelioGate"), std::string::npos);

    // 401 khi chưa đăng nhập; viewer đọc được nhưng bị 403 khi ghi OTA; admin được phép.
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs").status, 401);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", env.token("viewer")).status, 200);
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", env.token("viewer"), offer_body("job-v").dump()).status, 403);
    const auto created = env.call("POST", "/api/v1/ota/jobs", env.token("admin"), offer_body("job-a").dump());
    EXPECT_EQ(created.status, 201) << created.body;
    EXPECT_EQ(body_of(created).at("stage"), "offered");
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/job-a", env.token("viewer")).status, 200);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", env.token("viewer"), "{}").status, 403);
    // Phương thức sai trên route API -> 405 từ router, không phải SPA.
    EXPECT_EQ(env.call("DELETE", "/api/v1/ota/jobs", env.token("admin")).status, 405);
}

// ----------------------------------------------------------------------------- 2

TEST(WebStackE2e, CommissioningOverHttpWithRealPtyScan) {
    Env env;
    PtyRtuBus bus("rs485_1", {{1, {{{3, 100}, 0x5300}}}, {2, {{{3, 100}, 0x1234}, {{4, 5000}, 0x3300}}}});
    comm::SteadyScanClock scan_clock;
    comm::BusOwnerScanAdapter adapter(bus,
        {comm::ProbeSignature{"PM5300", comm::RegisterBank::holding, 100, 1, std::uint16_t{0x5300}},
         comm::ProbeSignature{"SG33CX", comm::RegisterBank::input, 5000, 1, std::uint16_t{0x3300}}}, scan_clock);
    comm::BoundedScanner scanner(adapter, scan_clock);
    std::vector<comm::Endpoint> targets;
    for (std::uint16_t unit = 1; unit <= 3; ++unit) {  // unit 3 không có thiết bị -> im lặng
        targets.push_back({comm::EndpointTransport::rs485, "rs485_1", {}, 0, unit});
    }
    const auto scan = scanner.scan(targets, {.max_targets = 8, .max_probes_per_sec = 100, .per_probe_timeout_ms = 150, .max_duration_ms = 20000},
        std::stop_token{});
    ASSERT_EQ(scan.found_count, 2U);
    EXPECT_GT(bus.bytes_received_by_devices(), 0U);  // khung RTU thật đã đi qua PTY

    const auto admin = env.token("admin");
    EXPECT_EQ(body_of(env.call("GET", "/api/v1/commissioning/status", admin)).at("binding_count"), 0);

    std::vector<Json> bindings;
    for (const auto& found : scan.endpoints) {
        if (!found.reachable) { continue; }
        const bool meter = found.model_hint == "PM5300";
        bindings.push_back(binding_json("dev-" + std::to_string(found.endpoint.unit_id), meter ? "pcc_meter" : "pv_inverter",
            found.endpoint.unit_id, "lab." + found.model_hint));
    }
    ASSERT_EQ(bindings.size(), 2U);
    const auto post = env.call("POST", "/api/v1/commissioning/bindings", admin,
        Json{{"hardware_profile_hash", std::string(64, 'a')}, {"bindings", bindings}}.dump());
    ASSERT_EQ(post.status, 200) << post.body;
    const auto digest = body_of(post).at("binding_digest").get<std::string>();
    EXPECT_EQ(digest.size(), 64U);

    const auto status = env.call("GET", "/api/v1/commissioning/status", admin);
    ASSERT_EQ(status.status, 200) << status.body;
    const auto sj = body_of(status);
    EXPECT_EQ(sj.at("binding_count"), 2);
    EXPECT_EQ(sj.at("binding_digest"), digest);
    EXPECT_EQ(sj.at("inventory_gate"), "passed");
    EXPECT_FALSE(sj.at("control_enable_eligible").get<bool>());
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/report", admin).status, 409);  // chưa đủ gate: không phải 503

    auto* engine = env.stack->commissioning();
    ASSERT_NE(engine, nullptr);
    comm::PreflightSample good{.quality = domain::PointQuality::good, .stale = false, .unit_and_sign_verified = true, .read_rtt_ms = 40};
    ASSERT_EQ(engine->record_preflight_sample("dev-1", good, 20), comm::PreflightOutcome::passed);
    ASSERT_EQ(engine->record_preflight_sample("dev-2", good, 21), comm::PreflightOutcome::passed);
    comm::ShadowObservation obs;
    obs.devices.push_back({"dev-1", domain::PointQuality::good, false, false, -20.0});
    obs.devices.push_back({"dev-2", domain::PointQuality::good, false, false, 20.0});
    for (std::uint64_t i = 0; i < 3; ++i) { ASSERT_EQ(engine->record_shadow_cycle(obs, 30 + i), comm::ShadowOutcome::good_cycle); }

    const auto report = env.call("GET", "/api/v1/commissioning/report", env.token("viewer"));
    ASSERT_EQ(report.status, 200) << report.body;
    EXPECT_TRUE(comm::verify_commissioning_report_hash(report.body));
    EXPECT_NE(report.body.find("site-e2e"), std::string::npos);
    EXPECT_NE(report.body.find(digest), std::string::npos);
    EXPECT_TRUE(body_of(env.call("GET", "/api/v1/commissioning/status", admin)).at("control_enable_eligible").get<bool>());
}

// ----------------------------------------------------------------------------- 3

TEST(WebStackE2e, OtaJobOverHttpWithSeqpacketMaintenanceAndRestart) {
    Env env([](const Json& r, int index) { return with_state(r, index == 1 ? "pending" : "held"); });
    const auto admin = env.token("admin");
    ASSERT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-1").dump()).status, 201);
    env.advance_to_preflight("job-1");

    const auto maint = env.call("POST", "/api/v1/ota/jobs/job-1/maintenance", admin, Json{{"timeout_ms", 5000}}.dump());
    ASSERT_EQ(maint.status, 200) << maint.body;
    const auto mj = body_of(maint);
    EXPECT_TRUE(mj.at("accepted").get<bool>());
    EXPECT_EQ(mj.at("stage"), "installing");
    EXPECT_GE(env.runtime->requests(), 2);  // pending rồi held trên socket SEQPACKET thật

    const auto before = body_of(env.call("GET", "/api/v1/ota/jobs/job-1", admin));
    EXPECT_EQ(before.at("stage"), "installing");
    EXPECT_EQ(before.at("target_slot"), "slot_b");

    // Khởi động lại: hủy stack, dựng stack mới trên cùng thư mục trạng thái.
    env.stack.reset();
    env.make_stack();
    const auto after = env.call("GET", "/api/v1/ota/jobs/job-1", admin);
    ASSERT_EQ(after.status, 200) << after.body;
    const auto aj = body_of(after);
    EXPECT_EQ(aj.at("stage"), "installing");
    EXPECT_EQ(aj.at("target_slot"), "slot_b");
    EXPECT_EQ(aj.at("job_id"), "job-1");
    EXPECT_EQ(aj.at("revision"), before.at("revision"));
    EXPECT_EQ(env.stack->ota_jobs()->current_job().stage, upd::JobStage::installing);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", admin).status, 200);
}

// ----------------------------------------------------------------------------- 4

TEST(WebStackE2e, OtaMaintenanceDeniedThenCancelOverHttp) {
    Env env([](const Json& r, int) { return with_state(r, "denied"); });
    const auto admin = env.token("admin");
    ASSERT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-1").dump()).status, 201);
    env.advance_to_preflight("job-1");

    const auto maint = env.call("POST", "/api/v1/ota/jobs/job-1/maintenance", admin, Json{{"timeout_ms", 2000}}.dump());
    EXPECT_EQ(maint.status, 409) << maint.body;
    const auto mj = body_of(maint);
    EXPECT_FALSE(mj.at("accepted").get<bool>());
    EXPECT_EQ(mj.at("reason"), "maintenance_deferred");
    EXPECT_EQ(mj.at("stage"), "deferred");

    const auto cancel = env.call("POST", "/api/v1/ota/jobs/job-1/cancel", admin, Json{{"reason", "operator"}}.dump());
    ASSERT_EQ(cancel.status, 200) << cancel.body;
    EXPECT_EQ(body_of(cancel).at("stage"), "cancelled");
    EXPECT_GE(env.client->release_count(), 1U);
    // Sau khi hủy, job không thể quay lại cài đặt.
    EXPECT_NE(env.call("POST", "/api/v1/ota/jobs/job-1/maintenance", admin).status, 200);
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs/job-1/cancel", env.token("viewer")).status, 403);
}

// ----------------------------------------------------------------------------- 5

TEST(WebStackE2e, AuthSupportAndTlsOnSameStack) {
    Env env;
    const auto& fx = fixture();
    const auto viewer = env.token("viewer");
    const auto fresh = random_secret();
    const auto changed = env.call("POST", "/api/v1/auth/password", viewer,
        Json{{"current_password", fx.password.at("viewer")}, {"new_password", fresh}}.dump());
    ASSERT_EQ(changed.status, 200) << changed.body;
    ASSERT_FALSE(changed.rotated_session_token.empty());
    EXPECT_EQ(changed.body.find(changed.rotated_session_token), std::string::npos);
    EXPECT_EQ(changed.body.find(fresh), std::string::npos);
    EXPECT_EQ(changed.body.find(fx.password.at("viewer")), std::string::npos);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", viewer).status, 401);  // token cũ bị thu hồi
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", changed.rotated_session_token).status, 200);

    const auto admin = env.token("admin");
    const auto create = env.call("POST", "/api/v1/support/sessions", admin,
        Json{{"support_actor", "vendor-1"}, {"ticket_id", "TCK-1"}, {"scopes", Json::array({"read"})}, {"ttl_seconds", 600}}.dump());
    ASSERT_EQ(create.status, 201) << create.body;
    const auto session_id = body_of(create).at("session_id").get<std::string>();
    const auto support_token = body_of(create).at("token").get<std::string>();
    env.bodies.pop_back();  // token hỗ trợ chỉ trả đúng một lần trong response tạo, theo thiết kế
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", support_token, {}, AccessZone::vpn).status, 200);  // scope read, chỉ qua VPN
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", support_token).status, 403);  // ngoài VPN: fail-closed
    const auto list = env.call("GET", "/api/v1/support/sessions", admin);
    ASSERT_EQ(list.status, 200);
    EXPECT_NE(list.body.find(session_id), std::string::npos);
    EXPECT_EQ(list.body.find(support_token), std::string::npos);
    EXPECT_EQ(env.call("DELETE", "/api/v1/support/sessions/" + session_id, admin).status, 200);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", support_token, {}, AccessZone::vpn).status, 401);

    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    const auto ec = make_ec_key();
    const auto other = make_ec_key();
    ASSERT_TRUE(ec && other);
    const auto cert = make_cert(ec.get(), t - 86400, t + 30 * 86400);
    const auto ok = env.call("POST", "/api/v1/tls/validate", admin, Json{{"cert_pem", cert_pem(cert.get())}, {"key_pem", key_pem(ec.get())}}.dump());
    ASSERT_EQ(ok.status, 200) << ok.body;
    EXPECT_TRUE(body_of(ok).at("valid").get<bool>());
    EXPECT_EQ(ok.body.find("PRIVATE KEY"), std::string::npos);
    const auto bad = env.call("POST", "/api/v1/tls/validate", admin, Json{{"cert_pem", cert_pem(cert.get())}, {"key_pem", key_pem(other.get())}}.dump());
    EXPECT_EQ(bad.status, 400);
    EXPECT_EQ(bad.body.find("PRIVATE KEY"), std::string::npos);
    EXPECT_EQ(env.call("POST", "/api/v1/tls/validate", env.token("viewer"), "{}").status, 401);  // token cũ của viewer đã thu hồi
}

// ----------------------------------------------------------------------------- 6

TEST(WebStackE2e, FailClosedWithoutOptInAndOnConflictingConfig) {
    SessionAuthority sessions(fixture().json, 900s, 600s);
    auto clock = Clock::now();
    const auto call = [&](WebStack& stack, const std::string& path, const std::string& token) {
        WebHttpRequest req;
        req.method = "GET"; req.path = path; req.token = token;
        clock += 1s;  // bộ giới hạn tốc độ theo phiên dùng request.now
        req.now = clock; req.deadline = clock + 5s;
        return stack.handle_http(req);
    };
    {
        WebStackConfig cfg;
        cfg.sessions = &sessions;
        WebStack bare(std::move(cfg));
        EXPECT_EQ(bare.ota_jobs(), nullptr);
        EXPECT_EQ(bare.commissioning(), nullptr);
        EXPECT_EQ(bare.spa_assets(), nullptr);
        const auto token = sessions.login("admin", fixture().password.at("admin"), Clock::now() + 60s).token;
        const auto ota = call(bare, "/api/v1/ota/jobs", token);
        EXPECT_EQ(ota.status, 503);
        EXPECT_EQ(error_of(ota), "service_unavailable");
        EXPECT_EQ(call(bare, "/api/v1/ota/jobs/job-1", token).status, 503);
        EXPECT_EQ(error_of(call(bare, "/api/v1/commissioning/status", token)), "service_unavailable");
        EXPECT_EQ(call(bare, "/api/v1/commissioning/report", token).status, 503);
        // Không có SPA: đường dẫn không phải API trả 404 JSON.
        const auto page = call(bare, "/", token);
        EXPECT_EQ(page.status, 404);
        EXPECT_EQ(error_of(page), "not_found");
    }

    file_test::TempRoot root;
    const auto dir = root.path / "ota";
    fs::create_directories(dir);
    ::chmod(dir.c_str(), 0700);
    {
        WebStackConfig none;
        EXPECT_THROW(WebStack{std::move(none)}, std::invalid_argument);  // sessions == nullptr
        auto owned = upd::OtaJobService::open(file_test::files(dir), slots(), nullptr);
        ASSERT_TRUE(owned.ok()) << owned.detail;
        WebStackConfig both;
        both.sessions = &sessions;
        both.ota_state_dir = (root.path / "other").string();
        both.external_ota_jobs = owned.service.get();
        EXPECT_THROW(WebStack{std::move(both)}, std::invalid_argument);
        comm::CommissioningLimits limits;
        limits.max_devices = 4;
        limits.max_devices_per_rs485_bus = 2;
        limits.allowed_bus_ids = {"rs485_1"};
        limits.max_rtt_ms = 500;
        limits.min_consecutive_good_cycles = 3;
        comm::CommissioningEngine engine(limits);
        WebStackConfig comm_both;
        comm_both.sessions = &sessions;
        comm_both.enable_commissioning = true;
        comm_both.external_commissioning = &engine;
        EXPECT_THROW(WebStack{std::move(comm_both)}, std::invalid_argument);
        // Dịch vụ ngoài thì dùng nguyên con trỏ, không sở hữu.
        WebStackConfig external;
        external.sessions = &sessions;
        external.external_ota_jobs = owned.service.get();
        external.external_commissioning = &engine;
        WebStack stack(std::move(external));
        EXPECT_EQ(stack.ota_jobs(), owned.service.get());
        EXPECT_EQ(stack.commissioning(), &engine);
    }
    {
        WebStackConfig missing;
        missing.sessions = &sessions;
        missing.ota_state_dir = (root.path / "does-not-exist").string();
        missing.ota_initial_slots = slots();
        EXPECT_THROW(WebStack{std::move(missing)}, std::runtime_error);
        WebStackConfig bad_dist;
        bad_dist.sessions = &sessions;
        bad_dist.web_dist_dir = (root.path / "no-dist").string();
        EXPECT_THROW(WebStack{std::move(bad_dist)}, std::runtime_error);
        WebStackConfig bad_slots;
        bad_slots.sessions = &sessions;
        const auto fresh_dir = root.path / "ota-empty";
        fs::create_directories(fresh_dir);
        ::chmod(fresh_dir.c_str(), 0700);
        bad_slots.ota_state_dir = fresh_dir.string();  // thư mục chưa có state + slot rỗng -> initial slots không hợp lệ
        EXPECT_THROW(WebStack{std::move(bad_slots)}, std::runtime_error);
    }

    // File trạng thái bị hỏng: ném lỗi fail-closed, không xóa/ghi đè file, thông báo không chứa đường dẫn.
    {
        WebStackConfig cfg;
        cfg.sessions = &sessions;
        cfg.ota_state_dir = dir.string();
        cfg.ota_initial_slots = slots();
        { WebStack first(std::move(cfg)); }
    }
    const auto state = dir / "ota_job_state.json";
    ASSERT_TRUE(fs::exists(state));
    const std::string garbage = "{\"schema\": corrupt-by-test";
    file_test::put(state, garbage);
    WebStackConfig again;
    again.sessions = &sessions;
    again.ota_state_dir = dir.string();
    again.ota_initial_slots = slots();
    try {
        WebStack broken(std::move(again));
        FAIL() << "corrupt state must be rejected";
    } catch (const std::runtime_error& error) {
        const std::string what = error.what();
        EXPECT_EQ(what.find(root.path.string()), std::string::npos) << what;
        EXPECT_EQ(what.find("/tmp"), std::string::npos) << what;
    }
    ASSERT_TRUE(fs::exists(state));
    EXPECT_EQ(file_test::get(state), garbage);
}

// ----------------------------------------------------------------------------- 7

TEST(WebStackE2e, NoFdLeakAndNoPathOrSecretInResponses) {
    // Khởi động lạnh: OpenSSL/thread-local mở fd lười (nếu có) trước khi lấy mốc.
    { Env warm; (void)warm.call("GET", "/api/v1/ota/jobs", warm.token("admin")); }
    const auto fds_before = open_fd_count();
    std::vector<std::pair<std::string, std::string>> bodies;
    std::string admin_token, viewer_token, temp_root, dist_root;
    {
        Env env([](const Json& r, int index) { return with_state(r, index == 1 ? "pending" : "held"); });
        temp_root = env.ota_root.path.string();
        dist_root = env.dist_dir.path.string();
        const auto admin = admin_token = env.token("admin");
        viewer_token = env.token("viewer");
        PtyRtuBus bus("rs485_1", {{1, {{{3, 100}, 0x5300}}}});
        comm::SteadyScanClock scan_clock;
        comm::BusOwnerScanAdapter adapter(bus, {comm::ProbeSignature{"PM5300", comm::RegisterBank::holding, 100, 1, std::uint16_t{0x5300}}}, scan_clock);
        comm::BoundedScanner scanner(adapter, scan_clock);
        const std::vector<comm::Endpoint> one{{comm::EndpointTransport::rs485, "rs485_1", {}, 0, 1}};
        const auto scan = scanner.scan(one,
            {.max_targets = 4, .max_probes_per_sec = 100, .per_probe_timeout_ms = 150, .max_duration_ms = 10000}, std::stop_token{});
        ASSERT_EQ(scan.found_count, 1U);

        EXPECT_EQ(env.call("GET", "/").status, 200);
        EXPECT_EQ(env.call("GET", "/assets/missing.js").status, 404);
        EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin,
            Json{{"hardware_profile_hash", std::string(64, 'a')}, {"bindings", Json::array({binding_json("dev-1", "pcc_meter", 1, "lab.PM5300")})}}.dump()).status, 200);
        EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", admin).status, 200);
        EXPECT_EQ(env.call("GET", "/api/v1/commissioning/report", admin).status, 409);
        ASSERT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-1").dump()).status, 201);
        env.advance_to_preflight("job-1");
        EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs/job-1/maintenance", admin, Json{{"timeout_ms", 5000}}.dump()).status, 200);
        EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", admin).status, 200);
        EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/job-1", viewer_token).status, 200);
        EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/missing", admin).status, 404);
        EXPECT_EQ(env.call("GET", "/api/v1/auth/accounts", admin).status, 200);
        EXPECT_EQ(env.call("GET", "/api/v1/auth/accounts", viewer_token).status, 403);
        env.stack.reset();
        env.make_stack();
        EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/job-1", admin).status, 200);
        bodies = env.bodies;
    }
    ASSERT_GE(bodies.size(), 10U);
    for (const auto& [path, body] : bodies) {
        for (const auto& needle : {temp_root, dist_root, std::string("/tmp"), std::string("/dev"), std::string("/var"),
                 std::string("/home"), admin_token, viewer_token, fixture().password.at("admin"), fixture().password.at("viewer")}) {
            ASSERT_FALSE(needle.empty());
            EXPECT_EQ(body.find(needle), std::string::npos) << path << " leaks " << needle << ": " << body;
        }
    }
    EXPECT_EQ(open_fd_count(), fds_before);
}

}  // namespace
}  // namespace sbk::edge::manager::web::test
