find_package(Threads REQUIRED)
add_library(sbk_edge_config_owner STATIC config_owner.cpp config_apply_state.cpp factory_reset.cpp config_catalog.cpp config_branch_prepare.cpp config_branch_files.cpp config_branch_startup.cpp)
add_library(sbk::edge::config_owner ALIAS sbk_edge_config_owner)
target_include_directories(sbk_edge_config_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_config_owner PUBLIC sbk::edge::config sbk::edge::storage
  PRIVATE sbk_edge_build_options Threads::Threads OpenSSL::Crypto)

add_library(sbk_edge_config_branch_bootstrap STATIC linux_config_branch_bootstrap.cpp)
add_library(sbk::edge::config_branch_bootstrap ALIAS sbk_edge_config_branch_bootstrap)
target_link_libraries(sbk_edge_config_branch_bootstrap PUBLIC sbk::edge::config_owner sbk::edge::linux_boot
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_ipc_adapter STATIC config_ipc_adapter.cpp)
add_library(sbk::edge::config_ipc_adapter ALIAS sbk_edge_config_ipc_adapter)
target_link_libraries(sbk_edge_config_ipc_adapter PUBLIC sbk::edge::config_owner sbk::edge::manager_config_transport
  PRIVATE sbk_edge_build_options OpenSSL::Crypto)

add_library(sbk_edge_config_branch_ipc STATIC config_branch_ipc.cpp)
add_library(sbk::edge::config_branch_ipc ALIAS sbk_edge_config_branch_ipc)
target_link_libraries(sbk_edge_config_branch_ipc PUBLIC sbk::edge::config_owner sbk::edge::manager_config_transport
  PRIVATE sbk_edge_build_options OpenSSL::Crypto)

add_library(sbk_edge_polling_owner STATIC polling_owner.cpp)
add_library(sbk::edge::polling_owner ALIAS sbk_edge_polling_owner)
target_include_directories(sbk_edge_polling_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_polling_owner PUBLIC sbk::edge::polling_config sbk::edge::storage sbk::edge::manager_config_transport sbk::edge::config_owner
  PRIVATE sbk_edge_build_options Threads::Threads OpenSSL::Crypto)

add_library(sbk_edge_config_catalog_ipc STATIC config_catalog_ipc.cpp)
add_library(sbk::edge::config_catalog_ipc ALIAS sbk_edge_config_catalog_ipc)
target_link_libraries(sbk_edge_config_catalog_ipc PUBLIC sbk::edge::config_owner sbk::edge::polling_owner sbk::edge::time_owner
  PRIVATE sbk_edge_build_options)

add_library(sbk_edge_archive_catalog_ipc STATIC archive_catalog_ipc.cpp)
add_library(sbk::edge::archive_catalog_ipc ALIAS sbk_edge_archive_catalog_ipc)
target_include_directories(sbk_edge_archive_catalog_ipc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_archive_catalog_ipc PUBLIC sbk::edge::manager_config_transport PRIVATE sbk_edge_build_options)

add_library(sbk_edge_time_policy_store STATIC time_policy_store.cpp)
add_library(sbk::edge::time_policy_store ALIAS sbk_edge_time_policy_store)
target_include_directories(sbk_edge_time_policy_store PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_time_policy_store PUBLIC sbk::edge::time_config sbk::edge::storage
  PRIVATE sbk_edge_build_options)

add_library(sbk_edge_time_owner STATIC time_owner.cpp)
add_library(sbk::edge::time_owner ALIAS sbk_edge_time_owner)
target_include_directories(sbk_edge_time_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_time_owner PUBLIC sbk::edge::time_policy_store sbk::edge::config_owner
  PRIVATE sbk_edge_build_options sbk::edge::platform_linux Threads::Threads)
