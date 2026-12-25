#pragma once

namespace sbk::edge::manager::production_wan {

int run_config_owner(int argc, char** argv, bool horus_bench);

} // namespace sbk::edge::manager::production_wan

namespace sbk::edge::manager {

int run_mx05_production(const char* config_path);
int run_op03_production(const char* config_path);

} // namespace sbk::edge::manager
