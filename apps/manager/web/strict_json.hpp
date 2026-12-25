#pragma once
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::manager::web::detail {
class WebJsonError final : public std::invalid_argument {
public:
    WebJsonError() : std::invalid_argument("web_json_invalid") {}
};

// Reject ambiguous objects and excessive nesting before semantic validation.
inline nlohmann::json parse_web_json(std::string_view input) {
    using Json = nlohmann::json;
    std::vector<std::set<std::string>> objects;
    try {
        return Json::parse(input, [&](int depth, Json::parse_event_t event, Json& value) {
            if (depth > 16) { throw WebJsonError(); }
            if (event == Json::parse_event_t::object_start) { objects.emplace_back(); }
            else if (event == Json::parse_event_t::object_end) { objects.pop_back(); }
            else if (event == Json::parse_event_t::key && !objects.back().insert(value.get<std::string>()).second) {
                throw WebJsonError();
            }
            return true;
        });
    } catch (const Json::exception&) { throw WebJsonError(); }
}
}  // namespace sbk::edge::manager::web::detail
