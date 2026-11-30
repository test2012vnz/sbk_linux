#pragma once

#include <string>

namespace sbk::edge::domain {

enum class DiagnosticCode {
    input_io_error,
    input_too_large,
    input_too_complex,
    malformed_json,
    duplicate_json_key,
    unsupported_schema_version,
    schema_violation,
    duplicate_resource_id,
    duplicate_resource_selector,
    noncanonical_device_path,
    unsupported_adapter,
    invalid_adapter_binding,
    invalid_capability,
    hardware_capacity_exceeded
};

[[nodiscard]] constexpr const char* diagnostic_code_name(DiagnosticCode code) noexcept {
    switch (code) {
        case DiagnosticCode::input_io_error: return "input_io_error";
        case DiagnosticCode::input_too_large: return "input_too_large";
        case DiagnosticCode::input_too_complex: return "input_too_complex";
        case DiagnosticCode::malformed_json: return "malformed_json";
        case DiagnosticCode::duplicate_json_key: return "duplicate_json_key";
        case DiagnosticCode::unsupported_schema_version: return "unsupported_schema_version";
        case DiagnosticCode::schema_violation: return "schema_violation";
        case DiagnosticCode::duplicate_resource_id: return "duplicate_resource_id";
        case DiagnosticCode::duplicate_resource_selector: return "duplicate_resource_selector";
        case DiagnosticCode::noncanonical_device_path: return "noncanonical_device_path";
        case DiagnosticCode::unsupported_adapter: return "unsupported_adapter";
        case DiagnosticCode::invalid_adapter_binding: return "invalid_adapter_binding";
        case DiagnosticCode::invalid_capability: return "invalid_capability";
        case DiagnosticCode::hardware_capacity_exceeded: return "hardware_capacity_exceeded";
    }
    return "unknown";
}

struct Diagnostic {
    DiagnosticCode code{};
    std::string path;
    std::string message;
};

}  // namespace sbk::edge::domain
