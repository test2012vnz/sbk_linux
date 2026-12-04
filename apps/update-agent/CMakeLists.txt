add_library(sbk_edge_root_job_records STATIC root_job_records.cpp)
add_library(sbk::edge::root_job_records ALIAS sbk_edge_root_job_records)
target_include_directories(sbk_edge_root_job_records PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_root_job_records PUBLIC sbk::edge::storage
  PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_branch_publication STATIC config_branch_publication.cpp config_branch_job.cpp)
add_library(sbk::edge::config_branch_publication ALIAS sbk_edge_config_branch_publication)
target_include_directories(sbk_edge_config_branch_publication PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_config_branch_publication PUBLIC sbk::edge::storage PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json)

add_library(sbk_edge_config_branch_activation STATIC config_branch_activation.cpp)
add_library(sbk::edge::config_branch_activation ALIAS sbk_edge_config_branch_activation)
target_link_libraries(sbk_edge_config_branch_activation PUBLIC sbk::edge::config_branch_publication sbk::edge::manager_config_transport sbk::edge::update_state
  PRIVATE sbk_edge_build_options OpenSSL::Crypto)

if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")
  add_library(sbk_edge_update_manager_catalog STATIC manager_catalog.cpp)
  add_library(sbk::edge::update_manager_catalog ALIAS sbk_edge_update_manager_catalog)
  target_include_directories(sbk_edge_update_manager_catalog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_update_manager_catalog PUBLIC sbk::edge::manager_config_transport PRIVATE sbk_edge_build_options)
  add_library(sbk_edge_update_source_catalog STATIC source_catalog.cpp installed_catalog.cpp)
  add_library(sbk::edge::update_source_catalog ALIAS sbk_edge_update_source_catalog)
  target_include_directories(sbk_edge_update_source_catalog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_update_source_catalog PUBLIC sbk::edge::update_manager_catalog sbk::edge::update_file_backend
    sbk::edge::update_release sbk::edge::config sbk::edge::release_files PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
  add_executable(sbk-edge-ota-reader-sandbox reader_sandbox.cpp)
  # Child exec launcher must honor its 96MiB address cap without ASan shadow VM.
  target_compile_options(sbk-edge-ota-reader-sandbox PRIVATE -Wall -Wextra -Wpedantic -Werror)
  install(TARGETS sbk-edge-ota-reader-sandbox RUNTIME DESTINATION libexec/sbk-edge COMPONENT UpdateDevelopment)
  add_executable(sbk-edge-update-lab lab_main.cpp catalog_main.cpp)
  target_link_libraries(sbk-edge-update-lab PRIVATE sbk_edge_build_options sbk::edge::update_file_backend
    sbk::edge::platform_linux sbk::edge::confirmation_backend sbk::edge::config sbk::edge::update_manager_catalog sbk::edge::update_source_catalog nlohmann_json::nlohmann_json)
  install(TARGETS sbk-edge-update-lab RUNTIME DESTINATION bin COMPONENT UpdateDevelopment)
endif()
