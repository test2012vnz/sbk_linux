find_package(Threads REQUIRED)
add_library(sbk_edge_config_owner STATIC config_owner.cpp config_apply_state.cpp factory_reset.cpp)
add_library(sbk::edge::config_owner ALIAS sbk_edge_config_owner)
target_include_directories(sbk_edge_config_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_config_owner PUBLIC sbk::edge::config sbk::edge::storage
  PRIVATE sbk_edge_build_options Threads::Threads OpenSSL::Crypto)

add_library(sbk_edge_config_ipc_adapter STATIC config_ipc_adapter.cpp)
add_library(sbk::edge::config_ipc_adapter ALIAS sbk_edge_config_ipc_adapter)
target_link_libraries(sbk_edge_config_ipc_adapter PUBLIC sbk::edge::config_owner sbk::edge::manager_config_transport
  PRIVATE sbk_edge_build_options OpenSSL::Crypto)

add_library(sbk_edge_polling_owner STATIC polling_owner.cpp)
add_library(sbk::edge::polling_owner ALIAS sbk_edge_polling_owner)
target_include_directories(sbk_edge_polling_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_polling_owner PUBLIC sbk::edge::polling_config sbk::edge::storage sbk::edge::manager_config_transport sbk::edge::config_owner
  PRIVATE sbk_edge_build_options Threads::Threads OpenSSL::Crypto)
