add_library(sbk_edge_update STATIC src/trial_health.cpp)
add_library(sbk::edge::update ALIAS sbk_edge_update)
target_include_directories(sbk_edge_update PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_update PRIVATE sbk_edge_build_options)

find_package(OpenSSL ${SBK_EDGE_OPENSSL_MIN_VERSION} REQUIRED COMPONENTS Crypto)
add_library(sbk_edge_update_release STATIC src/release_manifest.cpp src/storage_readers.cpp src/deployment_catalog.cpp src/signing_policy.cpp)
add_library(sbk::edge::update_release ALIAS sbk_edge_update_release)
target_link_libraries(sbk_edge_update_release PUBLIC sbk::edge::update
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_library(sbk_edge_update_state STATIC src/trial_journal.cpp src/backend.cpp src/confirmation_owner.cpp src/state_machine.cpp src/job_service.cpp)
add_library(sbk::edge::update_state ALIAS sbk_edge_update_state)
target_link_libraries(sbk_edge_update_state PUBLIC sbk::edge::update sbk::edge::platform
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)

if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")
  add_library(sbk_edge_update_confirmation_channel STATIC src/confirmation_channel.cpp)
  add_library(sbk::edge::update_confirmation_channel ALIAS sbk_edge_update_confirmation_channel)
  target_link_libraries(sbk_edge_update_confirmation_channel PUBLIC sbk::edge::update_state
    PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
  add_library(sbk_edge_update_service_health STATIC src/service_health.cpp)
  add_library(sbk::edge::update_service_health ALIAS sbk_edge_update_service_health)
  target_link_libraries(sbk_edge_update_service_health PUBLIC sbk::edge::update
    PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
  add_library(sbk_edge_update_file_backend STATIC src/file_backend.cpp)
  add_library(sbk::edge::update_file_backend ALIAS sbk_edge_update_file_backend)
  target_link_libraries(sbk_edge_update_file_backend PUBLIC sbk::edge::update_state sbk::edge::update_service_health
    PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
endif()
