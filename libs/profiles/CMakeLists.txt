set(device_profile_schema "${PROJECT_SOURCE_DIR}/schemas/device-modbus-read-v1.schema.json")
set(input_profile_schema "${PROJECT_SOURCE_DIR}/schemas/device-modbus-read-v2.schema.json")
set(tcp_input_profile_schema "${PROJECT_SOURCE_DIR}/schemas/device-modbus-read-v3.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${device_profile_schema}" "${input_profile_schema}" "${tcp_input_profile_schema}")
file(READ "${device_profile_schema}" SBK_EDGE_MODBUS_READ_SCHEMA)
file(READ "${input_profile_schema}" SBK_EDGE_MODBUS_INPUT_SCHEMA)
file(READ "${tcp_input_profile_schema}" SBK_EDGE_MODBUS_TCP_INPUT_SCHEMA)
configure_file(modbus_read_schema.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/modbus_read_schema.hpp" @ONLY)

add_library(sbk_edge_profiles STATIC src/modbus_read_profile.cpp src/eh12_health.cpp)
add_library(sbk::edge::profiles ALIAS sbk_edge_profiles)
target_include_directories(sbk_edge_profiles PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(sbk_edge_profiles PUBLIC sbk::edge::domain
  PRIVATE sbk_edge_build_options sbk::edge::platform nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator)
