find_package(OpenSSL ${SBK_EDGE_OPENSSL_MIN_VERSION} REQUIRED COMPONENTS Crypto)
add_library(sbk_edge_storage STATIC src/file_config_store.cpp src/config_reset_codec.cpp src/config_catalog.cpp src/storage_inventory.cpp src/config_branch.cpp src/config_branch_registry.cpp src/config_branch_abandonment.cpp src/config_branch_selection.cpp src/config_install_context.cpp)
add_library(sbk::edge::storage ALIAS sbk_edge_storage)
target_include_directories(sbk_edge_storage PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_storage PUBLIC sbk::edge::platform
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
