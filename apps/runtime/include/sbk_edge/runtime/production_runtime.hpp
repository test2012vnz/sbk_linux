#pragma once

#include <sbk_edge/runtime/runtime_core.hpp>

namespace sbk::edge::runtime {

// Native, read-only Ethernet composition. This value only wires trusted
// factories and a retrying system epoch source into the shared RuntimeCore.
[[nodiscard]] RuntimeCoreDependencies production_runtime_dependencies(bool observe_uart = false);

}  // namespace sbk::edge::runtime
