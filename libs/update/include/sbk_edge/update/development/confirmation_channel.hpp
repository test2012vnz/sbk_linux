#pragma once
#include <sbk_edge/update/backend.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::update::development {
inline constexpr std::size_t confirmation_frame_bytes = 4096;
inline constexpr std::uint64_t confirmation_max_sequence = 1000000;
enum class ConfirmationMethod { inspect, confirm };
// DTO/codec only. Authentication, admission and effects belong to the platform
// owner. Decoding these bytes never grants an operation or proves a receipt.
// Requests/admission/success remain v1. Only a not_applied inspect response uses
// v2; old v1 clients reject it instead of mistaking it for an available trial.
struct ConfirmationRequest {
    Identity session{}, boot{};
    std::uint64_t sequence{};
    ConfirmationMethod method{ConfirmationMethod::inspect};
    ClockPair issued;
    std::int64_t deadline_ms{}, suspend_ms{5};
    std::optional<TrialBinding> binding;
    Identity operation{};
};
struct ConfirmationResponse {
    Identity session{};
    std::uint64_t sequence{};
    ConfirmationMethod method{ConfirmationMethod::inspect};
    std::optional<BackendObservation> observation;
    std::optional<BackendAction> action;
};
[[nodiscard]] std::string encode_confirmation_request(const ConfirmationRequest&);
[[nodiscard]] std::optional<ConfirmationRequest> decode_confirmation_request(std::string_view) noexcept;
[[nodiscard]] std::string encode_confirmation_response(const ConfirmationResponse&);
[[nodiscard]] std::optional<ConfirmationResponse> decode_confirmation_response(std::string_view) noexcept;
}
