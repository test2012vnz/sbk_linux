#pragma once

#include <sbk_edge/update/root_job_broker.hpp>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update::development {
struct PinnedRootBranchScope {
    RootBranchWriteScope scope;
    std::shared_ptr<const platform::linux::PinnedConfiguration> plan;
};
struct PinnedRootBranchPlan {
    storage::ConfigBranchForkPlan plan;
    std::shared_ptr<const platform::linux::PinnedConfiguration> input;
};

inline std::filesystem::path root_branch_path(const nlohmann::json& value) {
    const auto text = value.get<std::string>();
    const std::filesystem::path path(text);
    if (text.size() > 1024 || text.find('\0') != text.npos || !path.is_absolute() ||
        path == "/" || path.lexically_normal() != path) {
        throw std::runtime_error("root_branch_path");
    }
    return path;
}

template<class T>
T root_branch_number(const nlohmann::json& value) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > std::numeric_limits<T>::max()) {
        throw std::runtime_error("root_branch_number");
    }
    return value.get<T>();
}

inline PinnedRootBranchPlan read_root_branch_plan(const nlohmann::json& policy_path, const UpdateWindow& window) {
    const auto path = root_branch_path(policy_path);
    auto input = platform::linux::read_pinned_configuration({path.parent_path(), path.filename().string(), 0}, window);
    if (!input.configuration) { throw std::runtime_error("root_branch_plan"); }
    auto plan = storage::decode_config_branch_plan(input.configuration->bytes());
    if (!plan) { throw std::runtime_error("root_branch_plan"); }
    return {std::move(*plan), std::move(input.configuration)};
}

inline PinnedRootBranchScope read_root_branch_scope(const nlohmann::json& settings, const UpdateWindow& window) {
    auto plan = read_root_branch_plan(settings.at("plan_path"), window);

    const auto operation = settings.at("operation").get<std::string>();
    std::optional<RootBranchWrite> action;
    if (operation == "hold_source") { action = RootBranchWrite::hold_source; }
    if (operation == "prepare") { action = RootBranchWrite::prepare; }
    if (operation == "recover") { action = RootBranchWrite::recover; }
    if (operation == "release_source") { action = RootBranchWrite::release_source; }
    if (!action) { throw std::runtime_error("root_branch_operation"); }

    const auto& expected = settings.at("active_version");
    if (!expected.is_object() || expected.size() != 5) { throw std::runtime_error("root_branch_version"); }
    storage::ConfigVersion version{expected.at("store_id").get<std::string>(), expected.at("binding_id").get<std::string>(),
        expected.at("config_epoch").get<std::string>(), root_branch_number<std::uint64_t>(expected.at("revision")),
        expected.at("generation_id").get<std::string>()};
    return {{*action, std::move(plan.plan), settings.at("operation_id").get<std::string>(),
        settings.at("trace_id").get<std::string>(), settings.at("actor_id").get<std::string>(),
        settings.at("registry_id").get<std::string>(), settings.at("reset_epoch").get<std::string>(),
        settings.at("active_branch_id").get<std::string>(), root_branch_number<std::uint64_t>(settings.at("reset_generation")),
        root_branch_number<std::uint64_t>(settings.at("registry_revision")), std::move(version)}, std::move(plan.input)};
}
} // namespace sbk::edge::update::development
