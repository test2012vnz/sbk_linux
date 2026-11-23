#pragma once

#include <sbk_edge/runtime/runtime_core.hpp>

namespace sbk::edge::runtime::detail {

// Internal CLI policy: successful cleanup does not imply successful runtime.
[[nodiscard]] inline int lab_output_failure_exit(int previous_exit, bool runtime_started,
                                                bool cleaned, const RuntimeDiagnostics& diagnostics) noexcept {
    return previous_exit == 7 || !cleaned || !diagnostics.cleanup_complete || diagnostics.cleanup_failure ||
        (runtime_started && diagnostics.lifecycle == domain::RuntimeLifecycle::failed) ? 7 : 8;
}

}  // namespace sbk::edge::runtime::detail
