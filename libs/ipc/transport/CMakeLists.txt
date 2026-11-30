add_library(sbk_edge_ipc_transport_common STATIC security.cpp listeners.cpp)
target_include_directories(sbk_edge_ipc_transport_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries(sbk_edge_ipc_transport_common PUBLIC sbk_edge_ipc_clock sbk::edge::platform_linux
  PRIVATE sbk_edge_build_options sbk_edge_cppzmq Threads::Threads)
add_library(sbk_edge_ipc_transport STATIC query.cpp query_client.cpp status_state.cpp)
add_library(sbk::edge::ipc_transport ALIAS sbk_edge_ipc_transport)
target_include_directories(sbk_edge_ipc_transport PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries(sbk_edge_ipc_transport PUBLIC sbk::edge::ipc sbk::edge::platform_linux
  PRIVATE sbk_edge_build_options sbk_edge_cppzmq sbk::edge::runtime_core Threads::Threads sbk_edge_ipc_transport_common)
add_library(sbk_edge_manager_config_transport STATIC ../manager_config/server.cpp ../manager_config/client.cpp
  ../manager_config/consumer.cpp ../manager_config/credential_secret_frame.cpp ../manager_config/credential_multipart.cpp)
add_library(sbk::edge::manager_config_transport ALIAS sbk_edge_manager_config_transport)
target_link_libraries(sbk_edge_manager_config_transport PUBLIC sbk::edge::manager_config sbk::edge::platform_linux
  PRIVATE sbk_edge_build_options sbk_edge_cppzmq sbk_edge_ipc_transport_common Threads::Threads OpenSSL::Crypto)
