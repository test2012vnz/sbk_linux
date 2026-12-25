add_library(sbk_edge_ipc_transport_common STATIC security.cpp listeners.cpp)
if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")
  if(SBK_EDGE_HORUS_PL10_STAGE)
    add_library(sbk_edge_ipc_lab_keys STATIC lab_keypair.cpp)
    target_link_libraries(sbk_edge_ipc_lab_keys PRIVATE sbk_edge_ipc_transport_common
      sbk_edge_build_options sbk_edge_cppzmq)
    foreach(app IN ITEMS sbk-edge-ipc-lab sbk-edge-manager-config-lab)
      if(TARGET "${app}")
        target_link_libraries("${app}" PRIVATE sbk_edge_ipc_lab_keys)
      endif()
    endforeach()
  else()
    target_sources(sbk_edge_ipc_transport_common PRIVATE lab_keypair.cpp)
  endif()
endif()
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
