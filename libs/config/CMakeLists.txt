set(schema_file "${PROJECT_SOURCE_DIR}/schemas/hardware.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${schema_file}")
file(READ "${schema_file}" SBK_EDGE_HARDWARE_SCHEMA)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/hardware_schema.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/hardware_schema.hpp" @ONLY)

set(site_schema_file "${PROJECT_SOURCE_DIR}/schemas/site.schema.json")
set(network_schema_file "${PROJECT_SOURCE_DIR}/schemas/network.schema.json")
set(network_v2_schema_file "${PROJECT_SOURCE_DIR}/schemas/network-v2.schema.json")
set(storage_schema_file "${PROJECT_SOURCE_DIR}/schemas/storage.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${site_schema_file}" "${network_schema_file}" "${network_v2_schema_file}" "${storage_schema_file}")
file(READ "${site_schema_file}" SBK_EDGE_SITE_SCHEMA)
file(READ "${network_schema_file}" SBK_EDGE_NETWORK_SCHEMA)
file(READ "${network_v2_schema_file}" SBK_EDGE_NETWORK_V2_SCHEMA)
file(READ "${storage_schema_file}" SBK_EDGE_STORAGE_SCHEMA)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/site_config_schemas.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/site_config_schemas.hpp" @ONLY)

find_package(OpenSSL ${SBK_EDGE_OPENSSL_MIN_VERSION} REQUIRED COMPONENTS Crypto)
add_library(sbk_edge_config STATIC src/hardware_loader.cpp src/profile_hash.cpp src/site_config_loader.cpp src/startup_metadata.cpp)
add_library(sbk::edge::config ALIAS sbk_edge_config)
target_include_directories(sbk_edge_config
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(sbk_edge_config
  PUBLIC sbk::edge::domain
  PRIVATE sbk_edge_build_options sbk::edge::platform nlohmann_json::nlohmann_json
          nlohmann_json_schema_validator::validator OpenSSL::Crypto)

add_library(sbk_edge_polling_config STATIC src/polling_config.cpp)
add_library(sbk::edge::polling_config ALIAS sbk_edge_polling_config)
target_include_directories(sbk_edge_polling_config PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_polling_config PUBLIC sbk::edge::domain sbk::edge::profiles
  PRIVATE sbk_edge_build_options sbk::edge::platform sbk::edge::northbound nlohmann_json::nlohmann_json)

add_library(sbk_edge_time_config STATIC src/time_config.cpp)
add_library(sbk::edge::time_config ALIAS sbk_edge_time_config)
target_include_directories(sbk_edge_time_config PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_time_config PUBLIC sbk::edge::domain sbk::edge::time
  PRIVATE sbk_edge_build_options sbk::edge::config nlohmann_json::nlohmann_json)

add_library(sbk_edge_fleet_config STATIC src/fleet_config.cpp)
add_library(sbk::edge::fleet_config ALIAS sbk_edge_fleet_config)
target_include_directories(sbk_edge_fleet_config PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(sbk_edge_fleet_config PUBLIC cxx_std_20)
target_link_libraries(sbk_edge_fleet_config
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)

set(hardware_v2_schema_file "${PROJECT_SOURCE_DIR}/schemas/hardware-v2.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${hardware_v2_schema_file}")
file(READ "${hardware_v2_schema_file}" SBK_EDGE_HARDWARE_V2_SCHEMA)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/hardware_v2_schema.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/hardware_v2_schema.hpp" @ONLY)

add_library(sbk_edge_io_config STATIC src/io_hardware_loader.cpp)
add_library(sbk::edge::io_config ALIAS sbk_edge_io_config)
target_include_directories(sbk_edge_io_config
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(sbk_edge_io_config PUBLIC cxx_std_20)
target_link_libraries(sbk_edge_io_config
  PUBLIC sbk::edge::domain sbk::edge::config
  PRIVATE sbk_edge_build_options sbk::edge::platform nlohmann_json::nlohmann_json
          nlohmann_json_schema_validator::validator)
