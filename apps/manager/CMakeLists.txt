find_package(Threads REQUIRED)
if(SBK_EDGE_ENABLE_MX05_LAB OR SBK_EDGE_ENABLE_MX05_PRODUCTION)
  include("${PROJECT_SOURCE_DIR}/libs/observability/alarm_lifecycle.cmake")
  add_library(sbk_edge_mx05_alarm_service STATIC observability/mx05_alarm_service.cpp observability/mx05_alarm_ipc.cpp
    observability/mx05_alarm_store.cpp)
  target_include_directories(sbk_edge_mx05_alarm_service PUBLIC observability/include)
  target_link_libraries(sbk_edge_mx05_alarm_service PUBLIC sbk_edge_alarm_lifecycle sbk::edge::northbound sbk::edge::manager_config_transport
    PRIVATE sbk_edge_build_options sbk::edge::sqlite_archive sbk::edge::ipc_transport Threads::Threads)
endif()
option(SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY "Build the opt-in Manager event journal lab" OFF)
if(SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY)
  add_subdirectory(observability)
endif()
add_library(sbk_edge_config_owner STATIC config_owner.cpp config_apply_state.cpp factory_reset.cpp config_catalog.cpp config_branch_prepare.cpp config_branch_files.cpp config_branch_startup.cpp)
add_library(sbk::edge::config_owner ALIAS sbk_edge_config_owner)
target_sources(sbk_edge_config_owner PRIVATE config_backup_restore.cpp)
target_include_directories(sbk_edge_config_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_config_owner PUBLIC sbk::edge::config sbk::edge::storage
  PRIVATE sbk_edge_build_options Threads::Threads OpenSSL::Crypto nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_backup_transport STATIC config_backup_transport.cpp)
target_include_directories(sbk_edge_config_backup_transport PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_config_backup_transport PUBLIC sbk::edge::config sbk::edge::storage
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_backup_server STATIC config_backup_server.cpp)
target_link_libraries(sbk_edge_config_backup_server PUBLIC sbk::edge::config_owner sbk_edge_config_backup_transport
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads)

add_library(sbk_edge_config_branch_bootstrap STATIC linux_config_branch_bootstrap.cpp)
add_library(sbk::edge::config_branch_bootstrap ALIAS sbk_edge_config_branch_bootstrap)
target_link_libraries(sbk_edge_config_branch_bootstrap PUBLIC sbk::edge::config_owner sbk::edge::linux_boot
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_branch_broker STATIC config_branch_broker.cpp)
add_library(sbk::edge::config_branch_broker ALIAS sbk_edge_config_branch_broker)
target_link_libraries(sbk_edge_config_branch_broker PUBLIC sbk::edge::config_owner sbk::edge::root_job_broker
  PRIVATE sbk_edge_build_options)

add_library(sbk_edge_config_ipc_adapter STATIC config_ipc_adapter.cpp wan_workflow.cpp)
add_library(sbk::edge::config_ipc_adapter ALIAS sbk_edge_config_ipc_adapter)
target_link_libraries(sbk_edge_config_ipc_adapter PUBLIC sbk::edge::config_owner sbk::edge::manager_config_transport
  PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json Threads::Threads)

if(SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION)
  add_executable(sbk-edge-manager-config production_config_main.cpp)
  target_link_libraries(sbk-edge-manager-config PRIVATE sbk_edge_build_options sbk::edge::config_ipc_adapter
    sbk::edge::config_branch_bootstrap sbk::edge::root_job_broker sbk::edge::installed_bootstrap
    sbk::edge::platform_linux nlohmann_json::nlohmann_json)
  if(SBK_EDGE_ENABLE_MX05_PRODUCTION)
    target_sources(sbk-edge-manager-config PRIVATE observability/mx05_production.cpp)
    target_compile_definitions(sbk-edge-manager-config PRIVATE SBK_EDGE_ENABLE_MX05_PRODUCTION)
    target_link_libraries(sbk-edge-manager-config PRIVATE sbk_edge_mx05_alarm_service)
  endif()
  if(SBK_EDGE_ENABLE_OP03_PRODUCTION)
    target_sources(sbk-edge-manager-config PRIVATE production_op03.cpp)
    target_compile_definitions(sbk-edge-manager-config PRIVATE SBK_EDGE_ENABLE_OP03_PRODUCTION)
    target_link_libraries(sbk-edge-manager-config PRIVATE sbk_edge_config_backup_server)
    if(SBK_EDGE_ENABLE_OP03_FAULT_FIXTURE)
      target_include_directories(sbk-edge-manager-config PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit")
      target_compile_definitions(sbk-edge-manager-config PRIVATE SBK_EDGE_ENABLE_OP03_FAULT_FIXTURE)
    endif()
  endif()
  if(SBK_EDGE_BUILD_VARIANT STREQUAL "production")
    install(TARGETS sbk-edge-manager-config RUNTIME DESTINATION bin COMPONENT ProductionConfigOwner)
  endif()
endif()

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

add_library(sbk_edge_credential_owner STATIC credential_owner.cpp)
add_library(sbk::edge::credential_owner ALIAS sbk_edge_credential_owner)
target_include_directories(sbk_edge_credential_owner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_credential_owner PUBLIC sbk::edge::vpn sbk::edge::config_owner sbk::edge::manager_config_transport
  PRIVATE sbk_edge_build_options OpenSSL::Crypto Threads::Threads)

add_library(sbk_edge_web_auth STATIC web/session_authority.cpp web/secure_input.cpp web/tls_credential_check.cpp)
add_library(sbk::edge::web_auth ALIAS sbk_edge_web_auth)
target_include_directories(sbk_edge_web_auth PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/web/include")
target_link_libraries(sbk_edge_web_auth PUBLIC sbk::edge::platform_linux
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads)

# Chặng 3B: router HTTP API độc lập Drogon (OP04/MX10/OP06-MX01/RL07). Luôn build để test trên mọi preset Linux.
add_library(sbk_edge_web_api_router STATIC web/api_router.cpp web/spa_assets.cpp web/web_stack.cpp)
add_library(sbk::edge::web_api_router ALIAS sbk_edge_web_api_router)
target_include_directories(sbk_edge_web_api_router PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/web/include"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/web")
target_link_libraries(sbk_edge_web_api_router PUBLIC sbk::edge::web_auth sbk::edge::commissioning sbk::edge::update_state
  sbk::edge::platform_linux
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads)

# Chặng 4B: adapter HistoryQueryProvider thật trên HistoryStore (OP01). Tách target riêng vì sbk_edge_history chỉ tồn tại khi
# SBK_EDGE_ENABLE_HISTORY_STORAGE=ON; không có thì router vẫn build và route history trả 503.
if(TARGET sbk_edge_history)
  add_library(sbk_edge_web_history_adapter STATIC web/history_query_adapter.cpp)
  add_library(sbk::edge::web_history_adapter ALIAS sbk_edge_web_history_adapter)
  target_include_directories(sbk_edge_web_history_adapter PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/web/include")
  target_link_libraries(sbk_edge_web_history_adapter PUBLIC sbk_edge_history PRIVATE sbk_edge_build_options)
endif()
