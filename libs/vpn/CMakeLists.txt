add_library(sbk_edge_vpn STATIC src/credential_validation.cpp src/credential_store.cpp src/credential_manifest.cpp)
add_library(sbk::edge::vpn ALIAS sbk_edge_vpn)
target_include_directories(sbk_edge_vpn PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_vpn PUBLIC sbk::edge::platform
  PRIVATE sbk_edge_build_options OpenSSL::Crypto nlohmann_json::nlohmann_json)
