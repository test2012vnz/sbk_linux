find_package(Threads REQUIRED)
add_executable(sbk-edge-connector main.cpp)
target_link_libraries(sbk-edge-connector PRIVATE sbk_edge_build_options sbk::edge::iec104_archive
  sbk::edge::platform_linux sbk::edge::ipc_transport sbk::edge::manager_config_transport sbk::edge::config nlohmann_json::nlohmann_json Threads::Threads)
if(SBK_EDGE_ENABLE_MQTT_DELIVERY)
  include(mqtt_delivery.cmake)
  target_link_libraries(sbk-edge-connector PRIVATE sbk_edge_mqtt_delivery)
  target_compile_definitions(sbk-edge-connector PRIVATE SBK_EDGE_ENABLE_MQTT_DELIVERY=1)
endif()
install(TARGETS sbk-edge-connector RUNTIME DESTINATION bin COMPONENT Connector)
install(FILES "${PROJECT_SOURCE_DIR}/packaging/connector/connector.example.json"
  DESTINATION share/sbk-edge/examples COMPONENT Connector)
