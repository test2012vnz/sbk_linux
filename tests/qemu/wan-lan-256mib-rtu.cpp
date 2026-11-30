#include <modbus.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace {
constexpr int unit = 1;
constexpr int read_holding = 3;
constexpr unsigned register_count = 2;

int integer_arg(const char* argument) {
    const auto* end = argument + std::strlen(argument);
    int value{};
    const auto result = std::from_chars(argument, end, value);
    if (result.ec != std::errc{} || result.ptr != end) { throw std::runtime_error("invalid numeric fixture argument"); }
    return value;
}

void require_setup(int result) {
    if (result < 0) { throw std::runtime_error(modbus_strerror(errno)); }
}
}

int main(int argc, char** argv) {
    if (argc != 4 || !std::string_view(argv[2]).starts_with("/dev/pts/")) { return 2; }
    try {
        const int master = integer_arg(argv[1]);
        const int port = integer_arg(argv[3]);
        if (!::isatty(master) || port < 0 || port > 1000) { throw std::runtime_error("invalid PTY fixture boundary"); }
        const auto close_client = [](modbus_t* context) {
            if (modbus_get_socket(context) >= 0) { modbus_close(context); }
            modbus_free(context);
        };
        std::unique_ptr<modbus_t, decltype(close_client)> client(modbus_new_rtu(argv[2], 9600, 'N', 8, 1), close_client);
        std::unique_ptr<modbus_t, decltype(&modbus_free)> server(modbus_new_rtu(argv[2], 9600, 'N', 8, 1), modbus_free);
        std::unique_ptr<modbus_mapping_t, decltype(&modbus_mapping_free)> mapping(
            modbus_mapping_new(0, 0, static_cast<int>(register_count), 0), modbus_mapping_free);
        if (!client || !server || !mapping) { throw std::runtime_error("libmodbus fixture allocation failed"); }

        const std::array expected{static_cast<std::uint16_t>(100 + port), static_cast<std::uint16_t>(200 + port)};
        mapping->tab_registers[0] = expected[0];
        mapping->tab_registers[1] = expected[1];
        require_setup(modbus_set_slave(client.get(), unit));
        require_setup(modbus_set_response_timeout(client.get(), 0, 250000));
        require_setup(modbus_set_byte_timeout(client.get(), 0, 0));
        require_setup(modbus_connect(client.get()));
        require_setup(modbus_set_slave(server.get(), unit));
        require_setup(modbus_set_socket(server.get(), master));
        require_setup(modbus_set_indication_timeout(server.get(), 0, 800000));

        auto simulator = std::async(std::launch::async, [&] {
            std::array<std::uint8_t, MODBUS_RTU_MAX_ADU_LENGTH> request{};
            for (unsigned round = 0; round != 3; ++round) {
                const int received = modbus_receive(server.get(), request.data());
                if (received != 8 || request[0] != unit || request[1] != read_holding ||
                    request[2] || request[3] || request[4] || request[5] != register_count) {
                    throw std::runtime_error("unexpected RTU holding register request");
                }
                if (round == 0) { require_setup(modbus_reply(server.get(), request.data(), received, mapping.get())); }
                if (round == 1) { require_setup(modbus_reply_exception(server.get(), request.data(), MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS)); }
                // Leave the last request unanswered to measure the client timeout.
            }
        });

        std::array<std::uint16_t, register_count> actual{};
        const auto read = [&] { return modbus_read_registers(client.get(), 0, static_cast<int>(actual.size()), actual.data()); };
        if (read() != static_cast<int>(expected.size()) || actual != expected) { throw std::runtime_error("RTU register read mismatch"); }
        if (read() != -1 || errno != EMBXILADD) { throw std::runtime_error("RTU expected illegal-address exception"); }
        if (read() != -1 || errno != ETIMEDOUT) { throw std::runtime_error("RTU expected no-response timeout"); }
        simulator.get();
        std::cout << "{\"registers\":[" << expected[0] << ',' << expected[1]
                  << "],\"exception_ok\":true,\"timeout_ok\":true}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
