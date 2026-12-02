add_library(sbk_edge_time STATIC src/time_service.cpp)
add_library(sbk::edge::time ALIAS sbk_edge_time)
target_include_directories(sbk_edge_time PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_time PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
