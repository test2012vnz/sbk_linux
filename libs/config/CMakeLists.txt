set(schema_file "${PROJECT_SOURCE_DIR}/schemas/hardware.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${schema_file}")
file(READ "${schema_file}" SBK_EDGE_HARDWARE_SCHEMA)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/hardware_schema.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/hardware_schema.hpp" @ONLY)

find_package(OpenSSL ${SBK_EDGE_OPENSSL_MIN_VERSION} REQUIRED COMPONENTS Crypto)
add_library(sbk_edge_config STATIC src/hardware_loader.cpp src/profile_hash.cpp)
add_library(sbk::edge::config ALIAS sbk_edge_config)
target_include_directories(sbk_edge_config
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(sbk_edge_config
  PUBLIC sbk::edge::domain
  PRIVATE sbk_edge_build_options sbk::edge::platform nlohmann_json::nlohmann_json
          nlohmann_json_schema_validator::validator OpenSSL::Crypto)
