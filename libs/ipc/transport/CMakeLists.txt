add_library(sbk_edge_ipc_transport STATIC query.cpp query_client.cpp security.cpp listeners.cpp status_state.cpp)
add_library(sbk::edge::ipc_transport ALIAS sbk_edge_ipc_transport)
target_include_directories(sbk_edge_ipc_transport PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries(sbk_edge_ipc_transport PUBLIC sbk::edge::ipc sbk::edge::platform_linux
  PRIVATE sbk_edge_build_options sbk_edge_cppzmq sbk::edge::runtime_core Threads::Threads)
