add_library(sbk_edge_domain STATIC src/hardware_registry.cpp src/resource_status.cpp src/device_snapshot.cpp
  src/device_snapshot_slot.cpp src/storage_feedback.cpp src/storage_command_trace.cpp src/io_inventory.cpp)
add_library(sbk::edge::domain ALIAS sbk_edge_domain)
target_include_directories(sbk_edge_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(sbk_edge_domain PUBLIC cxx_std_20)
target_link_libraries(sbk_edge_domain PRIVATE sbk_edge_build_options)
