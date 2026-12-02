find_package(Threads REQUIRED)
add_executable(sbk-edge-connector main.cpp)
target_link_libraries(sbk-edge-connector PRIVATE sbk_edge_build_options sbk::edge::iec104_archive
  sbk::edge::platform_linux sbk::edge::ipc_transport sbk::edge::manager_config_transport sbk::edge::config nlohmann_json::nlohmann_json Threads::Threads)
install(TARGETS sbk-edge-connector RUNTIME DESTINATION bin COMPONENT Connector)
install(FILES "${PROJECT_SOURCE_DIR}/packaging/connector/connector.example.json"
  DESTINATION share/sbk-edge/examples COMPONENT Connector)
