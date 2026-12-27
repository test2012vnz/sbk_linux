// Chặng 4B: nghiệm thu 5 endpoint vận hành (telemetry, devices, control/intents, history) qua WebStack::handle_http,
// không cần Drogon. SessionAuthority, WebApiRouter và WebStack là thật. Lịch sử đọc từ HistoryStore (SQLite WAL) thật qua
// HistoryStoreQueryAdapter (khi build có SBK_EDGE_ENABLE_HISTORY_STORAGE); telemetry/devices/control dùng provider giả vì
// Manager chưa có nguồn dữ liệu sống tương ứng.
#include <sbk_edge/manager/web/web_stack.hpp>
#ifdef SBK_EDGE_WEB_HISTORY_TEST
#include <sbk_edge/manager/web/history_query_adapter.hpp>
#endif

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace sbk::edge::manager::web::test {
namespace {

using Json = nlohmann::json;
using Clock = SessionAuthority::Clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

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
        // Mỗi tài khoản chỉ giữ một phiên; các tài khoản phụ (op2, op3, vw2, vw3) dành cho kiểm thử đa luồng.
        for (const auto& [user, role] : std::vector<std::pair<std::string, std::string>>{{"admin", "admin"}, {"operator", "operator"},
                 {"viewer", "viewer"}, {"op2", "operator"}, {"op3", "operator"}, {"vw2", "viewer"}, {"vw3", "viewer"}}) {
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

// ----------------------------------------------------------------------------- provider giả (an toàn đa luồng)

class FakeTelemetry final : public TelemetryProvider {
public:
    std::optional<TelemetrySnapshotView> snapshot() override {
        ++calls;
        if (!available) { return std::nullopt; }
        TelemetrySnapshotView view;
        view.sampled_utc_ms = 1'735'200'000'000;
        view.points = {
            {"pv_active_power", TelemetryGroup::pv, "kW", 420.5, DataQuality::good, 120},
            {"pcc_active_power", TelemetryGroup::pcc, "kW", std::nullopt, DataQuality::stale, 90'000},
            {"load_active_power", TelemetryGroup::load, "kW", std::nullopt, DataQuality::bad, std::nullopt},
            {"bess_soc", TelemetryGroup::bess, "%", std::nullopt, DataQuality::unavailable, std::nullopt},
            {"pv_nan", TelemetryGroup::pv, "kW", std::numeric_limits<double>::quiet_NaN(), DataQuality::good, 5},
            {"pv_measured_zero", TelemetryGroup::pv, "kW", 0.0, DataQuality::good, 7}};
        return view;
    }
    std::atomic<int> calls{0};
    bool available{true};
};

class FakeDevices final : public DeviceStatusProvider {
public:
    std::optional<std::vector<DeviceStatusView>> devices() override {
        return std::vector<DeviceStatusView>{
            {"inv-01", "rs485_1", "sungrow_sg110cx", PollState::polling, DataQuality::good, 200},
            {"mtr-01", "rs485_2", "meter_x", PollState::idle, DataQuality::stale, 31'000},
            {"inv-02", "rs485_1", "sungrow_sg110cx", PollState::error, DataQuality::unavailable, std::nullopt}};
    }
};

class FakeIntents final : public ControlIntentProvider {
public:
    ControlIntentSubmitResult submit(const std::string& target, double setpoint_kw) override {
        const std::lock_guard lock(mutex_);
        last_target = target;
        last_setpoint = setpoint_kw;
        if (target == "unknown-target") { return {400, "unknown_target", {}}; }
        if (target == "busy-target") { return {409, "intent_conflict", {}}; }
        if (target == "weird-reason") { return {409, "Có\r\nHeader: x", {}}; }
        if (target == "bad-status") { return {502, "x", {}}; }
        ControlIntentView view;
        view.id = "ctrl-" + std::to_string(++counter_);
        view.accepted = StageState::done;  // provider quyết định giai đoạn; router không tự đặt
        intents_[view.id] = view;
        return {200, "accepted", view};
    }
    std::optional<ControlIntentView> get(const std::string& id) override {
        const std::lock_guard lock(mutex_);
        const auto it = intents_.find(id);
        if (it == intents_.end()) { return std::nullopt; }
        return it->second;
    }
    void advance(const std::string& id, StageState dispatched, StageState readback, StageState effect) {
        const std::lock_guard lock(mutex_);
        auto& view = intents_.at(id);
        view.dispatched = dispatched;
        view.readback_verified = readback;
        view.effect_observed = effect;
    }
    std::string last_target;
    double last_setpoint{};

private:
    std::mutex mutex_;
    std::map<std::string, ControlIntentView> intents_;
    int counter_{0};
};

// ----------------------------------------------------------------------------- môi trường

[[maybe_unused]] constexpr std::int64_t kBase = 1'800'000'000'000;  // chia hết cho 60000
#ifdef SBK_EDGE_WEB_HISTORY_TEST
namespace hist = sbk::edge::history;
constexpr const char* kSeriesName = "pv_active_power";

hist::Series test_series() { return {1, 1, {domain::PointId::active_power_total, 0}, 1}; }
hist::Segment test_segment() {
    domain::RuntimeEpoch epoch;
    epoch.bytes[0] = 1;
    return {test_series(), epoch, 3};
}

struct TempDir {
    TempDir() {
        std::string pattern = (fs::temp_directory_path() / "sbk-4b-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) { throw std::runtime_error("mkdtemp"); }
        path = pattern;
    }
    ~TempDir() { std::error_code ignored; fs::remove_all(path, ignored); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    fs::path path;
};

// Kho OP01 không cho phép gauge có discontinuity, nên STALE chỉ xuất hiện ở bộ đếm (chuỗi pv_energy bên dưới).
// Gauge: phút 0,1,2: GOOD; phút 3: không có mẫu tốt (UNAVAILABLE); phút 4: GOOD giá trị đo được 0.
std::vector<hist::Minute> make_minutes() {
    std::vector<hist::Minute> rows;
    const auto seg = test_segment();
    const auto gauge = [&](int minute, double value) {
        const auto start = kBase + minute * hist::minute_ms;
        const std::array samples{hist::Observation{start, static_cast<std::uint64_t>(minute + 1), domain::PointQuality::good, value}};
        auto row = hist::summarize_minute(seg, start, hist::minute_ms, samples);
        if (!row) { throw std::runtime_error("summarize_minute"); }
        return *row;
    };
    rows.push_back(gauge(0, 412.3));
    rows.push_back(gauge(1, 415.0));
    rows.push_back(gauge(2, 300.0));
    {
        const auto start = kBase + 3 * hist::minute_ms;
        const std::array samples{hist::Observation{start + 40'000, 40, domain::PointQuality::stale, 900.0}};
        auto row = hist::summarize_minute(seg, start, 20'000, samples);
        if (!row || row->good_samples != 0) { throw std::runtime_error("unavailable_fixture"); }
        rows.push_back(*row);
    }
    rows.push_back(gauge(4, 0.0));
    return rows;
}

hist::Series energy_series() { return {1, 1, {domain::PointId::total_energy_generated, 0}, 1}; }

// Bộ đếm: phút 0 liên tục (delta 60 -> GOOD); phút 1 thiếu mốc cuối (discontinuity, không delta -> STALE + null).
std::vector<hist::Minute> make_counter_minutes() {
    domain::RuntimeEpoch epoch;
    epoch.bytes[0] = 1;
    const hist::Segment seg{energy_series(), epoch, 3};
    const auto start0 = kBase;
    const auto start1 = kBase + hist::minute_ms;
    const std::array full{hist::Observation{start0, 1, domain::PointQuality::good, 100}, hist::Observation{start0 + 30'000, 2, domain::PointQuality::good, 132},
        hist::Observation{start0 + hist::minute_ms, 3, domain::PointQuality::good, 160}};
    const std::array partial{hist::Observation{start1, 3, domain::PointQuality::good, 160}, hist::Observation{start1 + 30'000, 4, domain::PointQuality::good, 170}};
    const auto a = hist::summarize_minute(seg, start0, 30'000, full);
    const auto b = hist::summarize_minute(seg, start1, 30'000, partial);
    if (!a || !b) { throw std::runtime_error("counter_fixture"); }
    return {*a, *b};
}
#endif

struct Env {
    Env() {
        sessions = std::make_unique<SessionAuthority>(fixture().json, 900s, 600s);
#ifdef SBK_EDGE_WEB_HISTORY_TEST
        open_history();
#endif
        make_stack(true);
    }
#ifdef SBK_EDGE_WEB_HISTORY_TEST
    void open_history() {
        const auto db = dir.path / "history.db";
        {
            auto [writer, error] = hist::HistoryStore::open(db, "op4b-fixture", hist::OpenMode::create_new);
            if (!writer) { throw std::runtime_error("history_create"); }
            auto minutes = make_minutes();
            for (auto& m : make_counter_minutes()) { minutes.push_back(std::move(m)); }
            const auto appended = writer->append(minutes);
            if (appended != hist::Error::none) { throw std::runtime_error("history_append:" + std::to_string(static_cast<int>(appended))); }
        }
        auto [reader, error] = hist::HistoryStore::open(db, "op4b-fixture", hist::OpenMode::read_only);
        if (!reader) { throw std::runtime_error("history_open_reader"); }
        store = std::move(reader);
        adapter = std::make_unique<HistoryStoreQueryAdapter>(*store, std::map<std::string, hist::Series>{{kSeriesName, test_series()}, {"pv_energy", energy_series()}});
    }
#endif
    void make_stack(bool providers) {
        stack.reset();
        WebStackConfig cfg;
        cfg.sessions = sessions.get();
        if (providers) {
            cfg.telemetry = &telemetry;
            cfg.devices = &devices;
            cfg.control_intents = &intents;
#ifdef SBK_EDGE_WEB_HISTORY_TEST
            cfg.history = adapter.get();
#endif
        }
        stack = std::make_unique<WebStack>(std::move(cfg));
    }
    std::string token(const std::string& user) {
        if (const auto it = tokens.find(user); it != tokens.end()) { return it->second; }
        const auto r = sessions->login(user, fixture().password.at(user), Clock::now() + 60s);
        EXPECT_EQ(r.status, 200) << user;
        return tokens[user] = r.token;
    }
    std::string support_token() {
        const auto admin = token("admin");
        const auto r = call("POST", "/api/v1/support/sessions", admin,
            Json{{"support_actor", "vendor-1"}, {"ticket_id", "TCK-1"}, {"scopes", Json::array({"read"})}, {"ttl_seconds", 600}}.dump());
        EXPECT_EQ(r.status, 201) << r.body;
        return Json::parse(r.body).at("token").get<std::string>();
    }
    // Đồng hồ ảo tăng 1 giây mỗi lần gọi (bộ giới hạn tốc độ theo phiên), không bao giờ đi lùi so với đồng hồ thật.
    WebHttpResponse call(const std::string& method, const std::string& path, const std::string& tok = {},
                         const std::string& body = {}, AccessZone zone = AccessZone::local_lan) {
        WebHttpRequest req;
        req.method = method; req.path = path; req.token = tok; req.body = body; req.zone = zone;
        clock = std::max(clock + 1s, Clock::now());
        req.now = clock; req.deadline = clock + 5s;
        req.now_utc = std::chrono::system_clock::now();
        return stack->handle_http(req);
    }

#ifdef SBK_EDGE_WEB_HISTORY_TEST
    TempDir dir;
    std::unique_ptr<hist::HistoryStore> store;
    std::unique_ptr<HistoryStoreQueryAdapter> adapter;
#endif
    FakeTelemetry telemetry;
    FakeDevices devices;
    FakeIntents intents;
    std::unique_ptr<SessionAuthority> sessions;
    std::unique_ptr<WebStack> stack;
    std::map<std::string, std::string> tokens;
    Clock::time_point clock{Clock::now()};
};

Json body_of(const WebHttpResponse& r) { return Json::parse(r.body); }

[[maybe_unused]] std::string history_url(std::int64_t from, std::int64_t to, int limit, const std::string& cursor = {}, const std::string& series = "pv_active_power") {
    std::string url = "/api/v1/history?series=" + series + "&from_utc_ms=" + std::to_string(from) + "&to_utc_ms=" + std::to_string(to) +
        "&limit=" + std::to_string(limit);
    if (!cursor.empty()) { url += "&cursor=" + cursor; }
    return url;
}

const std::vector<std::string> kAllRoutes = {"/api/v1/telemetry/snapshot", "/api/v1/devices", "/api/v1/control/intents/ctrl-1",
    "/api/v1/history?series=pv_active_power&from_utc_ms=1800000000000&to_utc_ms=1800000300000&limit=2"};

// ----------------------------------------------------------------------------- 1. telemetry

TEST(WebOperationalRoutes, TelemetrySnapshotKeepsQualityAndNeverFakesZero) {
    Env env;
    const auto r = env.call("GET", "/api/v1/telemetry/snapshot", env.token("viewer"));
    ASSERT_EQ(r.status, 200) << r.body;
    const auto doc = body_of(r);
    EXPECT_EQ(doc.at("sampled_utc_ms").get<std::int64_t>(), 1'735'200'000'000);
    const auto& points = doc.at("points");
    ASSERT_EQ(points.size(), 6U);
    EXPECT_EQ(points[0].at("id"), "pv_active_power");
    EXPECT_EQ(points[0].at("group"), "pv");
    EXPECT_EQ(points[0].at("unit"), "kW");
    EXPECT_DOUBLE_EQ(points[0].at("value").get<double>(), 420.5);
    EXPECT_EQ(points[0].at("quality"), "GOOD");
    EXPECT_EQ(points[0].at("age_ms").get<int>(), 120);
    EXPECT_EQ(points[1].at("quality"), "STALE");
    EXPECT_TRUE(points[1].at("value").is_null());
    EXPECT_EQ(points[1].at("age_ms").get<int>(), 90'000);
    EXPECT_EQ(points[2].at("quality"), "BAD");
    EXPECT_TRUE(points[2].at("value").is_null());
    EXPECT_TRUE(points[2].at("age_ms").is_null());
    EXPECT_EQ(points[3].at("quality"), "UNAVAILABLE");
    EXPECT_EQ(points[3].at("group"), "bess");
    EXPECT_TRUE(points[3].at("value").is_null());
    EXPECT_TRUE(points[4].at("value").is_null()) << "NaN phải thành null";
    ASSERT_TRUE(points[5].at("value").is_number()) << "0 đo được vẫn là số 0";
    EXPECT_DOUBLE_EQ(points[5].at("value").get<double>(), 0.0);
    // Provider báo không sẵn sàng -> 503, không trả snapshot rỗng giả.
    env.telemetry.available = false;
    EXPECT_EQ(env.call("GET", "/api/v1/telemetry/snapshot", env.token("viewer")).status, 503);
}

// ----------------------------------------------------------------------------- 2. devices

TEST(WebOperationalRoutes, DevicesListCarriesPollStateQualityAndAge) {
    Env env;
    const auto r = env.call("GET", "/api/v1/devices", env.token("viewer"));
    ASSERT_EQ(r.status, 200) << r.body;
    const auto doc = body_of(r);
    const auto& devices = doc.at("devices");
    ASSERT_EQ(devices.size(), 3U);
    EXPECT_EQ(devices[0].at("id"), "inv-01");
    EXPECT_EQ(devices[0].at("bus_id"), "rs485_1");
    EXPECT_EQ(devices[0].at("profile"), "sungrow_sg110cx");
    EXPECT_EQ(devices[0].at("poll_state"), "polling");
    EXPECT_EQ(devices[0].at("quality"), "GOOD");
    EXPECT_EQ(devices[0].at("age_ms").get<int>(), 200);
    EXPECT_EQ(devices[1].at("poll_state"), "idle");
    EXPECT_EQ(devices[1].at("quality"), "STALE");
    EXPECT_EQ(devices[2].at("poll_state"), "error");
    EXPECT_EQ(devices[2].at("quality"), "UNAVAILABLE");
    EXPECT_TRUE(devices[2].at("age_ms").is_null());
    EXPECT_EQ(env.call("POST", "/api/v1/devices", env.token("admin")).status, 405);
}

// ----------------------------------------------------------------------------- 3. control intents: RBAC + 4 stage

TEST(WebOperationalRoutes, ControlIntentRbacAndFourStages) {
    Env env;
    const std::string body = Json{{"target", "pv-fleet"}, {"setpoint_kw", 250.5}}.dump();
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", {}, body).status, 401);
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", env.token("viewer"), body).status, 403);
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", env.support_token(), body, AccessZone::vpn).status, 403);
    EXPECT_TRUE(env.intents.last_target.empty()) << "yêu cầu bị chặn không được tới provider";

    for (const char* user : {"operator", "admin"}) {
        const auto tok = env.token(user);
        const auto r = env.call("POST", "/api/v1/control/intents", tok, body);
        ASSERT_EQ(r.status, 200) << user << ": " << r.body;
        const auto doc = body_of(r);
        const auto id = doc.at("id").get<std::string>();
        EXPECT_EQ(doc.at("stages").at("accepted"), "done");
        EXPECT_EQ(doc.at("stages").at("dispatched"), "pending");
        EXPECT_EQ(doc.at("stages").at("readback_verified"), "pending");
        EXPECT_EQ(doc.at("stages").at("effect_observed"), "pending");
        EXPECT_EQ(env.intents.last_target, "pv-fleet");
        EXPECT_DOUBLE_EQ(env.intents.last_setpoint, 250.5);

        // Tiến triển từng giai đoạn: router chỉ phản ánh đúng những gì provider báo.
        env.intents.advance(id, StageState::done, StageState::pending, StageState::pending);
        auto stage = body_of(env.call("GET", "/api/v1/control/intents/" + id, env.token("viewer"))).at("stages");
        EXPECT_EQ(stage.at("dispatched"), "done");
        EXPECT_EQ(stage.at("readback_verified"), "pending");
        env.intents.advance(id, StageState::done, StageState::done, StageState::unknown);
        stage = body_of(env.call("GET", "/api/v1/control/intents/" + id, env.token("viewer"))).at("stages");
        EXPECT_EQ(stage.at("readback_verified"), "done");
        EXPECT_EQ(stage.at("effect_observed"), "unknown");
        env.intents.advance(id, StageState::done, StageState::failed, StageState::pending);
        stage = body_of(env.call("GET", "/api/v1/control/intents/" + id, env.token("viewer"))).at("stages");
        EXPECT_EQ(stage.at("readback_verified"), "failed");
    }
    EXPECT_EQ(env.call("GET", "/api/v1/control/intents/ctrl-999", env.token("viewer")).status, 404);
    EXPECT_EQ(env.call("GET", "/api/v1/control/intents/..%2f", env.token("viewer")).status, 404);
    EXPECT_EQ(env.call("PUT", "/api/v1/control/intents/ctrl-1", env.token("admin")).status, 405);
    EXPECT_EQ(env.call("GET", "/api/v1/control/intents", env.token("admin")).status, 405);

    // Từ chối hợp lệ của provider đi ra đúng mã; lý do lạ bị lọc.
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", env.token("admin"), Json{{"target", "unknown-target"}, {"setpoint_kw", 1}}.dump()).status, 400);
    const auto conflict = env.call("POST", "/api/v1/control/intents", env.token("admin"), Json{{"target", "busy-target"}, {"setpoint_kw", 1}}.dump());
    EXPECT_EQ(conflict.status, 409);
    EXPECT_EQ(body_of(conflict).at("error"), "intent_conflict");
    const auto weird = env.call("POST", "/api/v1/control/intents", env.token("admin"), Json{{"target", "weird-reason"}, {"setpoint_kw", 1}}.dump());
    EXPECT_EQ(body_of(weird).at("error"), "rejected");
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", env.token("admin"), Json{{"target", "bad-status"}, {"setpoint_kw", 1}}.dump()).status, 500);
}

// ----------------------------------------------------------------------------- 4. control intents: kiểm tra đầu vào

TEST(WebOperationalRoutes, ControlIntentInputValidation) {
    Env env;
    const auto tok = env.token("admin");
    const auto post = [&](const std::string& body) { return env.call("POST", "/api/v1/control/intents", tok, body).status; };
    EXPECT_EQ(post(Json{{"setpoint_kw", 10}}.dump()), 400);                                   // thiếu target
    EXPECT_EQ(post(Json{{"target", "pv-fleet"}}.dump()), 400);                                // thiếu setpoint_kw
    EXPECT_EQ(post(Json{{"target", "pv-fleet"}, {"setpoint_kw", 10}, {"extra", 1}}.dump()), 400);  // thừa khóa
    EXPECT_EQ(post(Json{{"target", "../dev/sda"}, {"setpoint_kw", 10}}.dump()), 400);         // đường dẫn độc hại
    EXPECT_EQ(post(Json{{"target", "/dev/sda"}, {"setpoint_kw", 10}}.dump()), 400);
    EXPECT_EQ(post(Json{{"target", ".."}, {"setpoint_kw", 10}}.dump()), 400);
    EXPECT_EQ(post(Json{{"target", ""}, {"setpoint_kw", 10}}.dump()), 400);
    EXPECT_EQ(post(Json{{"target", "a\nb"}, {"setpoint_kw", 10}}.dump()), 400);               // ký tự điều khiển
    EXPECT_EQ(post(Json{{"target", std::string(65, 'a')}, {"setpoint_kw", 10}}.dump()), 400);
    EXPECT_EQ(post(Json{{"target", 5}, {"setpoint_kw", 10}}.dump()), 400);                    // sai kiểu target
    EXPECT_EQ(post(Json{{"target", "pv-fleet"}, {"setpoint_kw", "10"}}.dump()), 400);         // sai kiểu setpoint
    EXPECT_EQ(post(Json{{"target", "pv-fleet"}, {"setpoint_kw", nullptr}}.dump()), 400);
    EXPECT_EQ(post(R"({"target":"pv-fleet","setpoint_kw":NaN})"), 400);                       // không phải JSON hợp lệ
    EXPECT_EQ(post(R"({"target":"pv-fleet","setpoint_kw":1e999})"), 400);                     // tràn -> Inf hoặc từ chối parse
    EXPECT_EQ(post(R"({"target":"a","target":"b","setpoint_kw":1})"), 400);                   // khóa trùng
    EXPECT_EQ(post("not json"), 400);
    EXPECT_EQ(post(""), 400);
    EXPECT_TRUE(env.intents.last_target.empty()) << "đầu vào sai không được tới provider";
    EXPECT_EQ(post(Json{{"target", "pv-fleet"}, {"setpoint_kw", -50}}.dump()), 200) << "số âm hữu hạn thuộc ngữ nghĩa của provider";
}

#ifdef SBK_EDGE_WEB_HISTORY_TEST
// ----------------------------------------------------------------------------- 5. history trên SQLite WAL thật

TEST(WebOperationalRoutes, HistoryPagesOverRealSqliteStore) {
    Env env;
    const auto tok = env.token("viewer");
    std::vector<Json> rows;
    std::string cursor;
    int pages = 0;
    while (true) {
        const auto r = env.call("GET", history_url(kBase, kBase + 10 * hist::minute_ms, 2, cursor), tok);
        ASSERT_EQ(r.status, 200) << r.body;
        const auto doc = body_of(r);
        for (const auto& row : doc.at("rows")) { rows.push_back(row); }
        ++pages;
        ASSERT_LT(pages, 10) << "phân trang không kết thúc";
        if (doc.at("next_cursor").is_null()) { break; }
        cursor = doc.at("next_cursor").get<std::string>();
        EXPECT_NE(cursor.find(':'), std::string::npos);
    }
    EXPECT_EQ(pages, 3);  // 5 phút, 2 dòng mỗi trang
    ASSERT_EQ(rows.size(), 5U);
    for (std::size_t i = 0; i < rows.size(); ++i) { EXPECT_EQ(rows[i].at("utc_ms").get<std::int64_t>(), kBase + static_cast<std::int64_t>(i) * hist::minute_ms); }
    EXPECT_EQ(rows[0].at("quality"), "GOOD");
    EXPECT_DOUBLE_EQ(rows[0].at("value").get<double>(), 412.3);
    EXPECT_EQ(rows[1].at("quality"), "GOOD");
    EXPECT_EQ(rows[2].at("quality"), "GOOD");
    EXPECT_DOUBLE_EQ(rows[2].at("value").get<double>(), 300.0);
    EXPECT_EQ(rows[3].at("quality"), "UNAVAILABLE");  // không có mẫu tốt
    EXPECT_TRUE(rows[3].at("value").is_null()) << "không được biến thành 0 hay GOOD";
    EXPECT_EQ(rows[4].at("quality"), "GOOD");
    ASSERT_TRUE(rows[4].at("value").is_number());
    EXPECT_DOUBLE_EQ(rows[4].at("value").get<double>(), 0.0);

    // Bộ đếm: phút liên tục -> GOOD (delta); phút đứt đoạn -> STALE và value null, không bao giờ thành 0/GOOD.
    const auto energy = body_of(env.call("GET", history_url(kBase, kBase + 10 * hist::minute_ms, 10, {}, "pv_energy"), tok));
    ASSERT_EQ(energy.at("rows").size(), 2U);
    EXPECT_EQ(energy.at("rows")[0].at("quality"), "GOOD");
    EXPECT_DOUBLE_EQ(energy.at("rows")[0].at("value").get<double>(), 60.0);
    EXPECT_EQ(energy.at("rows")[1].at("quality"), "STALE");
    EXPECT_TRUE(energy.at("rows")[1].at("value").is_null());

    // Cửa sổ thời gian lọc đúng, đầu và cuối đều bao gồm.
    const auto window = body_of(env.call("GET", history_url(kBase + hist::minute_ms, kBase + 2 * hist::minute_ms, 100), tok));
    EXPECT_EQ(window.at("rows").size(), 2U);
    EXPECT_TRUE(window.at("next_cursor").is_null());
    const auto empty = body_of(env.call("GET", history_url(kBase + 100 * hist::minute_ms, kBase + 200 * hist::minute_ms, 10), tok));
    EXPECT_EQ(empty.at("rows").size(), 0U);
    EXPECT_TRUE(empty.at("next_cursor").is_null());
}

// ----------------------------------------------------------------------------- 6. history: kiểm tra tham số và lỗi

TEST(WebOperationalRoutes, HistoryQueryValidationAndErrors) {
    Env env;
    const auto tok = env.token("viewer");
    const auto status = [&](const std::string& url) { return env.call("GET", url, tok).status; };
    const auto to = kBase + 10 * hist::minute_ms;
    EXPECT_EQ(status(history_url(kBase, to, 2)), 200);
    EXPECT_EQ(status(history_url(kBase, to, 0)), 400);
    EXPECT_EQ(status(history_url(kBase, to, 100)), 200);
    EXPECT_EQ(status(history_url(kBase, to, 101)), 400);
    EXPECT_EQ(status(history_url(to, kBase, 2)), 400);                  // from > to
    EXPECT_EQ(status(history_url(0, to, 2)), 400);                      // from phải >= 1
    EXPECT_EQ(status(history_url(kBase, to, 2, "garbage")), 400);       // cursor rác
    EXPECT_EQ(body_of(env.call("GET", history_url(kBase, to, 2, "garbage"), tok)).at("error"), "invalid_cursor");
    EXPECT_EQ(status(history_url(kBase, to, 2, "1:2:3")), 400);
    EXPECT_EQ(status(history_url(kBase, to, 2, "0:1")), 400);
    EXPECT_EQ(status(history_url(kBase, to, 2, std::to_string(to + hist::minute_ms) + ":1")), 400);  // cursor ngoài cửa sổ
    EXPECT_EQ(status(history_url(kBase, to, 2, std::string(65, '1'))), 400);
    EXPECT_EQ(status(history_url(kBase, to, 2, {}, "..")), 400);
    EXPECT_EQ(status(history_url(kBase, to, 2, {}, "a..b")), 400);
    EXPECT_EQ(status(history_url(kBase, to, 2, {}, "%2e%2e")), 400);
    EXPECT_EQ(status(history_url(kBase, to, 2, {}, "")), 400);
    const auto missing = env.call("GET", history_url(kBase, to, 2, {}, "no_such_series"), tok);
    EXPECT_EQ(missing.status, 404);
    EXPECT_EQ(body_of(missing).at("error"), "series_not_found");

    const std::string base = "/api/v1/history?";
    EXPECT_EQ(status("/api/v1/history"), 400);                                                   // không query
    EXPECT_EQ(status(base + "series=pv_active_power&from_utc_ms=1&to_utc_ms=2"), 400);           // thiếu limit
    EXPECT_EQ(status(base + "from_utc_ms=1&to_utc_ms=2&limit=1"), 400);                          // thiếu series
    EXPECT_EQ(status(base + "series=pv_active_power&series=pv_active_power&from_utc_ms=1800000000000&to_utc_ms=1800000600000&limit=1"), 400);  // lặp
    EXPECT_EQ(status(base + "series=pv_active_power&from_utc_ms=1800000000000&to_utc_ms=1800000600000&limit=1&extra=1"), 400);               // lạ
    EXPECT_EQ(status(base + "series=pv_active_power&from_utc_ms=abc&to_utc_ms=1800000600000&limit=1"), 400);
    EXPECT_EQ(status(base + "series=pv_active_power&from_utc_ms=-5&to_utc_ms=1800000600000&limit=1"), 400);
    EXPECT_EQ(status(base + "series=pv_active_power&from_utc_ms=1800000000000&to_utc_ms=1800000600000&limit=1&"), 400);  // phần rỗng
    EXPECT_EQ(env.call("POST", history_url(kBase, to, 2), env.token("admin")).status, 405);
    EXPECT_EQ(env.call("GET", history_url(kBase, to, 2)).status, 401);
}
#endif

// ----------------------------------------------------------------------------- 7. fail-closed và RBAC phiên hỗ trợ

TEST(WebOperationalRoutes, FailClosedWithoutProvidersAndSupportReadOnly) {
    Env env;
    env.make_stack(false);  // 4 provider = nullptr, mọi caller cũ vẫn dựng được WebStack như trước
    const auto admin = env.token("admin");
    for (const auto& url : kAllRoutes) { EXPECT_EQ(env.call("GET", url, admin).status, 503) << url; }
    const auto none = env.call("GET", "/api/v1/devices", admin);
    EXPECT_EQ(body_of(none).at("error"), "service_unavailable");
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", admin, Json{{"target", "pv-fleet"}, {"setpoint_kw", 1}}.dump()).status, 503);
    // Router cũ vẫn chạy y nguyên khi không có provider vận hành.
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", admin).status, 503);
    EXPECT_EQ(env.call("GET", "/api/v1/auth/accounts", admin).status, 200);

    env.make_stack(true);
    for (const auto& url : kAllRoutes) { EXPECT_EQ(env.call("GET", url).status, 401) << url << " không đăng nhập"; }
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", {}, "{}").status, 401);

    const auto support = env.support_token();
    for (const auto& url : kAllRoutes) {
        const auto vpn = env.call("GET", url, support, {}, AccessZone::vpn);
        const bool history = url.find("/history") != std::string::npos;
        const bool intent = url.find("/control/intents/") != std::string::npos;
        if (intent) { EXPECT_EQ(vpn.status, 404) << url << " (hợp lệ nhưng intent không tồn tại)"; }
        else if (history) {
#ifdef SBK_EDGE_WEB_HISTORY_TEST
            EXPECT_EQ(vpn.status, 200) << url << ": " << vpn.body;
#else
            EXPECT_EQ(vpn.status, 503) << url;
#endif
        } else { EXPECT_EQ(vpn.status, 200) << url << ": " << vpn.body; }
        EXPECT_EQ(env.call("GET", url, support).status, 403) << url << " ngoài VPN";
    }
    const std::string body = Json{{"target", "pv-fleet"}, {"setpoint_kw", 1}}.dump();
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", support, body, AccessZone::vpn).status, 403);
    EXPECT_EQ(env.call("POST", "/api/v1/control/intents", support, body).status, 403);
}

// ----------------------------------------------------------------------------- 8. truy cập đồng thời (TSan/ASan)

TEST(WebOperationalRoutes, ConcurrentReadsAndControlWritesAreRaceFree) {
    Env env;
    constexpr int kThreads = 6;
    constexpr int kIterations = 12;
    // Mỗi luồng một phiên riêng, đăng nhập cách nhau 2 giây ảo (bộ giới hạn đăng nhập) và bắt đầu đồng hồ ảo từ đúng mốc đó
    // (bộ giới hạn tốc độ theo phiên tính theo request.now).
    std::vector<std::string> tokens;
    std::vector<Clock::time_point> starts;
    for (int i = 0; i < kThreads; ++i) {
        static constexpr std::array<const char*, 3> writers{"operator", "op2", "op3"};
        static constexpr std::array<const char*, 3> readers{"viewer", "vw2", "vw3"};
        const std::string user = i % 2 == 0 ? writers[static_cast<std::size_t>(i / 2)] : readers[static_cast<std::size_t>(i / 2)];
        const auto at = Clock::now() + 60s + std::chrono::seconds(2 * i);
        const auto r = env.sessions->login(user, fixture().password.at(user), at);
        ASSERT_EQ(r.status, 200);
        tokens.push_back(r.token);
        starts.push_back(at);
    }
    std::atomic<int> failures{0};
    std::atomic<int> accepted{0};
    std::mutex note_mutex;
    std::string first_failure;
    const auto note = [&](const std::string& what, const WebHttpResponse& r) {
        ++failures;
        const std::lock_guard lock(note_mutex);
        if (first_failure.empty()) { first_failure = what + " -> " + std::to_string(r.status) + " " + r.body; }
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            auto clock = starts[static_cast<std::size_t>(t)];
            const bool can_write = t % 2 == 0;
            const auto call = [&](const std::string& method, const std::string& path, const std::string& body = {}) {
                WebHttpRequest req;
                req.method = method; req.path = path; req.token = tokens[static_cast<std::size_t>(t)]; req.body = body;
                clock = std::max(clock + 1s, Clock::now());
                req.now = clock; req.deadline = clock + 5s; req.now_utc = std::chrono::system_clock::now();
                return env.stack->handle_http(req);
            };
            for (int i = 0; i < kIterations; ++i) {
                if (const auto r = call("GET", "/api/v1/telemetry/snapshot"); r.status != 200) { note("telemetry", r); }
                if (const auto r = call("GET", "/api/v1/devices"); r.status != 200) { note("devices", r); }
#ifdef SBK_EDGE_WEB_HISTORY_TEST
                const auto page = call("GET", history_url(kBase, kBase + 10 * hist::minute_ms, 2));
                if (page.status != 200 || Json::parse(page.body).at("rows").size() != 2U) { note("history", page); }
#endif
                const auto submit = call("POST", "/api/v1/control/intents", Json{{"target", "pv-fleet"}, {"setpoint_kw", i}}.dump());
                if (can_write) {
                    if (submit.status != 200) { note("submit", submit); continue; }
                    ++accepted;
                    const auto id = Json::parse(submit.body).at("id").get<std::string>();
                    if (const auto r = call("GET", "/api/v1/control/intents/" + id); r.status != 200) { note("intent_get", r); }
                } else if (submit.status != 403) {
                    note("viewer_submit", submit);
                }
            }
        });
    }
    for (auto& thread : threads) { thread.join(); }
    EXPECT_EQ(failures.load(), 0) << first_failure;
    EXPECT_EQ(accepted.load(), kThreads / 2 * kIterations);
    EXPECT_GE(env.telemetry.calls.load(), kThreads * kIterations);
}

// ----------------------------------------------------------------------------- 9. không lộ chi tiết nội bộ

TEST(WebOperationalRoutes, ResponsesDoNotLeakInternalDetails) {
    Env env;
    const auto tok = env.token("admin");
    std::vector<WebHttpResponse> all;
    all.push_back(env.call("GET", "/api/v1/telemetry/snapshot", tok));
    all.push_back(env.call("GET", "/api/v1/devices", tok));
    all.push_back(env.call("GET", "/api/v1/history?series=x&from_utc_ms=1&to_utc_ms=2&limit=1", tok));
    all.push_back(env.call("POST", "/api/v1/control/intents", tok, "{bad"));
    all.push_back(env.call("GET", "/api/v1/control/intents/nope", tok));
    for (const auto& r : all) {
        for (const char* needle : {"sqlite", "SQLITE", "/tmp", "history.db", "Traceback", "exception"}) {
            EXPECT_EQ(r.body.find(needle), std::string::npos) << needle << " trong " << r.body;
        }
        EXPECT_EQ(r.content_type, "application/json");
    }
}

}  // namespace
}  // namespace sbk::edge::manager::web::test
