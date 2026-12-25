add_library(sbk_edge_control STATIC
  src/site_power.cpp src/command_arbitration.cpp src/anti_export.cpp src/solar_ceiling.cpp src/tou_schedule.cpp
  src/bess_dispatch.cpp src/grid_limit_owner.cpp src/site_policy_owner.cpp src/reactive_pq.cpp)
add_library(sbk::edge::control ALIAS sbk_edge_control)
target_include_directories(sbk_edge_control PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(sbk_edge_control PUBLIC cxx_std_20)
target_link_libraries(sbk_edge_control PUBLIC sbk::edge::domain PRIVATE sbk_edge_build_options)
