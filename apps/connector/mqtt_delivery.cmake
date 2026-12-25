find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_library(sbk_edge_mqtt_delivery STATIC "${CMAKE_CURRENT_LIST_DIR}/mqtt_delivery.cpp")
target_include_directories(sbk_edge_mqtt_delivery PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(sbk_edge_mqtt_delivery PUBLIC sbk_edge_delivery_outbox sbk_edge_mqtt sbk::edge::northbound
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads)
