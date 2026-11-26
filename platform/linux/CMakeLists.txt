add_library(sbk_edge_platform_linux STATIC src/runtime_identity.cpp src/process_support.cpp src/ipc_host.cpp src/durable_files.cpp)
add_library(sbk::edge::platform_linux ALIAS sbk_edge_platform_linux)
target_include_directories(sbk_edge_platform_linux PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_platform_linux PUBLIC sbk::edge::platform PRIVATE sbk_edge_build_options)
