#pragma once
#include <sbk_edge/update/development/manager_catalog.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstdint>
nlohmann::json manager_catalog_report(const sbk::edge::update::development::CatalogReadResult&, std::uint64_t,
    sbk::edge::update::development::CatalogRequirements);
int catalog_main(const char* endpoint, const char* keys, const char* hardware, bool require_archive = false, bool require_time_policy = false);
