add_library(sbk_edge_platform_mock STATIC
  src/mock_resource_catalog.cpp
  src/mock_resource_resolver.cpp
  src/mock_resource_factory.cpp
  src/mock_resource_probe.cpp)
add_library(sbk::edge::platform_mock ALIAS sbk_edge_platform_mock)
target_include_directories(sbk_edge_platform_mock PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_platform_mock PUBLIC sbk::edge::platform
  PRIVATE sbk_edge_build_options)
