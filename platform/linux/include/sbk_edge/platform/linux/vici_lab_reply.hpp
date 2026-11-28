#pragma once

#include <nlohmann/json.hpp>

#include <vector>

namespace sbk::edge::platform::linux_net {

struct ViciLabReply {
    nlohmann::json response;
    std::vector<nlohmann::json> events;
};

}  // namespace sbk::edge::platform::linux_net
