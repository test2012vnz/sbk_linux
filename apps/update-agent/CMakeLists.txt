# RL07 / Chặng 2B: cầu nối OtaJobService với Runtime qua AF_UNIX/SOCK_SEQPACKET (wire protocol seqpacket-lab-v1).
add_library(sbk_edge_runtime_maintenance_client STATIC runtime_maintenance_client.cpp)
add_library(sbk::edge::runtime_maintenance_client ALIAS sbk_edge_runtime_maintenance_client)
target_include_directories(sbk_edge_runtime_maintenance_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_runtime_maintenance_client PUBLIC sbk::edge::update_state
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_library(sbk_edge_ota_update_coordinator STATIC ota_update_coordinator.cpp)
add_library(sbk::edge::ota_update_coordinator ALIAS sbk_edge_ota_update_coordinator)
target_include_directories(sbk_edge_ota_update_coordinator PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_ota_update_coordinator PUBLIC sbk::edge::update_state sbk::edge::runtime_maintenance_client
  PRIVATE sbk_edge_build_options)
add_library(sbk_edge_root_job_records STATIC root_job_records.cpp)
if(SBK_EDGE_ENABLE_OTA_TRANSFER OR (SBK_EDGE_ENABLE_HORUS_OTA_BENCH AND SBK_EDGE_ENABLE_MANAGER_WEB))
  add_library(sbk_edge_ota_ingress STATIC ota_ingress.cpp)
  target_include_directories(sbk_edge_ota_ingress PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_ota_ingress PUBLIC sbk::edge::update_staging PRIVATE sbk_edge_build_options)
endif()
if(SBK_EDGE_ENABLE_OTA_TRANSFER)
  find_package(CURL 7.85 REQUIRED)
  add_executable(sbk-edge-ota-transfer ota_transfer_main.cpp)
  target_link_libraries(sbk-edge-ota-transfer PRIVATE sbk_edge_build_options sbk_edge_ota_ingress CURL::libcurl)
  install(TARGETS sbk-edge-ota-transfer RUNTIME DESTINATION bin COMPONENT UpdateDevelopment)
endif()
add_library(sbk::edge::root_job_records ALIAS sbk_edge_root_job_records)
target_include_directories(sbk_edge_root_job_records PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_root_job_records PUBLIC sbk::edge::storage
  PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_branch_publication STATIC config_branch_publication.cpp config_branch_job.cpp)
add_library(sbk::edge::config_branch_publication ALIAS sbk_edge_config_branch_publication)
target_include_directories(sbk_edge_config_branch_publication PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_config_branch_publication PUBLIC sbk::edge::storage PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_branch_activation STATIC config_branch_activation.cpp config_branch_abandonment.cpp)
add_library(sbk::edge::config_branch_activation ALIAS sbk_edge_config_branch_activation)
target_link_libraries(sbk_edge_config_branch_activation PUBLIC sbk::edge::config_branch_publication sbk::edge::root_job_records sbk::edge::manager_config_transport sbk::edge::update_state
  PRIVATE sbk_edge_build_options OpenSSL::Crypto)

find_package(Threads REQUIRED)
add_library(sbk_edge_root_job_broker STATIC root_job_broker.cpp horus_root_install.cpp)
add_library(sbk::edge::root_job_broker ALIAS sbk_edge_root_job_broker)
target_link_libraries(sbk_edge_root_job_broker PUBLIC sbk::edge::root_job_records sbk::edge::config_branch_publication
  sbk::edge::linux_boot PRIVATE sbk_edge_build_options OpenSSL::Crypto Threads::Threads nlohmann_json::nlohmann_json)
target_link_libraries(sbk_edge_config_branch_activation PUBLIC sbk::edge::root_job_broker)

if(SBK_EDGE_BUILD_VARIANT STREQUAL "development" OR SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION)
  add_library(sbk_edge_installed_bootstrap STATIC installed_bootstrap.cpp)
  add_library(sbk::edge::installed_bootstrap ALIAS sbk_edge_installed_bootstrap)
  target_include_directories(sbk_edge_installed_bootstrap PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_installed_bootstrap PUBLIC sbk::edge::update_release sbk::edge::release_files
    sbk::edge::config sbk::edge::storage PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
endif()

if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")
  add_library(sbk_edge_update_manager_catalog STATIC manager_catalog.cpp)
  add_library(sbk::edge::update_manager_catalog ALIAS sbk_edge_update_manager_catalog)
  target_include_directories(sbk_edge_update_manager_catalog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_update_manager_catalog PUBLIC sbk::edge::manager_config_transport PRIVATE sbk_edge_build_options)
  add_library(sbk_edge_update_source_catalog STATIC source_catalog.cpp installed_catalog.cpp)
  add_library(sbk::edge::update_source_catalog ALIAS sbk_edge_update_source_catalog)
  target_include_directories(sbk_edge_update_source_catalog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_update_source_catalog PUBLIC sbk::edge::update_manager_catalog sbk::edge::update_file_backend sbk::edge::installed_bootstrap
    sbk::edge::update_release sbk::edge::config sbk::edge::release_files sbk::edge::storage
    PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
  add_library(sbk_edge_horus_root_pipeline STATIC horus_root_pipeline.cpp horus_branch_abandonment.cpp horus_recovery_identity.cpp)
  add_library(sbk::edge::horus_root_pipeline ALIAS sbk_edge_horus_root_pipeline)
  target_link_libraries(sbk_edge_horus_root_pipeline PUBLIC sbk::edge::update_source_catalog sbk::edge::root_job_broker
    sbk::edge::update_service_health sbk::edge::config_branch_activation
    PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json)
  option(SBK_EDGE_ENABLE_HORUS_OTA_BENCH "Build the Horus R1 eMMC OTA bench owners" OFF)
  if(SBK_EDGE_ENABLE_HORUS_OTA_BENCH)
    add_executable(sbk-edge-horus-root horus_root_main.cpp)
    set(SBK_EDGE_HORUS_RECOVERY_KEY_SHA256 "" CACHE STRING "SHA-256 of the trusted Horus recovery public PEM")
    if(SBK_EDGE_HORUS_RECOVERY_KEY_SHA256)
      string(LENGTH "${SBK_EDGE_HORUS_RECOVERY_KEY_SHA256}" recovery_key_hash_size)
      if(NOT recovery_key_hash_size EQUAL 64 OR NOT SBK_EDGE_HORUS_RECOVERY_KEY_SHA256 MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "Horus recovery requires a lowercase SHA-256 public key pin")
      endif()
      target_compile_definitions(sbk-edge-horus-root PRIVATE
        SBK_EDGE_HORUS_RECOVERY_KEY_SHA256="${SBK_EDGE_HORUS_RECOVERY_KEY_SHA256}")
    endif()
    target_include_directories(sbk-edge-horus-root PRIVATE "${PROJECT_SOURCE_DIR}/tests/lab" "${PROJECT_SOURCE_DIR}/tools/ota")
    target_compile_options(sbk-edge-horus-root PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(sbk-edge-horus-root PRIVATE -Wl,--gc-sections)
    target_link_libraries(sbk-edge-horus-root PRIVATE sbk_edge_build_options sbk::edge::horus_root_pipeline
      sbk::edge::config_branch_bootstrap sbk::edge::platform_linux nlohmann_json::nlohmann_json)
    install(TARGETS sbk-edge-horus-root RUNTIME DESTINATION libexec/sbk-edge COMPONENT HorusOtaBench)
    install(PROGRAMS "${PROJECT_SOURCE_DIR}/packaging/service/sbk-edge-supervisor.py"
      "${PROJECT_SOURCE_DIR}/packaging/service/sbk-edge-provision.py"
      "${PROJECT_SOURCE_DIR}/packaging/service/sbk-horus-ota-provision.py"
      DESTINATION libexec/sbk-edge COMPONENT HorusOtaBench)
    set(horus_units "${PROJECT_SOURCE_DIR}/packaging/buildroot/board/horus-r1-ota-bench/overlay/etc/systemd/system")
    install(FILES "${horus_units}/sbk-horus-ota-root.service" "${horus_units}/sbk-horus-ota-supervisor.service"
      "${horus_units}/sbk-horus-ota-retry.service" "${horus_units}/sbk-horus-ota-provision.service"
      "${horus_units}/sbk-horus-ota-meter.service"
      DESTINATION lib/systemd/system COMPONENT HorusOtaBench)
    install(FILES "${horus_units}/horus-boot-health.service.d/10-ota-bench.conf"
      DESTINATION lib/systemd/system/horus-boot-health.service.d COMPONENT HorusOtaBench)
  endif()
  add_executable(sbk-edge-ota-reader-sandbox reader_sandbox.cpp)
  # Child exec launcher must honor its 96MiB address cap without ASan shadow VM.
  target_compile_options(sbk-edge-ota-reader-sandbox PRIVATE -Wall -Wextra -Wpedantic -Werror)
  install(TARGETS sbk-edge-ota-reader-sandbox RUNTIME DESTINATION libexec/sbk-edge COMPONENT UpdateDevelopment)
  if(SBK_EDGE_ENABLE_HORUS_OTA_BENCH)
    install(TARGETS sbk-edge-ota-reader-sandbox RUNTIME DESTINATION libexec/sbk-edge COMPONENT HorusOtaBench)
  endif()
  add_executable(sbk-edge-update-lab lab_main.cpp catalog_main.cpp)
  target_link_libraries(sbk-edge-update-lab PRIVATE sbk_edge_build_options sbk::edge::update_file_backend
    sbk::edge::platform_linux sbk::edge::confirmation_backend sbk::edge::config sbk::edge::update_manager_catalog sbk::edge::update_source_catalog nlohmann_json::nlohmann_json)
  install(TARGETS sbk-edge-update-lab RUNTIME DESTINATION bin COMPONENT UpdateDevelopment)
  # RL07 / Chặng 4C: tiến trình lab nối OtaJobService + SeqpacketMaintenanceClient + ConfirmationOwner (FileTrialBackend).
  add_executable(sbk-edge-ota-coordinator-lab ota_coordinator_lab_main.cpp)
  target_link_libraries(sbk-edge-ota-coordinator-lab PRIVATE sbk_edge_build_options sbk::edge::ota_update_coordinator
    sbk::edge::runtime_maintenance_client sbk::edge::update_file_backend sbk::edge::platform_linux nlohmann_json::nlohmann_json)
  install(TARGETS sbk-edge-ota-coordinator-lab RUNTIME DESTINATION bin COMPONENT UpdateDevelopment)
endif()
