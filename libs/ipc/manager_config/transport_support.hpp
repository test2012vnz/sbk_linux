#pragma once
#include "../transport/common.hpp"
#include "encode_frame.hpp"

namespace sbk::edge::ipc::manager_config::support {
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;
struct Frame {
    std::optional<transport::Credit> credit;
    std::unique_ptr<char[]> bytes;
    std::optional<CodecError> error;
    std::size_t size{};
    Frame(const Message& message, Limits limits, bool control = false) {
        struct Allocation { Frame& frame; bool control; } allocation{*this, control};
        const auto result = encoding::encode_frame(message, message.header.kind, limits, &allocation,
            [](void* context, std::size_t count) -> std::span<char> {
                auto& state = *static_cast<Allocation*>(context);
                state.frame.credit.emplace(transport::process_budget(), count, state.control);
                if (!*state.frame.credit) { return {}; }
                state.frame.bytes = std::make_unique<char[]>(count);
                return {state.frame.bytes.get(), count};
            });
        if (result.value) { size = *result.value; }
        else { bytes.reset(); credit.reset(); error = result.error; }
    }
    [[nodiscard]] std::optional<zmq::message_t> take_message() noexcept {
        if (!bytes || !credit || !*credit) { return std::nullopt; }
        auto message = transport::make_budgeted_message(std::move(*credit), std::move(bytes));
        credit.reset(); size = 0;
        return message;
    }
};
inline bool fresh(const Header& h, const transport::Clock& clock, std::int64_t now) {
    return h.host_boot == clock.boot() && h.clock == clock.identity() &&
        !check_deadline(h.sampled_ns, *h.deadline_ns, now) && *h.deadline_ns - now > limits::age_guard_ns;
}
inline std::string_view view(const zmq::message_t& frame) {
    return {static_cast<const char*>(frame.data()), frame.size()};
}
inline bool selected(const HelloReply& hello, std::string_view feature) {
    return std::find(hello.features.begin(), hello.features.end(), feature) != hello.features.end();
}
}
