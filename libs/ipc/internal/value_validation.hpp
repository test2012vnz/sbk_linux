#pragma once
#include <sbk_edge/ipc/types.hpp>
#include <algorithm>
#include <string_view>

namespace sbk::edge::ipc::detail {
template<class T> bool nonzero(const T& bytes) {
    return std::any_of(bytes.begin(), bytes.end(), [](auto value) { return value != 0; });
}
inline bool build_id(std::string_view value) {
    return !value.empty() && value.size() <= limits::text_id && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}
inline bool view_valid(const ViewIdentity& view) { return nonzero(view.epoch) && view.generation != 0; }
}  // namespace sbk::edge::ipc::detail
