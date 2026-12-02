#include <sbk_edge/update/development/service_health.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <time.h>
namespace {
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    for (const auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
}
// Read-only development probe; cannot enroll a job or execute Backend actions.
int main(int argc, char** argv) {
    using namespace sbk::edge;
    try {
        if (argc != 2) { return 2; }
        const auto file = platform::read_regular_file(argv[1], 16 * 1024);
        if (!file.successful()) { return 2; }
        const auto context = update::development::service_context(file.bytes);
        if (!context) { return 3; }
        update::TrialBinding binding{{1}, {2}, {3}, context->hardware, context->config, context->data, 1, "lab"};
        timespec mono{}, boot{};
        if (::clock_gettime(CLOCK_MONOTONIC, &mono) || ::clock_gettime(CLOCK_BOOTTIME, &boot)) { return 4; }
        update::development::ServiceHealthAdapter adapter(binding, {});
        const auto report = adapter.capture(file.bytes, {mono.tv_sec * 1000 + mono.tv_nsec / 1000000, boot.tv_sec * 1000 + boot.tv_nsec / 1000000});
        std::cout << nlohmann::json{{"state", static_cast<int>(report.state)}, {"sampled_ms", report.proof ? report.proof->sampled_ms : 0},
            {"hardware", hex(context->hardware)}, {"config", hex(context->config)}, {"data", hex(context->data)}}.dump() << '\n';
        return std::cout ? 0 : 5;
    } catch (const std::exception&) { return 6; }
}
